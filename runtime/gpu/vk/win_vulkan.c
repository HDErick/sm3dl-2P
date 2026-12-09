// Windows PICA shaders and rasterization on a Vulkan device.
#include <vulkan/vulkan.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pica.h"
#include "msr_log.h"
#include "msr_mem.h"
#include "fragment_state.h"
#include "specialize.h"
#include "win_vk_shaders.h"

enum { SURFACE_COUNT = 80, TEXTURE_COUNT = 768, PIPELINE_COUNT = 4096, SET_COUNT = 4096 };
static const VkDeviceSize staging_size = 64u << 20;
static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkFormat depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
static const u8 fb_bytes[] = {4, 3, 2, 2, 2, 4, 4, 4};
static const u8 tex_bits[] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
static const u32 tex_reg[][5] = {{0x81, 0x82, 0x83, 0x85, 0x8e}, {0x91, 0x92, 0x93, 0x95, 0x96},
                                 {0x99, 0x9a, 0x9b, 0x9d, 0x9e}};

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
} Image;

typedef struct {
    Image image;
    u32 address, bytes, width, height, format;
    unsigned touch;
    int depth, valid, dirty, clear;
    u32 clear_word;
} Surface;

typedef struct {
    Image image;
    u32 address, bytes, width, height, format;
    unsigned touch, epoch;
    u64 fingerprint;
} Texture;

typedef struct {
    u32 buffers, cull, color, blend, depth, stencil, stencil_ops, topology, vertex_mode, fragment_mode;
    u32 vertex_shader;
} PipelineKey;

typedef struct {
    PicaAttrSrc attr[16];
    PicaLoaderCopy copies[12];
    u32 copy_count, raw_bytes, first;
    const u8* indices;
    int wide;
} VertexPlan;

typedef struct {
    Vec4 constants[96];
    u32 integers[4][4], config[4], outputs[7][4], base[4], attributes[16][4];
    Vec4 fixed[16];
} VertexState;

typedef struct {
    VkDeviceSize offset;
    u32 address, width, height;
} LcdReadback;

static struct {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceMemoryProperties memory;
    VkDevice device;
    VkQueue queue;
    VkCommandPool commands;
    VkCommandBuffer cmd;
    VkFence fence;
    VkBuffer staging;
    VkDeviceMemory staging_memory;
    u8* mapped;
    VkDeviceSize cursor, uniform_align, storage_align;
    VkDescriptorPool sets;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout pipeline_layout;
    VkPipelineCache pipeline_cache;
    VkShaderModule vert, frag[4], pica_vertex, geometry;
    VkSampler samplers[4][4];
    Image white, lut;
    LcdReadback lcd[8];
    u32 lut_version;
    Surface surfaces[SURFACE_COUNT];
    Texture textures[TEXTURE_COUNT];
    struct { PipelineKey key; VkPipeline pipeline; } pipelines[PIPELINE_COUNT];
    unsigned pipeline_count, set_count, clock, epoch, lcd_pending;
    Surface *color, *depth;
    int drawing, initialized, use_pica_vertex, use_geometry;
    unsigned gpu_draws, gpu_vertex_draws, specialized_vertex_draws;
    unsigned cpu_draws, submissions, readbacks, frames;
    u64 start_ns;
} gpu;

void pica_unpack_color_image(u8* out, const u8* tiled, u32 width, u32 height, u32 format);
void pica_pack_color_image(u8* out, const u8* rgba, u32 width, u32 height, u32 format);
void pica_unpack_texture_image(u8* out, const u8* tiled, u32 width, u32 height, u32 format);
void pica_pack_screen_rgb5a1(u8* out, const u8* rgba, u32 pixels);

static int vk_ok(VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return 1;
    msr_receipt("Vulkan: %s failed (%d)", operation, result);
    return 0;
}

#define INIT(expr) do { if (!vk_ok((expr), #expr)) return 0; } while (0)

static void required(VkResult result, const char* operation) {
    if (!vk_ok(result, operation)) msr_fatal(NULL, "Vulkan renderer lost its graphics queue");
}

static int overlaps(u32 address, u32 bytes, u32 other, u32 other_bytes) {
    return bytes && other_bytes && (u64)address < (u64)other + other_bytes && (u64)other < (u64)address + bytes;
}

static int guest_range(u32 address, u32 bytes) {
    MsrRegion region = msr_mem_query(address);
    return (region.perm & MSR_PERM_R) && bytes <= region.size - (address - region.base);
}

static u32 memory_type(u32 mask, VkMemoryPropertyFlags flags) {
    for (u32 i = 0; i < gpu.memory.memoryTypeCount; i++)
        if ((mask & (1u << i)) && (gpu.memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}

static const VkImageSubresourceRange color_range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
static const VkImageSubresourceRange depth_range = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};

static void destroy_image(Image* image) {
    if (image->view) vkDestroyImageView(gpu.device, image->view, NULL);
    if (image->image) vkDestroyImage(gpu.device, image->image, NULL);
    if (image->memory) vkFreeMemory(gpu.device, image->memory, NULL);
    *image = (Image){0};
}

static int create_image(Image* image, u32 w, u32 h, VkFormat format, VkImageUsageFlags usage,
                        VkImageSubresourceRange range) {
    VkImageCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    if (!vk_ok(vkCreateImage(gpu.device, &info, NULL, &image->image), "create image")) goto fail;
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(gpu.device, image->image, &requirements);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, requirements.size,
                                  memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    if (alloc.memoryTypeIndex == UINT32_MAX ||
        !vk_ok(vkAllocateMemory(gpu.device, &alloc, NULL, &image->memory), "allocate image memory") ||
        !vk_ok(vkBindImageMemory(gpu.device, image->image, image->memory, 0), "bind image memory")) goto fail;
    VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image->image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = range};
    if (!vk_ok(vkCreateImageView(gpu.device, &view, NULL, &image->view), "create image view")) goto fail;
    return 1;
fail:
    destroy_image(image);
    return 0;
}

static void end_rendering(void) {
    if (gpu.drawing) vkCmdEndRendering(gpu.cmd);
    gpu.drawing = 0;
    gpu.color = gpu.depth = NULL;
}

static void barrier(void) {
    VkMemoryBarrier memory = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT,
                              VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(gpu.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &memory, 0, NULL, 0, NULL);
}

