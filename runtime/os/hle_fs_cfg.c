// MSR-nx: fs:USER (the game's own RomFS and its save data in a host folder) and cfg:u.
//
// Layouts follow fearkov/zakuro (MIT) fs.rs and cfg.rs and 3dbrew "Filesystem services". The
// SelfNCCH RomFS file is romfs.bin from its IVFC level 3 (offset 0x1000) to the end.
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include "hle.h"
#include "msr_log.h"
#ifdef __SWITCH__
#include <switch.h>
#include <malloc.h>
#endif

#define ARCHIVE_SELF_NCCH 0x3u
#define ARCHIVE_SAVEDATA  0x4u
#define ERR_NOT_FOUND     0xC8804478u
#define ERR_FILE_NOT_FOUND 0xC8804470u
#define ERR_PATH_NOT_FOUND 0xC8804471u
#define ERR_NOT_FORMATTED 0xC8A04554u
#define ERR_FILE_EXISTS   0xC82044B4u
#define ERR_DIR_EXISTS    0xC82044B9u
#define ERR_DIR_NOT_EMPTY 0xC92044F0u
#define ERR_INVALID_PATH  0xE0E046BEu
#define ERR_NOT_MOUNTED   0xC8A0445Au
#define ERR_UNSUPPORTED   0xE0C046BEu
#define OPEN_WRITE  2u
#define OPEN_CREATE 4u

extern char msr_extract_dir[512];
char msr_save_dir[512];   // host folder that holds the save data archive

typedef struct {
    FILE* fp;
    u64 base, size;
    int writable;
    int romfs;   // the game's romfs.bin: reads go through the chunk cache
    int game_save, written;   // the save archive's GameData.bin, and written since it was opened
} HostFile;

// Called when the game closes its save file (GameData.bin) after writing it: co-op keeps player
// two's own save data beside it (coop_test.c).
void (*msr_save_written)(void);

#define MAX_FILES 64
static HostFile g_files[MAX_FILES];

typedef struct {
    int used;
    char names[64][64];
    u8 is_dir[64];
    u64 sizes[64];
    int count, cursor;
} HostDir;

#define MAX_DIRS 8
static HostDir g_dirs[MAX_DIRS];

static int seek64(FILE* fp, u64 off) {
#ifdef _WIN32
    return _fseeki64(fp, (long long)off, SEEK_SET);
#else
    return fseeko(fp, (off_t)off, SEEK_SET);
#endif
}

static u64 size_of(FILE* fp) {
#ifdef _WIN32
    _fseeki64(fp, 0, SEEK_END);
    return (u64)_ftelli64(fp);
#else
    fseeko(fp, 0, SEEK_END);
    return (u64)ftello(fp);
#endif
}

static int add_file(FILE* fp, u64 base, int writable) {
    for (int k = 1; k < MAX_FILES; k++)
        if (!g_files[k].fp) {
            g_files[k].fp = fp;
            g_files[k].base = base;
            g_files[k].size = size_of(fp) - base;
            g_files[k].writable = writable;
            g_files[k].romfs = 0;
            g_files[k].game_save = g_files[k].written = 0;
            return k;
        }
    fclose(fp);
    return -1;
}

static u32 file_session(int f) {
    u32 h = k_new(OBJ_SESSION, "fs:file");
    k_get(h)->addr = (u32)f;
    return h;
}

// ---- save data: a host folder, "formatted" once it holds a .format file -----------------------

// Reads an fs path (empty, ASCII or UTF-16) into a relative host path. 0 if it is not allowed.
static int read_path(u32 type, u32 ptr, u32 size, char* out, int n) {
    int j = 0;
    out[0] = 0;
    if (type == 1) return 1;                       // empty: the archive root
    if (type != 3 && type != 4) return 0;
    for (u32 k = 0; k < size && j < n - 1; k += type == 4 ? 2 : 1) {
        u32 ch = type == 4 ? rd16(ptr + k) : rd8(ptr + k);
        if (!ch) break;
        if (ch > 0x7E) ch = '_';
        out[j++] = ch == '\\' ? '/' : (char)ch;
    }
    out[j] = 0;
    if (strstr(out, "..")) return 0;
    return 1;
}

// The writable archives are host folders: save data (4) in msr_save_dir, extdata (6) and shared
// extdata (7, SM3DL keeps a file there) in msr_save_dir + "_ext6" / "_ext7". g_root is the folder of
// the archive the current request is for (select_root).
static char g_root[600];
static u32 g_root_archive = ARCHIVE_SAVEDATA;
static int make_dir(const char* p);
static int select_root(u32 archive) {
    g_root_archive = archive;
    if (archive == ARCHIVE_SAVEDATA) { snprintf(g_root, sizeof g_root, "%s", msr_save_dir); return 1; }
    if (archive == 6 || archive == 7) {
        snprintf(g_root, sizeof g_root, "%s_ext%X", msr_save_dir, archive);
        make_dir(g_root);
        return 1;
    }
    if (archive == 9) {   // the 3DS's SD card (the photo album's "Save to SD Card": DCIM, the camera's
                          // phtcache.bin): a folder 3ds_sd next to the save folder
        snprintf(g_root, sizeof g_root, "%s", msr_save_dir);
        char* sl = strrchr(g_root, '/');
        if (sl) snprintf(sl, sizeof g_root - (size_t)(sl - g_root), "/3ds_sd");
        else snprintf(g_root, sizeof g_root, "3ds_sd");
        make_dir(g_root);
        return 1;
    }
    return 0;
}

