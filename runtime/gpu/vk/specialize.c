// Compile guest shaders on background workers while the general PICA shaders draw.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shaderc/shaderc.h>
#include <stdlib.h>
#include <string.h>
#include "pica.h"
#include "vsgen.h"
#include "specialize.h"

enum { JOB_COUNT = 1024, QUEUED = 1, READY, FAILED, INSTALLED };

typedef struct {
    VsConfig config;
    u32 code[4096], swizzle[128];
} VertexProgram;

typedef struct {
    u64 key;
    volatile LONG state;
    PTP_WORK work;
    shaderc_compilation_result_t binary;
    VkShaderModule module;
    VertexProgram* input;
} ShaderJob;

static ShaderJob jobs[JOB_COUNT];
static VkDevice device;
static PTP_POOL pool;
static TP_CALLBACK_ENVIRON environment;
static unsigned pending;

static char* vertex_source(ShaderJob* job) {
    char* source = vsgen_glsl(&job->input->config, NULL);
    if (!source) return NULL;
    char* storage = strstr(source, "std430, binding = 1");
    char* uniform = strstr(source, "std140, binding = 0");
    char* vertex_id = strstr(source, "gl_VertexID");
    if (!storage || !uniform || !vertex_id) { free(source); return NULL; }
    storage[strlen("std430, binding = ")] = '6';
    uniform[strlen("std140, binding = ")] = '7';
    const char builtin[] = "gl_VertexIndex";
    const char* suffix = vertex_id + strlen("gl_VertexID");
    size_t prefix = (size_t)(vertex_id - source);
    char* result = malloc(prefix + sizeof builtin + strlen(suffix));
    if (result) {
        memcpy(result, source, prefix);
        memcpy(result + prefix, builtin, sizeof builtin - 1);
        strcpy(result + prefix + sizeof builtin - 1, suffix);
    }
    free(source);
    return result;
}

static void CALLBACK compile_shader(PTP_CALLBACK_INSTANCE instance, void* context, PTP_WORK work) {
    (void)instance;
    (void)work;
    ShaderJob* job = context;
    char* source = vertex_source(job);
    free(job->input);
    job->input = NULL;
    if (source) {
        shaderc_compiler_t compiler = shaderc_compiler_initialize();
        shaderc_compile_options_t options = shaderc_compile_options_initialize();
        if (compiler && options) {
            shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
            shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
            job->binary = shaderc_compile_into_spv(compiler, source, strlen(source), shaderc_vertex_shader,
                                                   "guest.vert", "main", options);
        }
        if (options) shaderc_compile_options_release(options);
        if (compiler) shaderc_compiler_release(compiler);
        free(source);
    }
    InterlockedExchange(&job->state, job->binary && shaderc_result_get_compilation_status(job->binary) ==
                        shaderc_compilation_status_success ? READY : FAILED);
}

void vk_specialize_start(VkDevice vk_device) {
    const char* mode = getenv("MSR_VULKAN_SPECIALIZE");
    if (mode && !strcmp(mode, "0")) return;
    pool = CreateThreadpool(NULL);
    if (!pool) return;
    SetThreadpoolThreadMaximum(pool, 2);
    InitializeThreadpoolEnvironment(&environment);
    SetThreadpoolCallbackPool(&environment, pool);
    device = vk_device;
}

static void install(ShaderJob* job, LONG state) {
    if (state == READY) {
        VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaderc_result_get_length(job->binary),
            .pCode = (const uint32_t*)shaderc_result_get_bytes(job->binary)};
        if (vkCreateShaderModule(device, &info, NULL, &job->module) == VK_SUCCESS) job->state = INSTALLED;
        else job->state = FAILED;
    }
    if (job->binary) shaderc_result_release(job->binary);
    job->binary = NULL;
    CloseThreadpoolWork(job->work);
    job->work = NULL;
    pending--;
}

void vk_specialize_poll(void) {
    for (unsigned i = 0; pending && i < JOB_COUNT; i++) {
        ShaderJob* job = &jobs[i];
        if (!job->work) continue;
        LONG state = InterlockedCompareExchange(&job->state, 0, 0);
        if (state == READY || state == FAILED) install(job, state);
    }
}

unsigned vk_specialize_vertex(void) {
    if (!pool) return 0;
    u64 key = pica_vs_key();
    unsigned first = (unsigned)(key ^ (key >> 32)) & (JOB_COUNT - 1);
    for (unsigned step = 0; step < JOB_COUNT; step++) {
        unsigned slot = (first + step) & (JOB_COUNT - 1);
        ShaderJob* job = &jobs[slot];
        LONG state = InterlockedCompareExchange(&job->state, 0, 0);
        if (state && job->key != key) continue;
        if (state) {
            if (job->work && (state == READY || state == FAILED)) install(job, state);
            return job->module ? slot + 1 : 0;
        }
        if (pending >= 16) return 0;
        VertexProgram* input = malloc(sizeof *input);
        if (!input) return 0;
        job->input = input;
        job->key = key;
        const u32* r = g_pica.reg;
        memcpy(input->code, g_pica.vs.program, sizeof input->code);
        memcpy(input->swizzle, g_pica.vs.swizzle, sizeof input->swizzle);
        input->config = (VsConfig){.code = input->code, .swz = input->swizzle,
            .entry = r[0x2ba] & 0xffff, .outmask = r[0x2bd], .total = r[0x4f] & 7};
        memcpy(input->config.outmap, &r[0x50], sizeof input->config.outmap);
        job->work = CreateThreadpoolWork(compile_shader, job, &environment);
        if (!job->work) { free(job->input); job->input = NULL; return 0; }
        pending++;
        InterlockedExchange(&job->state, QUEUED);
        SubmitThreadpoolWork(job->work);
        return 0;
    }
    return 0;
}

VkShaderModule vk_specialize_module(unsigned handle) { return jobs[handle - 1].module; }

void vk_specialize_stop(void) {
    if (!pool) return;
    for (unsigned i = 0; i < JOB_COUNT; i++) {
        ShaderJob* job = &jobs[i];
        if (job->work) {
            WaitForThreadpoolWorkCallbacks(job->work, TRUE);
            CloseThreadpoolWork(job->work);
        }
        free(job->input);
        if (job->binary) shaderc_result_release(job->binary);
        if (job->module) vkDestroyShaderModule(device, job->module, NULL);
    }
    DestroyThreadpoolEnvironment(&environment);
    CloseThreadpool(pool);
    pool = NULL;
    pending = 0;
    memset(jobs, 0, sizeof jobs);
}