static void transition(Image* image, VkImageSubresourceRange range) {
    end_rendering();
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image->image, .subresourceRange = range,
    };
    vkCmdPipelineBarrier(gpu.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

static void begin_commands(void) {
    VkCommandBufferBeginInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                     VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    required(vkBeginCommandBuffer(gpu.cmd, &info), "begin command buffer");
}

static void submit(void) {
    end_rendering();
    required(vkEndCommandBuffer(gpu.cmd), "end command buffer");
    VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &gpu.cmd};
    required(vkQueueSubmit(gpu.queue, 1, &info, gpu.fence), "submit commands");
    required(vkWaitForFences(gpu.device, 1, &gpu.fence, VK_TRUE, UINT64_MAX), "wait for guest-visible data");
    for (unsigned i = 0; i < gpu.lcd_pending; i++) {
        const LcdReadback* lcd = &gpu.lcd[i];
        pica_pack_screen_rgb5a1(g_mem + lcd->address, gpu.mapped + lcd->offset, lcd->width * lcd->height);
    }
    gpu.lcd_pending = 0;
    required(vkResetFences(gpu.device, 1, &gpu.fence), "reset graphics fence");
    required(vkResetCommandPool(gpu.device, gpu.commands, 0), "reset command pool");
    required(vkResetDescriptorPool(gpu.device, gpu.sets, 0), "reset descriptors");
    gpu.cursor = 0;
    gpu.set_count = 0;
    gpu.submissions++;
    begin_commands();
}

void msr_vk_finish_scanout(void) {
    if (gpu.lcd_pending) submit();
}

static VkDeviceSize reserve(VkDeviceSize size, VkDeviceSize align) {
    VkDeviceSize offset = (gpu.cursor + align - 1) & ~(align - 1);
    if (offset + size > staging_size) { submit(); offset = 0; }
    gpu.cursor = offset + size;
    return offset;
}

static VkBufferImageCopy copy_region(VkDeviceSize offset, u32 w, u32 h, VkImageAspectFlags aspect) {
    return (VkBufferImageCopy){.bufferOffset = offset, .imageSubresource = {aspect, 0, 0, 1}, .imageExtent = {w, h, 1}};
}

static void upload(Image* image, u32 w, u32 h, VkDeviceSize offset) {
    end_rendering();
    barrier();
    VkBufferImageCopy copy = copy_region(offset, w, h, VK_IMAGE_ASPECT_COLOR_BIT);
    vkCmdCopyBufferToImage(gpu.cmd, gpu.staging, image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier();
}

static unsigned depth_bytes(u32 format) { return format == 0 ? 2 : format == 3 ? 4 : 3; }

static u32 tiled_offset(u32 x, u32 y, u32 width) {
    u32 morton = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
    return (y & ~7u) * width + (x & ~7u) * 8 + morton;
}

static void surface_upload(Surface* surface) {
    if (surface->valid) return;
    const u8* src = g_mem + surface->address;
    u32 w = surface->width, h = surface->height;
    unsigned pixels = w * h;
    if (surface->clear && surface->depth) {
        u32 word = surface->clear_word;
        VkClearDepthStencilValue value = {
            surface->format == 0 ? (word & 65535) / 65535.f : (word & 0xffffff) / 16777215.f,
            surface->format == 3 ? word >> 24 : 0,
        };
        end_rendering();
        barrier();
        vkCmdClearDepthStencilImage(gpu.cmd, surface->image.image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &depth_range);
        barrier();
    } else if (surface->clear) {
        // Decode one complete tile with the same packed channel order as a CPU upload.
        u8 tile[64 * 4], rgba[64 * 4];
        unsigned stride = fb_bytes[surface->format];
        for (unsigned i = 0; i < 64; i++) memcpy(tile + i * stride, &surface->clear_word, stride);
        pica_unpack_color_image(rgba, tile, 8, 8, surface->format);
        VkClearColorValue value;
        for (unsigned i = 0; i < 4; i++) value.float32[i] = rgba[i] / 255.f;
        end_rendering();
        barrier();
        vkCmdClearColorImage(gpu.cmd, surface->image.image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &color_range);
        barrier();
    } else if (!surface->depth) {
        VkDeviceSize offset = reserve(pixels * 4u, 16);
        pica_unpack_color_image(gpu.mapped + offset, src, w, h, surface->format);
        upload(&surface->image, w, h, offset);
    } else {
        VkDeviceSize offset = reserve(pixels * 5u, 16);
        float* depth = (float*)(gpu.mapped + offset);
        u8* stencil = (u8*)(depth + pixels);
        unsigned stride = depth_bytes(surface->format);
        float max = stride == 2 ? 65535.f : 16777215.f;
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
            const u8* p = src + tiled_offset(x, y, w) * stride;
            u32 value = p[0] | (p[1] << 8) | (stride >= 3 ? p[2] << 16 : 0);
            depth[y * w + x] = value / max;
            stencil[y * w + x] = stride == 4 ? p[3] : 0;
        }
        VkBufferImageCopy copies[] = {copy_region(offset, w, h, VK_IMAGE_ASPECT_DEPTH_BIT),
                                      copy_region(offset + pixels * 4u, w, h, VK_IMAGE_ASPECT_STENCIL_BIT)};
        end_rendering();
        barrier();
        vkCmdCopyBufferToImage(gpu.cmd, gpu.staging, surface->image.image, VK_IMAGE_LAYOUT_GENERAL, 2, copies);
        barrier();
    }
    surface->clear = 0;
    surface->valid = 1;
}

static void surface_read(Surface* surface) {
    if (!surface->dirty) return;
    unsigned w = surface->width, h = surface->height, pixels = w * h;
    VkDeviceSize offset = reserve(pixels * (surface->depth ? 5u : 4u), 16);
    VkBufferImageCopy copies[] = {copy_region(offset, w, h, surface->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
                                  copy_region(offset + pixels * 4u, w, h, VK_IMAGE_ASPECT_STENCIL_BIT)};
    end_rendering();
    barrier();
    vkCmdCopyImageToBuffer(gpu.cmd, surface->image.image, VK_IMAGE_LAYOUT_GENERAL, gpu.staging,
                          surface->depth ? 2 : 1, copies);
    submit();
    u8* dst = g_mem + surface->address;
    const u8* src = gpu.mapped + offset;
    if (!surface->depth) pica_pack_color_image(dst, src, w, h, surface->format);
    else {
        const float* depth = (const float*)src;
        const u8* stencil = src + pixels * 4u;
        unsigned stride = depth_bytes(surface->format);
        float max = stride == 2 ? 65535.f : 16777215.f;
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
            u8* p = dst + tiled_offset(x, y, w) * stride;
            u32 value = (u32)((double)depth[y * w + x] * max + 0.5);
            p[0] = (u8)value;
            p[1] = (u8)(value >> 8);
            if (stride >= 3) p[2] = (u8)(value >> 16);
            if (stride == 4) p[3] = stencil[y * w + x];
        }
    }
    surface->dirty = 0;
    gpu.readbacks++;
}

static void synchronize(u32 address, u32 bytes) {
    for (unsigned i = 0; i < gpu.lcd_pending; i++) {
        const LcdReadback* lcd = &gpu.lcd[i];
        if (overlaps(address, bytes, lcd->address, lcd->width * lcd->height * 2)) { submit(); break; }
    }
    if (!overlaps(address, bytes, 0x1f000000, 0x600000)) return;
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* surface = gpu.surfaces + i;
        if (surface->dirty && overlaps(address, bytes, surface->address, surface->bytes)) surface_read(surface);
    }
}