static void host_path(const char* rel, char* out, int n) {
    if (!g_root[0]) select_root(ARCHIVE_SAVEDATA);
    snprintf(out, n, "%s/%s", g_root, rel[0] == '/' ? rel + 1 : rel);
    int len = (int)strlen(out);
    while (len > 0 && out[len - 1] == '/') out[--len] = 0;
}

static int is_formatted(void) {
    if (g_root_archive != ARCHIVE_SAVEDATA) return 1;   // extdata: always there
    char p[600];
    snprintf(p, sizeof p, "%s/.format", msr_save_dir);
    FILE* f = fopen(p, "rb");
    if (f) fclose(f);
    return f != 0;
}

static int path_kind(const char* host) {   // 0 missing, 1 file, 2 directory
    struct stat st;
    if (stat(host, &st)) return 0;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

static int parent_exists(const char* host) {
    char p[600];
    snprintf(p, sizeof p, "%s", host);
    char* slash = strrchr(p, '/');
    if (!slash) return 1;
    *slash = 0;
    return path_kind(p) == 2;
}

static int make_dir(const char* p) {
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0777);
#endif
}

static u32 save_format(void) {
    make_dir(msr_save_dir);
    char p[600];
    snprintf(p, sizeof p, "%s/.format", msr_save_dir);
    FILE* f = fopen(p, "wb");
    if (!f) return ERR_INVALID_PATH;
    fclose(f);
    msr_receipt("fs: save data formatted (%s)", msr_save_dir);
    return 0;
}

static u32 save_open_file(const char* rel, u32 flags, int* fidx) {
    char hp[600];
    host_path(rel, hp, sizeof hp);
    int kind = path_kind(hp);
    if (kind == 2) return 0xE0C04702u;
    if (kind == 0) {
        if (!(flags & OPEN_CREATE)) return ERR_FILE_NOT_FOUND;
        if (!parent_exists(hp)) return ERR_PATH_NOT_FOUND;
        FILE* f = fopen(hp, "wb");
        if (!f) return ERR_INVALID_PATH;
        fclose(f);
    }
    FILE* fp = fopen(hp, (flags & OPEN_WRITE) ? "r+b" : "rb");
    if (!fp) return ERR_FILE_NOT_FOUND;
    *fidx = add_file(fp, 0, (flags & OPEN_WRITE) != 0);
    return *fidx < 0 ? ERR_UNSUPPORTED : 0;
}

static u32 save_open_dir(const char* rel, int* didx) {
    char hp[600];
    host_path(rel, hp, sizeof hp);
    if (path_kind(hp) != 2) return ERR_PATH_NOT_FOUND;
    DIR* d = opendir(hp);
    if (!d) return ERR_PATH_NOT_FOUND;
    int k;
    for (k = 0; k < MAX_DIRS && g_dirs[k].used; k++) {}
    if (k == MAX_DIRS) { closedir(d); return ERR_UNSUPPORTED; }
    HostDir* hd = &g_dirs[k];
    memset(hd, 0, sizeof *hd);
    hd->used = 1;
    struct dirent* de;
    while ((de = readdir(d)) && hd->count < 64) {
        if (de->d_name[0] == '.') continue;   // ".", ".." and our .format marker
        char ep[900];
        snprintf(ep, sizeof ep, "%s/%s", hp, de->d_name);
        struct stat st;
        if (stat(ep, &st)) continue;
        snprintf(hd->names[hd->count], 64, "%s", de->d_name);
        hd->is_dir[hd->count] = S_ISDIR(st.st_mode) != 0;
        hd->sizes[hd->count] = S_ISDIR(st.st_mode) ? 0 : (u64)st.st_size;
        hd->count++;
    }
    closedir(d);
    *didx = k;
    return 0;
}

// One FSDir:Read entry (0x228 bytes): UTF-16 name, 8.3 name and extension, flags, size.
static void write_dir_entry(u32 dst, HostDir* hd, int i) {
    for (u32 k = 0; k < 0x228; k++) wr8(dst + k, 0);
    const char* name = hd->names[i];
    for (int k = 0; name[k] && k < 0x105; k++) wr16(dst + 2 * k, (u8)name[k]);
    const char* dot = hd->is_dir[i] ? 0 : strrchr(name, '.');
    int stem = dot ? (int)(dot - name) : (int)strlen(name);
    for (int k = 0; k < stem && k < 8; k++) wr8(dst + 0x20C + k, (u8)toupper((u8)name[k]));
    if (dot) for (int k = 0; dot[1 + k] && k < 3; k++) wr8(dst + 0x216 + k, (u8)toupper((u8)dot[1 + k]));
    wr8(dst + 0x21A, 1);
    wr8(dst + 0x21C, hd->is_dir[i]);
    wr8(dst + 0x21E, !hd->is_dir[i]);
    wr32(dst + 0x220, (u32)hd->sizes[i]);
    wr32(dst + 0x224, (u32)(hd->sizes[i] >> 32));
}

static int open_romfs(void) {
    char path[600];
    snprintf(path, sizeof path, "%s/romfs.bin", msr_extract_dir);
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        msr_receipt("fs: cannot open %s", path);
        return -1;
    }
    int k = add_file(fp, 0x1000, 0);
    if (k > 0) g_files[k].romfs = 1;
    return k;
}