static int gx_transfer(int operation, const u32* data) {
    // The game's ordinary LCD transfer takes a 240x400 tiled RGBA8 target into a linear RGB5A1 LCD
    // buffer. Read the source directly into staging to avoid a VRAM round trip. Both screens can
    // be submitted together at the next CPU read or framebuffer latch.
    if (operation != 3 || (data[4] != 0x2000 && data[4] != 0x2004) || data[2] != 0x019000f0 ||
        (data[3] != 0x019000f0 && data[3] != 0x014000f0)) return 0;
    u32 out = data[1], w = 240, h = data[3] >> 16;
    u32 bytes = w * h * 2;
    if (out < 0x14000000 || out >= 0x18000000 || !guest_range(out, bytes)) return 0;
    Surface* source = NULL;
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* s = gpu.surfaces + i;
        if (s->address == data[0] && !s->depth && s->valid && s->dirty && s->format == 0 && s->width == w && s->height == 400) {
            source = s;
            break;
        }
    }
    if (!source) return 0;
    if (gpu.lcd_pending == sizeof gpu.lcd / sizeof gpu.lcd[0]) submit();
    VkDeviceSize offset = reserve(w * h * 4u, 16);
    end_rendering();
    barrier();
    VkBufferImageCopy copy = copy_region(offset, w, h, VK_IMAGE_ASPECT_COLOR_BIT);
    vkCmdCopyImageToBuffer(gpu.cmd, source->image.image, VK_IMAGE_LAYOUT_GENERAL, gpu.staging, 1, &copy);
    gpu.lcd[gpu.lcd_pending++] = (LcdReadback){offset, out, w, h};
    gpu.readbacks++;
    return 1;
}

static void invalidate(u32 address, u32 bytes) {
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* surface = gpu.surfaces + i;
        if (overlaps(address, bytes, surface->address, surface->bytes)) surface->valid = surface->dirty = surface->clear = 0;
    }
    for (unsigned i = 0; i < TEXTURE_COUNT; i++) {
        Texture* tex = gpu.textures + i;
        if (overlaps(address, bytes, tex->address, tex->bytes)) tex->epoch = 0;
    }
}

static void fill(u32 start, u32 end, u32 word, u32 mode) {
    unsigned stride = mode == 0 ? 2 : mode & 2 ? 4 : 3;
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* surface = gpu.surfaces + i;
        if (!overlaps(start, end - start, surface->address, surface->bytes)) continue;
        int whole = start <= surface->address && (u64)surface->address + surface->bytes <= end;
        if (!whole) surface_read(surface);
        unsigned step = surface->depth ? depth_bytes(surface->format) : fb_bytes[surface->format];
        surface->clear = whole && stride == step && (surface->address - start) % stride == 0;
        surface->clear_word = word;
        surface->valid = surface->dirty = 0;
    }
    for (unsigned i = 0; i < TEXTURE_COUNT; i++) {
        Texture* tex = gpu.textures + i;
        if (overlaps(start, end - start, tex->address, tex->bytes)) tex->epoch = 0;
    }
}

static Surface* target(u32 address, u32 w, u32 h, u32 format, int depth) {
    Surface* slot = gpu.surfaces;
    unsigned bytes = w * h * (depth ? depth_bytes(format) : fb_bytes[format]);
    // CPU allocations can be freed and reused in FCRAM without a GSP notification.
    // Keep those render targets in guest memory and only persist dedicated VRAM images.
    if (address < 0x1f000000 || (u64)address + bytes > 0x1f600000 || !guest_range(address, bytes)) return NULL;
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* s = gpu.surfaces + i;
        if (s->address == address && s->depth == depth && s->width == w && s->height == h && s->format == format) {
            s->touch = ++gpu.clock;
            if (s->valid) return s;
            slot = s;
            goto load;
        }
        if (s->touch < slot->touch) slot = s;
    }
    surface_read(slot);
    if (slot->image.image) { submit(); destroy_image(&slot->image); }
    *slot = (Surface){.address = address, .bytes = bytes, .width = w, .height = h, .format = format,
                      .depth = depth, .touch = ++gpu.clock};
    if (!create_image(&slot->image, w, h, depth ? depth_format : color_format,
                      depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, depth ? depth_range : color_range)) {
        *slot = (Surface){0};
        return NULL;
    }
    transition(&slot->image, depth ? depth_range : color_range);
load:
    for (unsigned i = 0; i < SURFACE_COUNT; i++) {
        Surface* s = gpu.surfaces + i;
        if (s == slot || !overlaps(address, bytes, s->address, s->bytes)) continue;
        surface_read(s);
        s->valid = s->clear = 0;
    }
    surface_upload(slot);
    return slot;
}

static u64 fingerprint(const u8* data, unsigned size) {
    u64 hash = 0x9e3779b97f4a7c15ull;
    unsigned offset = 0;
    for (; offset + 8 <= size; offset += 8) {
        u64 word;
        memcpy(&word, data + offset, 8);
        hash = (hash ^ word) * 0x100000001b3ull;
    }
    for (; offset < size; offset++) hash = (hash ^ data[offset]) * 0x100000001b3ull;
    return hash;
}

static unsigned texture_size(u32 w, u32 h, u32 format) {
    return format < sizeof tex_bits ? ((w + 7) & ~7u) * ((h + 7) & ~7u) * tex_bits[format] / 8 : 0;
}

static Image* texture(u32 address, u32 w, u32 h, u32 format, Surface* color, Surface* depth, int* feedback) {
    unsigned bytes = texture_size(w, h, format);
    if (!bytes || !address || !w || !h || !guest_range(address, bytes)) return &gpu.white;
    if ((color && overlaps(address, bytes, color->address, color->bytes)) ||
        (depth && overlaps(address, bytes, depth->address, depth->bytes))) {
        *feedback = 1;
        return &gpu.white;
    }
    if (overlaps(address, bytes, 0x1f000000, 0x600000)) {
        for (unsigned i = 0; i < SURFACE_COUNT; i++) {
            Surface* s = gpu.surfaces + i;
            if (s->address == address && !s->depth && s->width == w && s->height == h && s->format == format && s->valid)
                return &s->image;
        }
        synchronize(address, bytes);
    }
    Texture* slot = gpu.textures;
    for (unsigned i = 0; i < TEXTURE_COUNT; i++) {
        Texture* t = gpu.textures + i;
        if (t->address == address && t->width == w && t->height == h && t->format == format) {
            slot = t;
            t->touch = ++gpu.clock;
            if (t->epoch == gpu.epoch) return &t->image;
            goto refresh;
        }
        if (t->touch < slot->touch) slot = t;
    }
    if (slot->image.image) { submit(); destroy_image(&slot->image); }
    *slot = (Texture){.address = address, .bytes = bytes, .width = w, .height = h, .format = format, .touch = ++gpu.clock};
    if (!create_image(&slot->image, w, h, color_format, VK_IMAGE_USAGE_SAMPLED_BIT, color_range)) {
        *slot = (Texture){0};
        return NULL;
    }
    transition(&slot->image, color_range);
refresh:;
    u64 hash = fingerprint(g_mem + address, bytes);
    if (!slot->fingerprint || slot->fingerprint != hash) {
        VkDeviceSize offset = reserve((VkDeviceSize)w * h * 4, 16);
        pica_unpack_texture_image(gpu.mapped + offset, g_mem + address, w, h, format);
        upload(&slot->image, w, h, offset);
        slot->fingerprint = hash;
    }
    slot->epoch = gpu.epoch;
    return &slot->image;
}

static const VkCompareOp compare_op[] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_EQUAL,
    VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL};
static const VkStencilOp stencil_op[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE,
    VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT,
    VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
static const VkBlendOp blend_op[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
    VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD};
static const VkBlendFactor blend_factor[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR,
    VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
    VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
    VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
    VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
    VK_BLEND_FACTOR_ONE};
static const VkLogicOp logic_op[] = {VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_AND, VK_LOGIC_OP_AND_REVERSE,
    VK_LOGIC_OP_COPY, VK_LOGIC_OP_SET, VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_INVERT,
    VK_LOGIC_OP_NAND, VK_LOGIC_OP_OR, VK_LOGIC_OP_NOR, VK_LOGIC_OP_XOR, VK_LOGIC_OP_EQUIVALENT,
    VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_OR_INVERTED};

static VkPipeline get_pipeline(PipelineKey key) {
    u32 values[sizeof key / sizeof(u32)];
    memcpy(values, &key, sizeof key);
    u32 hash = 2166136261u;
    for (unsigned i = 0; i < sizeof values / sizeof values[0]; i++) hash = (hash ^ values[i]) * 16777619u;
    unsigned slot = hash & (PIPELINE_COUNT - 1);
    while (gpu.pipelines[slot].key.buffers) {
        if (!memcmp(&key, &gpu.pipelines[slot].key, sizeof key)) return gpu.pipelines[slot].pipeline;
        slot = (slot + 1) & (PIPELINE_COUNT - 1);
    }
    if (key.vertex_shader && gpu.pipeline_count >= PIPELINE_COUNT * 3 / 4)
        return VK_NULL_HANDLE;
    if (gpu.pipeline_count >= PIPELINE_COUNT - 1) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo shaders[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = key.vertex_shader ? vk_specialize_module(key.vertex_shader) : key.vertex_mode ? gpu.pica_vertex : gpu.vert,
         .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = gpu.frag[key.fragment_mode], .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
         .module = gpu.geometry, .pName = "main"},
    };
    const VkVertexInputBindingDescription vertices = {0, sizeof(PicaVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(PicaVertex, pos)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(PicaVertex, quat)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(PicaVertex, color)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(PicaVertex, uv0)},
        {4, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(PicaVertex, uv2)},
        {5, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(PicaVertex, view)},
    };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = key.vertex_mode ? 0 : 1,
        .pVertexBindingDescriptions = &vertices, .vertexAttributeDescriptionCount = key.vertex_mode ? 0 : 6,
        .pVertexAttributeDescriptions = attrs,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = key.topology,
    };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = key.cull == 1 ? VK_CULL_MODE_FRONT_BIT : key.cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1,
    };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkStencilOpState stencil = {
        stencil_op[key.stencil_ops & 7], stencil_op[(key.stencil_ops >> 8) & 7], stencil_op[(key.stencil_ops >> 4) & 7],
        compare_op[(key.stencil >> 4) & 7], 0, 0, 0,
    };
    const VkPipelineDepthStencilStateCreateInfo tests = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = (key.buffers & 2) != 0, .depthWriteEnable = (key.depth & 0x1000) != 0,
        .depthCompareOp = key.depth & 1 ? compare_op[(key.depth >> 4) & 7] : VK_COMPARE_OP_ALWAYS,
        .stencilTestEnable = (key.stencil & 1) != 0, .front = stencil, .back = stencil,
    };
    unsigned blend = (key.color >> 8) & 1, color = key.buffers & 1;
    const VkPipelineColorBlendAttachmentState attachment = {
        .blendEnable = blend, .colorWriteMask = key.color & 15,
        .srcColorBlendFactor = blend_factor[(key.blend >> 16) & 15], .dstColorBlendFactor = blend_factor[(key.blend >> 20) & 15],
        .srcAlphaBlendFactor = blend_factor[(key.blend >> 24) & 15], .dstAlphaBlendFactor = blend_factor[(key.blend >> 28) & 15],
        .colorBlendOp = blend_op[key.blend & 7], .alphaBlendOp = blend_op[(key.blend >> 8) & 7],
    };
    const VkPipelineColorBlendStateCreateInfo blending = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .logicOpEnable = color && !blend && ((key.color >> 4) & 15) != 3,
        .logicOp = logic_op[(key.color >> 4) & 15], .attachmentCount = color, .pAttachments = &attachment,
    };
    const VkDynamicState dynamic_values[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = sizeof dynamic_values / sizeof dynamic_values[0], .pDynamicStates = dynamic_values,
    };
    const VkPipelineRenderingCreateInfo formats = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = color,
        .pColorAttachmentFormats = &color_format, .depthAttachmentFormat = key.buffers & 2 ? depth_format : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat = key.buffers & 2 ? depth_format : VK_FORMAT_UNDEFINED,
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &formats,
        .stageCount = key.vertex_mode == 2 ? 3 : 2, .pStages = shaders,
        .pVertexInputState = &input, .pInputAssemblyState = &assembly, .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pDepthStencilState = &tests, .pColorBlendState = &blending, .pDynamicState = &dynamic,
        .layout = gpu.pipeline_layout, .basePipelineIndex = -1,
    };
    gpu.pipeline_count++;
    gpu.pipelines[slot].key = key;
    VkPipeline* pipeline = &gpu.pipelines[slot].pipeline;
    if (!vk_ok(vkCreateGraphicsPipelines(gpu.device, gpu.pipeline_cache, 1, &info, NULL, pipeline), "create graphics pipeline"))
        *pipeline = VK_NULL_HANDLE;
    return *pipeline;
}

static void begin_rendering(Surface* color, Surface* depth, u32 w, u32 h) {
    if (gpu.drawing && gpu.color == color && gpu.depth == depth) return;
    end_rendering();
    barrier();
    const VkRenderingAttachmentInfo c = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = color ? color->image.view : VK_NULL_HANDLE,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingAttachmentInfo d = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = depth ? depth->image.view : VK_NULL_HANDLE,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
        .colorAttachmentCount = color != NULL, .pColorAttachments = color ? &c : NULL,
        .pDepthAttachment = depth ? &d : NULL, .pStencilAttachment = depth ? &d : NULL,
    };
    vkCmdBeginRendering(gpu.cmd, &info);
    gpu.color = color;
    gpu.depth = depth;
    gpu.drawing = 1;
}