// RomFS chunk cache: the game reads its archives in many small pieces (about 16 KB on average),
// and on the Switch each seek and read on the SD card costs about a millisecond while every game
// thread waits. The RomFS is read in 256 KB chunks and kept for later reads, up to the whole RomFS
// when there is memory for it (on the Switch: what the system says is free, less 384 MB; 128 MB at
// least). On the Switch a low-priority host thread also reads the rest of the RomFS into it from the
// first read on (its own file handle; a lock around the table), so even a course's first load comes
// from memory once it has caught up (about 300 MB, a few seconds of the title screen).
#include <pthread.h>
#define RC_SHIFT 18
#define RC_SIZE (1u << RC_SHIFT)
static u8** g_rc;
static u32 g_rc_chunks, g_rc_bytes, g_rc_max;
static int g_rc_full;
static pthread_mutex_t g_rc_lock = PTHREAD_MUTEX_INITIALIZER;
static u64 g_rc_base, g_rc_size;
// a chunk read into the cache (the lock held by the caller); 0 when it cannot be (cache full)
static u8* rc_fill(FILE* fp, u32 c) {
    u64 cstart = (u64)c << RC_SHIFT;
    u32 clen = g_rc_size - cstart < RC_SIZE ? (u32)(g_rc_size - cstart) : RC_SIZE;
    if (g_rc_bytes + clen > g_rc_max) { g_rc_full = 1; return 0; }
    u8* chunk = (u8*)malloc(clen);
    if (!chunk) { g_rc_full = 1; return 0; }
    seek64(fp, g_rc_base + cstart);
    if (fread(chunk, 1, clen, fp) != clen) { free(chunk); return 0; }
    g_rc[c] = chunk; g_rc_bytes += clen;
    return chunk;
}
#ifdef __SWITCH__
static void* rc_prefetch(void* arg) {
    FILE* fp = (FILE*)arg;
    u64 t0 = msr_now_ns();
    u32 done = 0;
    for (u32 c = 0; c < g_rc_chunks && !g_rc_full; c++) {
        pthread_mutex_lock(&g_rc_lock);
        if (!g_rc[c] && rc_fill(fp, c)) done++;
        pthread_mutex_unlock(&g_rc_lock);
        svcSleepThread(500000);   // half a millisecond between chunks: the game's own reads go first
    }
    fclose(fp);
    msr_receipt("fs: RomFS read ahead into memory: %u chunks in %.1f s, cache %u MB%s", done, (msr_now_ns() - t0) / 1e9,
                g_rc_bytes >> 20, g_rc_full ? " (full)" : "");
    return 0;
}
#endif
static void rc_init(HostFile* f) {
    g_rc_base = f->base; g_rc_size = f->size;
    g_rc_chunks = (u32)((f->size + RC_SIZE - 1) >> RC_SHIFT);
    g_rc = (u8**)calloc(g_rc_chunks, sizeof(u8*));
    if (!g_rc) { g_rc_full = 1; return; }
    u64 want = (u64)g_rc_chunks << RC_SHIFT;
    g_rc_max = (u32)(want < (512ull << 20) ? want : (512ull << 20));
#ifdef __SWITCH__
    // the heap libnx set up at start (all of the application's memory): what malloc has not taken yet
    extern char* fake_heap_end;
    struct mallinfo mi = mallinfo();
    char* brk = (char*)sbrk(0);
    u64 avail = (u64)(fake_heap_end > brk ? fake_heap_end - brk : 0) + (u64)mi.fordblks;
    u64 room = avail > (384ull << 20) ? avail - (384ull << 20) : 0;
    if (room < (128ull << 20)) room = 128ull << 20;
    if (g_rc_max > room) g_rc_max = (u32)room;
    msr_receipt("fs: RomFS cache up to %u MB (%llu MB of the heap free)", g_rc_max >> 20, (unsigned long long)(avail >> 20));
    char path[600];
    snprintf(path, sizeof path, "%s/romfs.bin", msr_extract_dir);
    FILE* fp = fopen(path, "rb");
    if (fp && g_rc_max >= want) {   // all of it fits: read it ahead
        pthread_t th; pthread_attr_t at;
        pthread_attr_init(&at);
        if (pthread_create(&th, &at, rc_prefetch, fp) == 0) pthread_detach(th); else fclose(fp);
    } else if (fp) fclose(fp);
#endif
}
static u32 romfs_read(HostFile* f, u64 off, u8* dst, u32 want) {
    if (!g_rc && !g_rc_full) rc_init(f);
    u32 got = 0;
    while (got < want) {
        u64 pos = off + got;
        u32 c = (u32)(pos >> RC_SHIFT), in = (u32)(pos & (RC_SIZE - 1));
        u32 n = RC_SIZE - in < want - got ? RC_SIZE - in : want - got;
        pthread_mutex_lock(&g_rc_lock);
        u8* chunk = g_rc && c < g_rc_chunks ? g_rc[c] : 0;
        if (!chunk && g_rc && c < g_rc_chunks && !g_rc_full) chunk = rc_fill(f->fp, c);
        if (chunk) memcpy(dst + got, chunk + in, n);
        pthread_mutex_unlock(&g_rc_lock);
        if (!chunk) {   // not cached (cache full): straight from the file
            seek64(f->fp, f->base + pos);
            u32 r = (u32)fread(dst + got, 1, n, f->fp);
            got += r;
            if (r < n) break;
            continue;
        }
        got += n;
    }
    return got;
}
unsigned msr_romfs_cache_mb(void) { return g_rc_bytes >> 20; }