static unsigned address_mode(u32 reg) {
    switch (reg & 7) {
    case 0: return 0;
    case 1: return 1;
    case 3: return 2;
    default: return 3;
    }
}

static void flip_quaternion(Vec4* a, Vec4* b) {
    if (a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w < 0)
        *b = (Vec4){-b->x, -b->y, -b->z, -b->w};
}

static u32 read_index(const VertexPlan* plan, unsigned i) {
    if (!plan->wide) return plan->indices[i];
    u16 value;
    memcpy(&value, plan->indices + i * 2, sizeof value);
    return value;
}

static VkDeviceSize aligned(VkDeviceSize value, VkDeviceSize alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static void vertex_state(VertexState* vs, const VertexPlan* plan, const u32* r) {
    memset(vs, 0, sizeof *vs);
    memcpy(vs->constants, g_pica.vs.f, sizeof vs->constants);
    for (unsigned i = 0; i < 4; i++) {
        u32 word = r[0x2b1 + i];
        vs->integers[i][0] = word & 255;
        vs->integers[i][1] = (word >> 8) & 255;
        vs->integers[i][2] = (word >> 16) & 255;
    }
    vs->config[0] = r[0x2b0] & 65535;
    vs->config[1] = r[0x2ba] & 65535;
    vs->config[2] = r[0x2bd];
    vs->config[3] = r[0x4f] & 7;
    for (unsigned i = 0; i < 7; i++) vs->outputs[i][0] = r[0x50 + i];
    for (unsigned i = 0; i < 16; i++) {
        const PicaAttrSrc* source = &plan->attr[i];
        vs->attributes[i][0] = source->mode;
        vs->attributes[i][1] = source->offset;
        vs->attributes[i][2] = source->stride;
        vs->attributes[i][3] = source->type | (source->comps << 4);
        vs->fixed[i] = source->fixed;
    }
}

static int draw(const PicaVertex* vertices, unsigned count, const VertexPlan* plan) {
    if (!gpu.initialized) return 0;
    const u32* r = g_pica.reg;
    u32 w = r[0x11e] & 0x7ff, h = ((r[0x11e] >> 12) & 0x3ff) + 1;
    u32 cf = (r[0x117] >> 16) & 7, df = r[0x116] & 3;
    u32 ca = pica_vaddr(r[0x11d] << 3), da = pica_vaddr(r[0x11c] << 3);
    u32 cb = w * h * fb_bytes[cf], db = w * h * depth_bytes(df);
    float vw = pica_f24(r[0x41]), vh = pica_f24(r[0x43]);
    if (!count || (!ca && !da) || !(vw > 0 && vh > 0)) return 1;
    if ((w | h) & 7 || !w || !h || w > 1024 || h > 1024 || cf > 4 || vw > 2048 || vh > 2048 ||
        (ca && da && overlaps(ca, cb, da, db))) goto software;
    int sx = 0, sy = 0, ex = (int)w - 1, ey = (int)h - 1;
    if (r[0x65] & 3) {
        sx = r[0x66] & 0x3ff; sy = (r[0x66] >> 16) & 0x3ff;
        int rx = r[0x67] & 0x3ff, ry = (r[0x67] >> 16) & 0x3ff;
        if (rx < ex) ex = rx;
        if (ry < ey) ey = ry;
    }
    if (sx > ex || sy > ey) return 1;

    Surface* color = ca ? target(ca, w, h, cf, 0) : NULL;
    Surface* depth = da ? target(da, w, h, df, 1) : NULL;
    if ((ca && !color) || (da && !depth)) goto software;
    u32 dm = r[0x107], st = r[0x105], color_mask = r[0x113] ? (dm >> 8) & 15 : 0;
    u32 test = da ? dm & 0x71 : 0;
    if (da && r[0x115]) test |= dm & 0x1000;
    int lighting = (r[0x8f] & 1) && !(r[0x1c6] & 1);
    float z_near = pica_f24(r[0x4e]), z_far = z_near - pica_f24(r[0x4d]);
    unsigned early = (r[0x6d] & 1) && z_near >= 0 && z_near <= 1 && z_far >= 0 && z_far <= 1;
    unsigned depth_only = !color_mask && !(r[0x104] & 1);
    unsigned blend = r[0x100] & 0x100;
    static const VkPrimitiveTopology topology[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    PipelineKey key = {.buffers = (ca != 0) | ((da != 0) << 1), .cull = r[0x40] & 3,
        .color = color_mask | (blend ? 0x130 : (r[0x102] & 15) << 4),
        .blend = blend ? r[0x101] & 0xffff0707 : 0, .depth = test,
        .stencil = da && df == 3 && (st & 1) ? st & 0x71 : 0,
        .stencil_ops = da && df == 3 && (st & 1) ? r[0x106] & 0x777 : 0,
        .topology = plan ? topology[(r[0x25e] >> 8) & 3] : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .vertex_mode = plan ? (lighting && !depth_only ? 2 : 1) : 0,
        .fragment_mode = early | (depth_only << 1)};
    key.vertex_shader = plan ? vk_specialize_vertex() : 0;
    VkPipeline pipeline = get_pipeline(key);
    if (!pipeline && key.vertex_shader) {
        key.vertex_shader = 0;
        pipeline = get_pipeline(key);
    }
    if (!pipeline) goto software;

    Image* img[4] = {&gpu.white, &gpu.white, &gpu.white, &gpu.lut};
    VkSampler sampler[4] = {gpu.samplers[0][0], gpu.samplers[0][0], gpu.samplers[0][0], gpu.samplers[0][0]};
    for (unsigned i = 0; !depth_only && i < 3; i++) if (r[0x80] & (1u << i)) {
        const u32* k = tex_reg[i];
        u32 dim = r[k[1]], par = r[k[2]];
        int feedback = 0;
        img[i] = texture(pica_vaddr(r[k[3]] << 3), (dim >> 16) & 0x7ff, dim & 0x7ff, r[k[4]] & 15,
                         color, depth, &feedback);
        if (!img[i] || feedback) goto software;
        sampler[i] = gpu.samplers[address_mode(par >> 12)][address_mode(par >> 8)];
    }
    if (!depth_only && gpu.lut_version != pica_lut_version) {
        VkDeviceSize offset = reserve(sizeof pica_lut, 16);
        memcpy(gpu.mapped + offset, pica_lut, sizeof pica_lut);
        upload(&gpu.lut, 256, PICA_LUT_ROWS, offset);
        gpu.lut_version = pica_lut_version;
    }

    if (gpu.set_count == SET_COUNT) submit();
    VkDeviceSize vertex_bytes = (VkDeviceSize)count * sizeof *vertices;
    VkDeviceSize vs_off = aligned(sizeof(FragmentState), gpu.uniform_align);
    VkDeviceSize program_off = aligned(vs_off + sizeof(VertexState), gpu.storage_align);
    VkDeviceSize program_size = key.vertex_shader ? 0 : sizeof g_pica.vs.program + sizeof g_pica.vs.swizzle;
    VkDeviceSize raw_off = aligned(program_off + program_size, gpu.storage_align);
    VkDeviceSize index_off = raw_off + (plan ? plan->raw_bytes : 0);
    VkDeviceSize bytes = plan ? index_off + (plan->indices ? count * 2u : 0) : sizeof(FragmentState) + vertex_bytes;
    VkDeviceSize align = gpu.storage_align > gpu.uniform_align ? gpu.storage_align : gpu.uniform_align;
    VkDeviceSize uniform = reserve(bytes, align);
    VkDeviceSize vertex = uniform + sizeof(FragmentState);
    FragmentState* fs = (FragmentState*)(gpu.mapped + uniform);
    fragment_state(fs, r);
    if (early) { fs->depth[0] = -1; fs->depth[1] = 0; fs->depth[2] = 0; }
    if (plan) {
        u8* at = gpu.mapped + uniform;
        vertex_state((VertexState*)(at + vs_off), plan, r);
        if (program_size) {
            memcpy(at + program_off, g_pica.vs.program, sizeof g_pica.vs.program);
            memcpy(at + program_off + sizeof g_pica.vs.program, g_pica.vs.swizzle, sizeof g_pica.vs.swizzle);
        }
        if (!plan->copy_count) memset(at + raw_off, 0, 4);
        for (unsigned i = 0; i < plan->copy_count; i++) {
            const PicaLoaderCopy* copy = &plan->copies[i];
            u8* raw = at + raw_off + copy->dst;
            memcpy(raw, g_mem + copy->src, copy->bytes);
            memset(raw + copy->bytes, 0, (4 - copy->bytes % 4) % 4);
        }
        if (plan->indices) {
            u16* indices = (u16*)(at + index_off);
            for (unsigned i = 0; i < count; i++) indices[i] = (u16)(read_index(plan, i) - plan->first);
        }
    } else {
        PicaVertex* dst = (PicaVertex*)(gpu.mapped + vertex);
        memcpy(dst, vertices, (size_t)vertex_bytes);
        if (lighting) for (unsigned i = 0; i + 2 < count; i += 3) {
            flip_quaternion(&dst[i].quat, &dst[i + 1].quat);
            flip_quaternion(&dst[i].quat, &dst[i + 2].quat);
        }
    }

    VkDescriptorSet descriptors;
    VkDescriptorSetAllocateInfo alloc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, gpu.sets, 1, &gpu.set_layout};
    required(vkAllocateDescriptorSets(gpu.device, &alloc, &descriptors), "allocate draw descriptors");
    gpu.set_count++;
    VkDescriptorImageInfo images[4];
    VkWriteDescriptorSet write[8];
    for (u32 i = 0; i < 4; i++) {
        images[i] = (VkDescriptorImageInfo){sampler[i], img[i]->view, VK_IMAGE_LAYOUT_GENERAL};
        write[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptors,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = images + i};
    }
    VkDescriptorBufferInfo buffers[] = {{gpu.staging, uniform, sizeof(FragmentState)},
        {gpu.staging, uniform + program_off, program_size}, {gpu.staging, uniform + raw_off, plan ? plan->raw_bytes : 0},
        {gpu.staging, uniform + vs_off, sizeof(VertexState)}};
    write[4] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptors,
        .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = buffers};
    u32 first_vertex_binding = program_size ? 5 : 6;
    if (plan) for (u32 i = first_vertex_binding; i < 8; i++)
        write[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = descriptors,
            .dstBinding = i, .descriptorCount = 1,
            .descriptorType = i == 7 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = buffers + i - 4};
    if (plan && !program_size) {
        write[5] = write[6];
        write[6] = write[7];
    }
    vkUpdateDescriptorSets(gpu.device, plan ? (program_size ? 8 : 7) : 5, write, 0, NULL);

    s32 vx = (s32)(r[0x68] << 22) >> 22, vy = (s32)((r[0x68] >> 16) << 22) >> 22;
    VkViewport viewport = {(float)vx, (float)h - vy, 2 * vw, -2 * vh, early ? z_near : 0, early ? z_far : 1};
    VkRect2D scissor = {{sx, (int)h - 1 - ey}, {(u32)(ex - sx + 1), (u32)(ey - sy + 1)}};
    float blend_const[4];
    rgba8(blend_const, r[0x103]);
    begin_rendering(color, depth, w, h);
    vkCmdBindPipeline(gpu.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewport(gpu.cmd, 0, 1, &viewport);
    vkCmdSetScissor(gpu.cmd, 0, 1, &scissor);
    vkCmdSetBlendConstants(gpu.cmd, blend_const);
    vkCmdSetStencilReference(gpu.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, (st >> 16) & 255);
    vkCmdSetStencilCompareMask(gpu.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, st >> 24);
    vkCmdSetStencilWriteMask(gpu.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r[0x115] ? (st >> 8) & 255 : 0);
    vkCmdBindDescriptorSets(gpu.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu.pipeline_layout, 0, 1, &descriptors, 0, NULL);
    if (!plan) vkCmdBindVertexBuffers(gpu.cmd, 0, 1, &gpu.staging, &vertex);
    if (plan && plan->indices) {
        vkCmdBindIndexBuffer(gpu.cmd, gpu.staging, uniform + index_off, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(gpu.cmd, count, 1, 0, 0, 0);
    } else vkCmdDraw(gpu.cmd, count, 1, 0, 0);
    if (color && color_mask) color->dirty = 1;
    if (depth && ((test & 0x1000) || (key.stencil && r[0x115]))) depth->dirty = 1;
    gpu.gpu_draws++;
    gpu.gpu_vertex_draws += plan != NULL;
    gpu.specialized_vertex_draws += key.vertex_shader != 0;
    return 1;

software:
    if (plan) return 0;   // the CPU vertex path can still use Vulkan for rasterization
    if (ca) { synchronize(ca, cb); invalidate(ca, cb); }
    if (da) { synchronize(da, db); invalidate(da, db); }
    for (unsigned i = 0; i < 3; i++) if (r[0x80] & (1u << i)) {
        const u32* k = tex_reg[i];
        u32 dim = r[k[1]];
        synchronize(pica_vaddr(r[k[3]] << 3), texture_size((dim >> 16) & 0x7ff, dim & 0x7ff, r[k[4]] & 15));
    }
    gpu.cpu_draws++;
    return 0;
}

int msr_vk_draw(const PicaVertex* vertices, unsigned count) { return draw(vertices, count, NULL); }

static int draw_guest(int indexed) {
    const u32* r = g_pica.reg;
    unsigned count = r[0x228] > 65536 ? 65536 : r[0x228];
    extern int msr_draw_this_frame;
    if (!msr_draw_this_frame && (r[0x11e] & 0x7ff) == 240) return 1;
    if (!gpu.use_pica_vertex || count < 24 || (r[0x229] & 3) == 2 ||
        (!gpu.use_geometry && (r[0x8f] & 1) && !(r[0x1c6] & 1))) return 0;
    VertexPlan plan = {0};
    u32 limit;
    if (indexed) {
        u32 info = r[0x227], addr = pica_vaddr((r[0x200] << 3) + (info & 0x0fffffff));
        plan.wide = info >> 31;
        u32 bytes = count << plan.wide;
        if (!addr || !guest_range(addr, bytes)) return 0;
        synchronize(addr, bytes);
        plan.indices = g_mem + addr;
        plan.first = UINT32_MAX;
        limit = 0;
        for (unsigned i = 0; i < count; i++) {
            u32 index = read_index(&plan, i);
            if (index < plan.first) plan.first = index;
            if (index > limit) limit = index;
        }
    } else {
        plan.first = r[0x22a];
        if (plan.first > UINT32_MAX - count) return 0;
        limit = plan.first + count - 1;
    }
    if (!pica_vertex_layout(plan.first, limit - plan.first + 1, plan.attr, plan.copies, &plan.copy_count, &plan.raw_bytes) ||
        plan.raw_bytes > 32u * 1024 * 1024) return 0;
    if (!plan.raw_bytes) plan.raw_bytes = 4;
    for (unsigned i = 0; i < plan.copy_count; i++) {
        const PicaLoaderCopy* copy = &plan.copies[i];
        if (!guest_range(copy->src, copy->bytes)) return 0;
        synchronize(copy->src, copy->bytes);
    }
    return draw(NULL, count, &plan);
}

static int graphics_device(void) {
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "SM3DL-nx", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo instance = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    INIT(vkCreateInstance(&instance, NULL, &gpu.instance));
    u32 count = 0;
    INIT(vkEnumeratePhysicalDevices(gpu.instance, &count, NULL));
    if (!count || count > 64) return 0;
    VkPhysicalDevice devices[64];
    INIT(vkEnumeratePhysicalDevices(gpu.instance, &count, devices));
    int best = 0;
    const char* wanted = getenv("MSR_VULKAN_DEVICE");
    VkPhysicalDeviceProperties selected = {0};
    u32 family = 0;
    for (u32 i = 0; i < count; i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        if (props.apiVersion < VK_API_VERSION_1_3 || props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
            (wanted && !strstr(props.deviceName, wanted))) continue;
        VkPhysicalDeviceVulkan13Features feature13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feature13};
        vkGetPhysicalDeviceFeatures2(devices[i], &features);
        VkFormatProperties depth;
        vkGetPhysicalDeviceFormatProperties(devices[i], depth_format, &depth);
        if (!feature13.dynamicRendering || !feature13.shaderDemoteToHelperInvocation || !features.features.logicOp ||
            !(depth.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) continue;
        int score = props.vendorID == 0x8086 && strstr(props.deviceName, "Arc") ? 3 :
                    props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
        if (score <= best) continue;
        u32 families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &families, NULL);
        if (!families || families > 64) continue;
        VkQueueFamilyProperties queues[64];
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &families, queues);
        for (u32 j = 0; j < families; j++) if (queues[j].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            gpu.physical = devices[i];
            selected = props;
            family = j;
            best = score;
            break;
        }
    }
    if (!gpu.physical) return 0;
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const VkPhysicalDeviceVulkan13Features feature13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .shaderDemoteToHelperInvocation = VK_TRUE, .dynamicRendering = VK_TRUE};
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(gpu.physical, &supported);
    gpu.use_geometry = supported.geometryShader;
    const VkPhysicalDeviceFeatures features = {.logicOp = VK_TRUE, .geometryShader = supported.geometryShader};
    const VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &feature13,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue, .pEnabledFeatures = &features};
    INIT(vkCreateDevice(gpu.physical, &device, NULL, &gpu.device));
    vkGetDeviceQueue(gpu.device, family, 0, &gpu.queue);
    vkGetPhysicalDeviceMemoryProperties(gpu.physical, &gpu.memory);
    gpu.uniform_align = selected.limits.minUniformBufferOffsetAlignment;
    if (gpu.uniform_align < 16) gpu.uniform_align = 16;
    gpu.storage_align = selected.limits.minStorageBufferOffsetAlignment;
    if (gpu.storage_align < 16) gpu.storage_align = 16;
    const VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    INIT(vkCreateCommandPool(gpu.device, &pool, NULL, &gpu.commands));
    const VkCommandBufferAllocateInfo cmd = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = gpu.commands, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    INIT(vkAllocateCommandBuffers(gpu.device, &cmd, &gpu.cmd));
    const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    INIT(vkCreateFence(gpu.device, &fence, NULL, &gpu.fence));
    msr_receipt("Vulkan graphics device: %s (API %u.%u.%u)", selected.deviceName,
                VK_API_VERSION_MAJOR(selected.apiVersion), VK_API_VERSION_MINOR(selected.apiVersion),
                VK_API_VERSION_PATCH(selected.apiVersion));
    return 1;
}

static int create_buffers(void) {
    const VkBufferCreateInfo staging = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = staging_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    INIT(vkCreateBuffer(gpu.device, &staging, NULL, &gpu.staging));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, gpu.staging, &req);
    u32 index = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (index == UINT32_MAX)
        index = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (index == UINT32_MAX) return 0;
    const VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, index};
    INIT(vkAllocateMemory(gpu.device, &alloc, NULL, &gpu.staging_memory));
    INIT(vkBindBufferMemory(gpu.device, gpu.staging, gpu.staging_memory, 0));
    void* mapped = NULL;
    INIT(vkMapMemory(gpu.device, gpu.staging_memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    gpu.mapped = mapped;

    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * SET_COUNT},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * SET_COUNT}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * SET_COUNT}};
    const VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = SET_COUNT, .poolSizeCount = 3, .pPoolSizes = sizes};
    INIT(vkCreateDescriptorPool(gpu.device, &pool, NULL, &gpu.sets));
    VkDescriptorSetLayoutBinding bindings[8];
    for (u32 i = 0; i < 4; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    bindings[4] = (VkDescriptorSetLayoutBinding){4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    for (u32 i = 5; i < 7; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL};
    bindings[7] = (VkDescriptorSetLayoutBinding){7, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 8, .pBindings = bindings};
    INIT(vkCreateDescriptorSetLayout(gpu.device, &layout, NULL, &gpu.set_layout));
    const VkPipelineLayoutCreateInfo pipeline = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &gpu.set_layout};
    INIT(vkCreatePipelineLayout(gpu.device, &pipeline, NULL, &gpu.pipeline_layout));
    const VkPipelineCacheCreateInfo cache = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    INIT(vkCreatePipelineCache(gpu.device, &cache, NULL, &gpu.pipeline_cache));
    return 1;
}