// Another title's content (archive 0x2345678A, path: title id low, high, media type): served from
// <extract dir>/sys_<title id>.romfs, the title's RomFS as dumped (IVFC level 3 at 0x1000, like
// romfs.bin). SM3DL reads the system Mii Data archive (0004009B00010202, CFL_Res.dat) this way.
#define ARCHIVE_NCCH_OTHER 0x2345678Au
static u32 g_other_lo, g_other_hi;
static void sysdata_path(u32 hi, u32 lo, char* out, int n) {
    snprintf(out, n, "%s/sys_%08X%08X.romfs", msr_extract_dir, hi, lo);
}
int msr_sysdata_present(u32 hi, u32 lo) {
    char p[600];
    sysdata_path(hi, lo, p, sizeof p);
    FILE* f = fopen(p, "rb");
    if (f) fclose(f);
    return f != 0;
}
// The game's Mii setup (F_0010D298) is skipped without the Mii Data archive: tools/gen/generate.py
int msr_mii_data_present(void) {
    static int known = -1;
    if (known < 0) {
        known = msr_sysdata_present(0x0004009Bu, 0x00010202u);
        msr_receipt("fs: system Mii Data archive (sys_0004009B00010202.romfs) %s",
                    known ? "found" : "missing: Mii features off");
    }
    return known;
}

// Opens a file of an archive. Returns a file session handle or 0 with *err set.
static u32 open_file(u32 archive_id, u32 path_type, u32 path_ptr, u32 path_size, u32 flags, u32* err) {
    if (archive_id == ARCHIVE_SELF_NCCH && path_type == 2 && path_size >= 4 && rd32(path_ptr) == 0) {
        int f = open_romfs();
        if (f < 0) { *err = ERR_NOT_FOUND; return 0; }
        u32 h = file_session(f);
        msr_receipt("fs: opened the RomFS (%llu bytes) -> %X", (unsigned long long)g_files[f].size, h);
        return h;
    }
    if (archive_id == ARCHIVE_SELF_NCCH && path_type == 2 && path_size >= 12 && rd32(path_ptr) == 2) {
        // a file of the game's ExeFS (path: 2, then its 8-byte name). The game reads "icon" (the
        // SMDH, title and icon) to set up its StreetPass box; extract_3ds.py writes it as icon.bin.
        char name[9] = {0}, p[600];
        for (int k = 0; k < 8; k++) name[k] = (char)rd8(path_ptr + 4 + k);
        snprintf(p, sizeof p, "%s/%s.bin", msr_extract_dir, name);
        FILE* fp = !strcmp(name, "icon") ? fopen(p, "rb") : 0;
        if (!fp) {
            msr_receipt("fs: ExeFS file \"%s\" of the game: %s", name, !strcmp(name, "icon") ? "icon.bin missing (run tools/extract_3ds.py again)" : "not served");
            *err = ERR_NOT_FOUND;
            return 0;
        }
        u32 h = file_session(add_file(fp, 0, 0));
        msr_receipt("fs: opened the game's ExeFS file \"%s\" -> %X", name, h);
        return h;
    }
    if (archive_id == ARCHIVE_NCCH_OTHER) {
        char p[600];
        sysdata_path(g_other_hi, g_other_lo, p, sizeof p);
        FILE* fp = fopen(p, "rb");
        if (!fp) {
            msr_receipt("fs: title %08X%08X content: %s missing", g_other_hi, g_other_lo, p);
            *err = ERR_NOT_FOUND;
            return 0;
        }
        u32 h = file_session(add_file(fp, 0x1000, 0));
        msr_receipt("fs: opened title %08X%08X's RomFS -> %X", g_other_hi, g_other_lo, h);
        return h;
    }
    char rel[256];
    if (select_root(archive_id)) {
        if (!is_formatted()) { *err = ERR_NOT_FORMATTED; return 0; }
        if (!read_path(path_type, path_ptr, path_size, rel, sizeof rel)) { *err = ERR_INVALID_PATH; return 0; }
        int f = -1;
        *err = save_open_file(rel, flags, &f);
        if (!*err && f > 0 && archive_id == ARCHIVE_SAVEDATA && strstr(rel, "GameData.bin")) g_files[f].game_save = 1;
        msr_receipt("fs: archive %X open \"%s\" flags %X -> %08X", archive_id, rel, flags, *err);
        return *err ? 0 : file_session(f);
    }
    read_path(path_type, path_ptr, path_size, rel, sizeof rel);
    msr_receipt("fs: open archive %X path type %u \"%s\" (%u bytes: %08X %08X %08X) (not supported yet)", archive_id, path_type, rel,
                path_size, path_size >= 4 ? rd32(path_ptr) : 0, path_size >= 8 ? rd32(path_ptr + 4) : 0, path_size >= 12 ? rd32(path_ptr + 8) : 0);
    *err = ERR_NOT_FOUND;
    return 0;
}