static int create_shaders(void) {
    VkShaderModuleCreateInfo module = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof desktop_vert, .pCode = desktop_vert};
    INIT(vkCreateShaderModule(gpu.device, &module, NULL, &gpu.vert));
    const struct { const u32* code; size_t bytes; } fragments[] = {{desktop_frag, sizeof desktop_frag},
        {early_frag, sizeof early_frag}, {depth_frag, sizeof depth_frag}, {early_depth_frag, sizeof early_depth_frag}};
    for (unsigned i = 0; i < 4; i++) {
        module.codeSize = fragments[i].bytes;
        module.pCode = fragments[i].code;
        INIT(vkCreateShaderModule(gpu.device, &module, NULL, &gpu.frag[i]));
    }
    module.codeSize = sizeof pica_vert;
    module.pCode = pica_vert;
    INIT(vkCreateShaderModule(gpu.device, &module, NULL, &gpu.pica_vertex));
    if (gpu.use_geometry) {
        module.codeSize = sizeof pica_geom;
        module.pCode = pica_geom;
        INIT(vkCreateShaderModule(gpu.device, &module, NULL, &gpu.geometry));
    }
    static const VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT};
    for (unsigned i = 0; i < 4; i++) for (unsigned j = 0; j < 4; j++) {
        const VkSamplerCreateInfo sampler = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = modes[i], .addressModeV = modes[j], .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        INIT(vkCreateSampler(gpu.device, &sampler, NULL, &gpu.samplers[i][j]));
    }
    if (!create_image(&gpu.white, 1, 1, color_format, VK_IMAGE_USAGE_SAMPLED_BIT, color_range) ||
        !create_image(&gpu.lut, 256, PICA_LUT_ROWS, VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT, color_range)) return 0;
    begin_commands();
    transition(&gpu.white, color_range);
    transition(&gpu.lut, color_range);
    VkDeviceSize offset = reserve(4, 16);
    memcpy(gpu.mapped + offset, (const u8[]){0, 0, 0, 255}, 4);
    upload(&gpu.white, 1, 1, offset);
    gpu.lut_version = UINT32_MAX;
    return 1;
}

void msr_vk_report(void) {
    if (!gpu.initialized) return;
    u64 sched_now_ns(void);
    double seconds = (msr_now_ns() - gpu.start_ns) / 1e9;
    double guest_seconds = sched_now_ns() / 1e9;
    msr_receipt("Vulkan: %u hardware draws (%u with GPU vertex shading), %u software fallbacks, %u submissions, %u readbacks, "
                "%u top-screen latches, %.1f s of guest time in %.1f s",
                gpu.gpu_draws, gpu.gpu_vertex_draws, gpu.cpu_draws, gpu.submissions, gpu.readbacks, gpu.frames, guest_seconds, seconds);
    msr_receipt("Vulkan: %u draws with specialized vertex shaders (%u pipelines)",
                gpu.specialized_vertex_draws, gpu.pipeline_count);
}

static void latch(int screen) {
    if (screen) return;
    vk_specialize_poll();
    gpu.epoch++;
    if (++gpu.frames == 60 || !(gpu.frames % 300)) msr_vk_report();
}

void msr_vk_stop(void) {
    pica_draw_hook = NULL;
    pica_sync_hook = NULL;
    pica_invalidate_hook = NULL;
    pica_fill_hook = NULL;
    pica_gx_hook = NULL;
    pica_latch_hook = NULL;
    gpu.initialized = 0;
    if (gpu.device) {
        vkDeviceWaitIdle(gpu.device);
        if (gpu.commands) vkDestroyCommandPool(gpu.device, gpu.commands, NULL);
        if (gpu.sets) vkDestroyDescriptorPool(gpu.device, gpu.sets, NULL);
        for (unsigned i = 0; i < PIPELINE_COUNT; i++)
            if (gpu.pipelines[i].pipeline) vkDestroyPipeline(gpu.device, gpu.pipelines[i].pipeline, NULL);
        vk_specialize_stop();
        if (gpu.pipeline_cache) vkDestroyPipelineCache(gpu.device, gpu.pipeline_cache, NULL);
        for (unsigned i = 0; i < TEXTURE_COUNT; i++) destroy_image(&gpu.textures[i].image);
        for (unsigned i = 0; i < SURFACE_COUNT; i++) destroy_image(&gpu.surfaces[i].image);
        destroy_image(&gpu.white);
        destroy_image(&gpu.lut);
        for (unsigned i = 0; i < 4; i++) for (unsigned j = 0; j < 4; j++)
            if (gpu.samplers[i][j]) vkDestroySampler(gpu.device, gpu.samplers[i][j], NULL);
        if (gpu.vert) vkDestroyShaderModule(gpu.device, gpu.vert, NULL);
        for (unsigned i = 0; i < 4; i++)
            if (gpu.frag[i]) vkDestroyShaderModule(gpu.device, gpu.frag[i], NULL);
        if (gpu.pica_vertex) vkDestroyShaderModule(gpu.device, gpu.pica_vertex, NULL);
        if (gpu.geometry) vkDestroyShaderModule(gpu.device, gpu.geometry, NULL);
        if (gpu.pipeline_layout) vkDestroyPipelineLayout(gpu.device, gpu.pipeline_layout, NULL);
        if (gpu.set_layout) vkDestroyDescriptorSetLayout(gpu.device, gpu.set_layout, NULL);
        if (gpu.mapped) vkUnmapMemory(gpu.device, gpu.staging_memory);
        if (gpu.staging) vkDestroyBuffer(gpu.device, gpu.staging, NULL);
        if (gpu.staging_memory) vkFreeMemory(gpu.device, gpu.staging_memory, NULL);
        if (gpu.fence) vkDestroyFence(gpu.device, gpu.fence, NULL);
        vkDestroyDevice(gpu.device, NULL);
    }
    if (gpu.instance) vkDestroyInstance(gpu.instance, NULL);
    memset(&gpu, 0, sizeof gpu);
}

int msr_vk_start(void) {
    if (!graphics_device() || !create_buffers() || !create_shaders()) {
        msr_vk_stop();
        return 0;
    }
    gpu.epoch = 1;
    gpu.start_ns = msr_now_ns();
    vk_specialize_start(gpu.device);
    const char* vertex = getenv("MSR_VULKAN_VERTEX");
    gpu.use_pica_vertex = (!vertex || strcmp(vertex, "cpu") != 0) && !getenv("MSR_TRACEDRAW") &&
                          !getenv("MSR_F24IN") && !getenv("MSR_F24POS");
    pica_draw_hook = draw_guest;
    pica_sync_hook = synchronize;
    pica_invalidate_hook = invalidate;
    pica_fill_hook = fill;
    pica_gx_hook = gx_transfer;
    pica_latch_hook = latch;
    gpu.initialized = 1;
    return 1;
}