unsigned long long msr_fs_bytes;
static int fs_file(Ipc* q, KObject* o) {
    HostFile* f = &g_files[o->addr];
    switch (q->cmd) {
    case 0x0802: {  // Read(offset u64, size, buffer descriptor, pointer) -> bytes read
        u64 off = (u64)ipc_get(q, 1) | ((u64)ipc_get(q, 2) << 32);
        u32 size = ipc_get(q, 3), dst = ipc_get(q, 5);
        u32 got = 0;
        if (f->fp && off < f->size) {
            u64 left = f->size - off;
            u32 want = left < size ? (u32)left : size;
            MSR_PERF_BEGIN(PERF_FS_READ);
            if (f->romfs) {
                got = romfs_read(f, off, g_mem + dst, want);
                {   // streamed music is read block after block: a read that goes back inside a stream
                    // being read is the tune starting over (or looping); each in the receipt
                    static struct { u64 start, next; u64 at; } st[4];
                    static unsigned logged;
                    extern u64 sched_now_ns(void);
                    if (want >= 0x1000u && want <= 0x20000u) {
                        int hit = -1, old = 0;
                        for (int k = 0; k < 4; k++) {
                            if (st[k].next && off >= st[k].start && off <= st[k].next + 0x40000u) { hit = k; break; }
                            if (st[k].at < st[old].at) old = k;
                        }
                        if (hit < 0) { hit = old; st[hit].start = off; st[hit].next = off; }
                        else if (off + 0x8000u < st[hit].next && logged < 200) {
                            logged++;
                            msr_receipt("sound: the stream read at %llX went back from %llX to %llX at %.1f s (the tune starts over or loops)",
                                        (unsigned long long)st[hit].start, (unsigned long long)st[hit].next, (unsigned long long)off, sched_now_ns() / 1e9);
                        }
                        st[hit].next = off + want;
                        st[hit].at = sched_now_ns();
                    }
                }
                static int check = -1;   // MSR_RCCHECK: every cached read compared with a direct one
                if (check < 0) check = getenv("MSR_RCCHECK") != 0;
                if (check) {
                    u8* t = (u8*)malloc(want ? want : 1);
                    seek64(f->fp, f->base + off);
                    u32 g2 = (u32)fread(t, 1, want, f->fp);
                    if (g2 != got || memcmp(t, g_mem + dst, got)) msr_receipt("fs: RomFS cache MISMATCH at %llX size %X", (unsigned long long)off, want);
                    else { static unsigned ok; if (++ok % 500 == 0) msr_receipt("fs: RomFS cache check %u reads equal", ok); }
                    free(t);
                }
            }
            else {
                seek64(f->fp, f->base + off);
                got = (u32)fread(g_mem + dst, 1, want, f->fp);
            }
            { extern unsigned long long msr_fs_read_ns; extern unsigned msr_fs_reads;
              msr_fs_read_ns += msr_now_ns() - msr_perf_t0_PERF_FS_READ; msr_fs_reads++; }
            MSR_PERF_END(PERF_FS_READ);
            msr_fs_bytes += got;
            { extern void (*pica_invalidate_hook)(u32, u32); void interp_join(void); if (pica_invalidate_hook) { interp_join(); pica_invalidate_hook(dst, got); } }
        }
        msr_log("fs: read %X bytes at %llX -> %08X (%X read)", size, (unsigned long long)off, dst, got);
        ipc_set(q, 0, IPC_HDR(0x0802, 2, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, got);
        ipc_set(q, 3, (size << 4) | 0xC);
        ipc_set(q, 4, dst);
        return 1;
    }
    case 0x0803: {  // Write(offset u64, size, flags, descriptor, pointer) -> bytes written
        u64 off = (u64)ipc_get(q, 1) | ((u64)ipc_get(q, 2) << 32);
        u32 size = ipc_get(q, 3), src = ipc_get(q, 6), put = 0;
        if (f->fp && f->writable) {
            seek64(f->fp, f->base + off);
            put = (u32)fwrite(g_mem + src, 1, size, f->fp);
            fflush(f->fp);
            if (off + put > f->size) f->size = off + put;
            if (put) f->written = 1;
        }
        msr_log("fs: write %X bytes at %llX (%X written)", size, (unsigned long long)off, put);
        ipc_set(q, 0, IPC_HDR(0x0803, 2, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, put);
        ipc_set(q, 3, (size << 4) | 0xA);
        ipc_set(q, 4, src);
        return 1;
    }
    case 0x0804: {  // GetSize
        u32 w[2] = {(u32)f->size, (u32)(f->size >> 32)};
        ipc_reply(q, w, 2);
        return 1;
    }
    case 0x0805: {  // SetSize(size u64)
        u64 size = (u64)ipc_get(q, 1) | ((u64)ipc_get(q, 2) << 32);
        if (f->fp && f->writable && size > f->size) {   // growing: zero fill
            seek64(f->fp, f->base + size - 1);
            fputc(0, f->fp);
            fflush(f->fp);
        }
        f->size = size;   // shrinking is kept logically; the host file keeps its tail
        ipc_reply(q, 0, 0);
        return 1;
    }
    case 0x0806: {  // GetAttributes
        u32 w[1] = {0};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0808: {  // Close
        if (f->fp) fclose(f->fp);
        int saved = f->game_save && f->written;
        f->fp = 0; f->romfs = 0;   // the game closes the session handle itself
        f->game_save = f->written = 0;
        if (saved && msr_save_written) msr_save_written();
        ipc_reply(q, 0, 0);
        return 1;
    }
    case 0x0807: case 0x0809: case 0x080A:  // SetAttributes, Flush, SetPriority
        ipc_reply(q, 0, 0);
        return 1;
    case 0x080B: {  // GetPriority
        u32 w[1] = {0};
        ipc_reply(q, w, 1);
        return 1;
    }
    }
    return 0;
}

static int fs_dir(Ipc* q, KObject* o) {
    HostDir* d = &g_dirs[o->addr];
    switch (q->cmd) {
    case 0x0801: {  // Read(count, descriptor, buffer) -> entries read
        u32 count = ipc_get(q, 1), desc = ipc_get(q, 2), dst = ipc_get(q, 3), n = 0;
        while (n < count && d->cursor < d->count) write_dir_entry(dst + 0x228 * n++, d, d->cursor++);
        ipc_set(q, 0, IPC_HDR(0x0801, 2, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, n);
        ipc_set(q, 3, desc);
        ipc_set(q, 4, dst);
        return 1;
    }
    case 0x0802:  // Close
        d->used = 0;
        ipc_reply(q, 0, 0);
        return 1;
    }
    return 0;
}

// Archive handles are u64: low word 0x10000 | archive id.
static u32 archive_of(Ipc* q, int word) { return ipc_get(q, word) & 0xFFFF; }

static u32 save_path_arg(Ipc* q, int type_w, int size_w, int ptr_w, char* rel, int n) {
    if (!is_formatted()) return ERR_NOT_FORMATTED;
    if (!read_path(ipc_get(q, type_w), ipc_get(q, ptr_w), ipc_get(q, size_w), rel, n)) return ERR_INVALID_PATH;
    return 0;
}

static void reply_result(Ipc* q, u32 r) {
    if (r) ipc_error(q, r); else ipc_reply(q, 0, 0);
}

int svc_fs(Ipc* q) {
    KObject* o = k_get(q->handle);
    if (o && !strcmp(o->name, "fs:file")) return fs_file(q, o);
    if (o && !strcmp(o->name, "fs:dir")) return fs_dir(q, o);
    char rel[256], hp[600];
    switch (q->cmd) {
    case 0x0801: case 0x0861: case 0x0862:  // Initialize, InitializeWithSdkVersion, SetPriority
    case 0x0840: case 0x085A: case 0x085D: case 0x086E:
        ipc_reply(q, 0, 0);
        return 1;
    case 0x0863: case 0x0813: {  // GetPriority, GetCardType
        u32 w[1] = {0};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0817: case 0x0818: case 0x0821: case 0x083D: {  // SD detected/writable, card inserted, ext data access
        u32 w[1] = {1};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0812: {  // GetFreeBytes
        u32 w[2] = {0x20000000u, 0};
        ipc_reply(q, w, 2);
        return 1;
    }
    case 0x0814: case 0x0815: case 0x0849: {  // archive resource: sector, cluster, total, free
        u32 w[4] = {0x200, 0x4000, 0x80000, 0x80000};
        ipc_reply(q, w, 4);
        return 1;
    }
    case 0x086F: {  // GetThisSaveDataSecureValue: none
        u32 w[4] = {0, 0, 0, 0};
        ipc_reply(q, w, 4);
        return 1;
    }
    case 0x0803: {  // OpenFileDirectly(transaction, archive id, archive path type/size, file path
                    // type/size, flags, attributes, archive path, file path)
        u32 err = 0;
        if (ipc_get(q, 2) == ARCHIVE_NCCH_OTHER && ipc_get(q, 3) == 2 && ipc_get(q, 4) >= 8) {
            g_other_lo = rd32(ipc_get(q, 10));
            g_other_hi = rd32(ipc_get(q, 10) + 4);
        }
        if (ipc_get(q, 2) != ARCHIVE_SELF_NCCH && ipc_get(q, 2) != ARCHIVE_SAVEDATA && ipc_get(q, 3) == 2) {
            u32 ap = ipc_get(q, 10), an = ipc_get(q, 4);
            msr_receipt("fs: OpenFileDirectly archive %X binary path (%u bytes): %08X %08X %08X %08X",
                        ipc_get(q, 2), an, an > 0 ? rd32(ap) : 0, an > 4 ? rd32(ap + 4) : 0,
                        an > 8 ? rd32(ap + 8) : 0, an > 12 ? rd32(ap + 12) : 0);
        }
        u32 h = open_file(ipc_get(q, 2), ipc_get(q, 5), ipc_get(q, 12), ipc_get(q, 6), ipc_get(q, 7), &err);
        if (!h) { ipc_error(q, err); return 1; }
        ipc_set(q, 0, IPC_HDR(0x0803, 1, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, 0x10);
        ipc_set(q, 3, h);
        return 1;
    }
    case 0x080C: {  // OpenArchive(archive id, path type, path size, path) -> archive handle (u64)
        u32 id = ipc_get(q, 1);
        select_root(id);
        if (id == ARCHIVE_SAVEDATA && !is_formatted()) {
            msr_receipt("fs: OpenArchive save data: not formatted yet");
            ipc_error(q, ERR_NOT_FORMATTED);
            return 1;
        }
        msr_receipt("fs: OpenArchive %X", id);
        u32 w[2] = {0x10000u | id, 0};
        ipc_reply(q, w, 2);
        return 1;
    }
    case 0x0802: {  // OpenFile(transaction, archive handle u64, path type/size, flags, attributes, path)
        u32 err = 0;
        u32 h = open_file(archive_of(q, 2), ipc_get(q, 4), ipc_get(q, 9), ipc_get(q, 5), ipc_get(q, 6), &err);
        if (!h) { ipc_error(q, err); return 1; }
        ipc_set(q, 0, IPC_HDR(0x0802, 1, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, 0x10);
        ipc_set(q, 3, h);
        return 1;
    }
    case 0x0804: case 0x0806: case 0x0807: {  // DeleteFile / DeleteDirectory(Recursively)
        u32 r = !select_root(archive_of(q, 2)) ? ERR_UNSUPPORTED : save_path_arg(q, 4, 5, 7, rel, sizeof rel);
        if (!r) {
            host_path(rel, hp, sizeof hp);
            int kind = path_kind(hp);
            if (q->cmd == 0x0804) r = kind == 1 ? (remove(hp) ? ERR_INVALID_PATH : 0) : ERR_FILE_NOT_FOUND;
            else r = kind == 2 ? (rmdir(hp) ? ERR_DIR_NOT_EMPTY : 0) : ERR_PATH_NOT_FOUND;
        }
        msr_receipt("fs: save data delete \"%s\" -> %08X", rel, r);
        reply_result(q, r);
        return 1;
    }
    case 0x0805: case 0x080A: {  // RenameFile / RenameDirectory
        char rel2[256], hp2[600];
        u32 r = !select_root(archive_of(q, 2)) ? ERR_UNSUPPORTED : save_path_arg(q, 4, 5, 11, rel, sizeof rel);
        if (!r) r = save_path_arg(q, 8, 9, 13, rel2, sizeof rel2);
        if (!r) {
            host_path(rel, hp, sizeof hp);
            host_path(rel2, hp2, sizeof hp2);
            if (path_kind(hp2)) r = q->cmd == 0x0805 ? ERR_FILE_EXISTS : ERR_DIR_EXISTS;
            else if (rename(hp, hp2)) r = ERR_NOT_FOUND;
        }
        msr_receipt("fs: save data rename \"%s\" -> \"%s\" -> %08X", rel, rel2, r);
        reply_result(q, r);
        return 1;
    }
    case 0x0808: {  // CreateFile(transaction, archive u64, path type, path size, attributes, size u64, path)
        u32 r = !select_root(archive_of(q, 2)) ? ERR_UNSUPPORTED : save_path_arg(q, 4, 5, 10, rel, sizeof rel);
        u64 size = (u64)ipc_get(q, 7) | ((u64)ipc_get(q, 8) << 32);
        if (!r) {
            host_path(rel, hp, sizeof hp);
            if (path_kind(hp)) r = ERR_FILE_EXISTS;
            else if (!parent_exists(hp)) r = ERR_PATH_NOT_FOUND;
            else {
                FILE* f = fopen(hp, "wb");
                if (!f) r = ERR_INVALID_PATH;
                else {
                    if (size) { seek64(f, size - 1); fputc(0, f); }
                    fclose(f);
                }
            }
        }
        msr_receipt("fs: archive %X create file \"%s\" (%llX bytes) -> %08X", g_root_archive, rel, (unsigned long long)size, r);
        reply_result(q, r);
        return 1;
    }
    case 0x0809: {  // CreateDirectory(transaction, archive u64, path type, path size, attributes, path)
        u32 r = !select_root(archive_of(q, 2)) ? ERR_UNSUPPORTED : save_path_arg(q, 4, 5, 8, rel, sizeof rel);
        if (!r) {
            host_path(rel, hp, sizeof hp);
            if (path_kind(hp)) r = ERR_DIR_EXISTS;
            else if (!parent_exists(hp)) r = ERR_PATH_NOT_FOUND;
            else if (make_dir(hp)) r = ERR_INVALID_PATH;
        }
        msr_receipt("fs: save data create directory \"%s\" -> %08X", rel, r);
        reply_result(q, r);
        return 1;
    }
    case 0x080B: {  // OpenDirectory(archive u64, path type, path size, path)
        u32 r = !select_root(archive_of(q, 1)) ? ERR_UNSUPPORTED : save_path_arg(q, 3, 4, 6, rel, sizeof rel);
        int d = -1;
        if (!r) r = save_open_dir(rel, &d);
        msr_receipt("fs: save data open directory \"%s\" -> %08X", rel, r);
        if (r) { ipc_error(q, r); return 1; }
        u32 h = k_new(OBJ_SESSION, "fs:dir");
        k_get(h)->addr = (u32)d;
        ipc_set(q, 0, IPC_HDR(0x080B, 1, 2));
        ipc_set(q, 1, 0);
        ipc_set(q, 2, 0x10);
        ipc_set(q, 3, h);
        return 1;
    }
    case 0x080D: {  // ControlArchive(archive u64, action, input size, output size, descriptors): commit
        u32 d[4];
        for (int k = 0; k < 4; k++) d[k] = ipc_get(q, 6 + k);
        ipc_set(q, 0, IPC_HDR(0x080D, 1, 4));
        ipc_set(q, 1, 0);
        for (int k = 0; k < 4; k++) ipc_set(q, 2 + k, d[k]);
        return 1;
    }
    case 0x080E:  // CloseArchive
        ipc_reply(q, 0, 0);
        return 1;
    case 0x080F:  // FormatThisUserSaveData
        reply_result(q, save_format());
        return 1;
    case 0x084C:  // FormatSaveData(archive id, ...)
        reply_result(q, ipc_get(q, 1) == ARCHIVE_SAVEDATA ? save_format() : ERR_INVALID_PATH);
        return 1;
    case 0x0845:  // GetFormatInfo(archive id, path type, path size, path)
        if (ipc_get(q, 1) == ARCHIVE_SAVEDATA && is_formatted()) {
            u32 w[4] = {0x80000, 16, 16, 0};
            ipc_reply(q, w, 4);
        } else ipc_error(q, ERR_NOT_FORMATTED);
        return 1;
    }
    return 0;
}

int svc_cfg(Ipc* q) {
    switch (q->cmd) {
    case 0x0001: {  // GetConfigInfoBlk2(size, block id, descriptor, pointer)
        u32 size = ipc_get(q, 1), id = ipc_get(q, 2), out = ipc_get(q, 4);
        for (u32 k = 0; k < size; k++) wr8(out + k, 0);
        if (id == 0x000A0002 && size) wr8(out, 1);                   // language: English
        if ((id == 0x000B0000 || id == 0x000B0001) && size >= 4) wr8(out + 3, 49);  // USA
        if (id == 0x000A0001 && size >= 2) { wr8(out, 1); wr8(out + 1, 1); }       // birthday
        if (id == 0x000D0000 && size >= 2) { wr8(out, 0x7F); wr8(out + 1, 0x7F); } // EULA version accepted
        if (id == 0x00070001 && size) wr8(out, 1);                                  // sound output: stereo
        if (id == 0x00050005) {   // stereo camera settings: the values a retail console ships with
            static const float k[8] = {62.0f, 289.0f, 76.80000305f, 46.08000183f, 10.0f, 5.0f, 55.58000183f, 21.56999969f};
            for (u32 k2 = 0; k2 < 8 && 4 * k2 + 4 <= size; k2++) { u32 v; memcpy(&v, &k[k2], 4); wr32(out + 4 * k2, v); }
        }
        if (id == 0x000A0000) {   // user name, UTF-16
            const char* n = "Samus";
            for (u32 k2 = 0; n[k2] && 2 * k2 + 2 <= size; k2++) wr16(out + 2 * k2, (u8)n[k2]);
        }
        msr_log("cfg: block %08X (%u bytes)", id, size);
        ipc_reply(q, 0, 0);
        return 1;
    }
    case 0x0002: {  // SecureInfoGetRegion: USA
        u32 w[1] = {1};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0003: {  // GenHashConsoleUnique
        u32 w[2] = {0x335A4155u, 0x00005255u};
        ipc_reply(q, w, 2);
        return 1;
    }
    case 0x0004: case 0x0006: {  // GetRegionCanadaUSA: yes; GetModelNintendo2DS: not a 2DS
        u32 w[1] = {1};
        ipc_reply(q, w, 1);
        return 1;
    }
    case 0x0005: {  // GetSystemModel: Old 3DS
        u32 w[1] = {0};
        ipc_reply(q, w, 1);
        return 1;
    }
    }
    return 0;
}

// The user's own Mii for saved files that have none (generate.py 0x264BDC). mii.cfsd is a Mii's
// 0x60 bytes of store data (what a Mii QR code holds; tools/mii_qr.py makes it from the code's 112
// bytes), in the game folder (probe: the run folder, or MSR_MII). A file record keeps its owner Mii
// at [record + 0x20] and its creation date at +0x28; only a file that exists and has an all-zero
// Mii is given it: an empty slot must stay empty, that is how the game tells a new file.
void msr_user_mii(u32 rec) {
    static u8 mii[0x60];
    static int have = -1;
    if (have < 0) {
        have = 0;
#ifdef __SWITCH__
        FILE* f = fopen("sdmc:/switch/sm3dl/mii.cfsd", "rb");
#else
        FILE* f = fopen(getenv("MSR_MII") ? getenv("MSR_MII") : "mii.cfsd", "rb");
#endif
        if (f) {
            size_t n = fread(mii, 1, sizeof mii, f);
            fclose(f);
            unsigned crc = 0;   // CRC-16/XMODEM over the first 0x5E bytes, stored big-endian after them
            for (int i = 0; i < 0x5E; i++) { crc ^= (unsigned)mii[i] << 8; for (int k = 0; k < 8; k++) crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF; }
            have = n == sizeof mii && crc == ((unsigned)mii[0x5E] << 8 | mii[0x5F]);
            msr_receipt("mii: the user's own Mii (mii.cfsd) %s", have ? "loaded" : "is not valid Mii data: left out");
        }
    }
    if (!have || !rec) return;
    u32 m = rd32(rec + 0x20u);
    if (!m || !(rd32(rec + 0x28u) | rd32(rec + 0x2Cu))) return;
    for (u32 i = 0; i < 0x60u; i++) if (rd8(m + i)) return;
    memcpy(g_mem + m, mii, sizeof mii);
    msr_receipt("mii: a saved file without an owner Mii takes the user's own");
}
