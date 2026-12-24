// MSR-nx probe: loads the game's code into the guest window and runs it from the entry point
// until it stops (a kernel call limit, a fatal error, a crash or ExitProcess). Writes msr.log and
// receipt.txt into the output folder.
//
// Usage: msr_probe <extract folder with code.bin and exheader.bin> <output folder>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include "msr_cpu.h"
#include "msr_log.h"
#include "msr_mem.h"
#include "sched.h"
#include "boot.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

void msr_run(Cpu* c, u32 entry, u32 stop);
void msr_svc_summary(void);
void msr_dump_state(Cpu* c);
extern unsigned msr_svc_limit;
extern int msr_full_log;


#ifdef MSR_TRACE
const char* msr_trace_ring[64];
unsigned msr_trace_pos;
#endif

void msr_dump_trace(void) {
#ifdef MSR_TRACE
    msr_receipt("last functions entered (oldest first):");
    for (unsigned k = 0; k < 64; k++) {
        const char* n = msr_trace_ring[(msr_trace_pos + k) & 63];
        if (n) msr_receipt("  %s", n);
    }
#endif
}

static void crashed(unsigned long code, const void* where, int is_write) {
    u64 a = (u64)(uintptr_t)where;
    u64 base = (u64)(uintptr_t)g_mem;
    if (a >= base && a < base + (1ull << 32))
        msr_receipt("crash: %s guest address %08X (not committed memory)", is_write ? "write to" : "read of",
                    (u32)(a - base));
    else
        msr_receipt("crash: host exception %lX at host address %p", code, where);
    msr_dump_trace();
    msr_svc_summary();
    msr_log_close();
}

#ifdef _WIN32
static LONG WINAPI on_exception(EXCEPTION_POINTERS* ep) {
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    msr_receipt("Windows exception %lX at image offset %llX", (unsigned long)r->ExceptionCode,
                (unsigned long long)((uintptr_t)r->ExceptionAddress - (uintptr_t)GetModuleHandleW(NULL)));
    const void* where = r->ExceptionAddress;
    int is_write = 0;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        is_write = r->ExceptionInformation[0] == 1;
        where = (const void*)r->ExceptionInformation[1];
    }
    crashed(r->ExceptionCode, where, is_write);
    ExitProcess(3);
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
static void on_signal(int sig, siginfo_t* si, void* ctx) {
    (void)ctx;
    crashed((unsigned long)sig, si->si_addr, 0);
    _exit(3);
}
#endif


static int run_game(const char* data, const char* output, int interactive) {
    if (interactive) msr_full_log = getenv("MSR_LOG") != NULL;
    msr_log_open(output);
    int hardware = 0;
#ifdef MSR_WINDOWS_FRONTEND
    int msr_vk_start(void);
    const char* renderer = getenv("MSR_RENDERER");
    int require_gpu = renderer && strcmp(renderer, "vulkan") == 0;
    if (require_gpu || (interactive && !(renderer && strcmp(renderer, "cpu") == 0))) {
        hardware = msr_vk_start();
        if (!hardware) msr_receipt("Vulkan: no compatible graphics device or initialization failed");
        if (!hardware && require_gpu) { msr_log_close(); return 1; }
    }
#endif
    msr_receipt("SM3DL-nx (%s, %s)", interactive ? "Windows" : "probe",
                hardware ? "Vulkan PICA rasterization" : "PICA200 software renderer");
#ifdef _WIN32
    // Leave handled exceptions, including debugger notifications, to Windows.
    SetUnhandledExceptionFilter(on_exception);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
#endif
    if (!interactive) {
        extern char msr_frames_dir[512];
        snprintf(msr_frames_dir, sizeof msr_frames_dir, "%s/frames", output);
#ifdef _WIN32
        _mkdir(msr_frames_dir);
#else
        mkdir(msr_frames_dir, 0777);
#endif
    }
    {
        extern u64 msr_time_limit_ns;
        extern unsigned msr_frame_every;
        const char* e = getenv("MSR_SECONDS");
        if (interactive) {
            msr_time_limit_ns = ~(u64)0;
            msr_svc_limit = ~0u;
        }
        if (e) msr_time_limit_ns = (u64)atoi(e) * 1000000000ull;
        if (getenv("MSR_FPS60")) {   // the port menu's 60 fps (os/sched.c)
            extern volatile u32 msr_frame_limit_ms;
            extern volatile int msr_fps60;
            msr_frame_limit_ms = 16; msr_fps60 = 1;
        }
        e = getenv("MSR_FS_DUMP");   // file to collect the fragment configurations in
        if (e) { extern const char* pica_fs_dump_path; pica_fs_dump_path = e; }
        e = getenv("MSR_VS_DUMP");   // file to collect the game's vertex shader configurations in
        if (e) { extern const char* pica_vs_dump_path; pica_vs_dump_path = e; }
        if (getenv("MSR_MOONJUMP")) { extern volatile u32 msr_cheat_moonjump; float f = (float)atof(getenv("MSR_MOONJUMP")); memcpy((void*)&msr_cheat_moonjump, &f, 4); }   // cheat test: the speed
        e = getenv("MSR_FRAME_EVERY");
        if (e) msr_frame_every = (unsigned)atoi(e);
        e = getenv("MSR_EYESKIP");   // 0: draw the right eye (os/hle_hid_gsp.c)
        if (e && e[0] == '0') { extern int msr_eye_skip_on; msr_eye_skip_on = 0; }
        {
            extern int msr_no_right_eye;
            const char* n = getenv("MSR_NO_RIGHT_EYE");
            msr_no_right_eye = n ? n[0] == '1' : interactive;
        }
        e = getenv("MSR_EYE");   // 1: right eye reuse (gpu/eye_reuse.c)
        if (e && e[0] == '1') { void eye_reuse_set(int on); eye_reuse_set(1); }
    }
    { extern char msr_save_dir[512]; snprintf(msr_save_dir, sizeof msr_save_dir, "%s/save", output); }
#ifdef MSR_VS_CHECK
    { void vs_check_install(void); vs_check_install(); }
#endif
    Cpu* c = msr_boot(data);
    if (!c) { msr_log_close(); return 1; }
    if (getenv("MSR_REPLAY")) {   // replay one captured frame on the reference renderer, then stop
        int msr_replay(const char* path, const char* out_dir);
        int rc = msr_replay(getenv("MSR_REPLAY"), output);
        msr_log_close();
        return rc;
    }
    msr_run(c, MSR_CODE_BASE, 0xFFFFFFF0u);
    msr_receipt("the entry function returned");
    msr_dump_state(c);
    sched_summary();
    msr_log_close();
    return 0;
}
int main(int argc, char** argv) {
#ifdef MSR_WINDOWS_FRONTEND
    int interactive = argc < 2 || strcmp(argv[1], "--headless") != 0;
    int first = interactive ? 1 : 2;
    if (argc != first + 2) {
        fprintf(stderr, "usage: sm3dl.exe [--headless] <game data folder> <output folder>\n");
        return 1;
    }
    const char* output = argv[first + 1];
    struct stat info;
    _mkdir(output);
    if (stat(output, &info) || !(info.st_mode & S_IFDIR)) {
        fprintf(stderr, "Could not open the output folder: %s\n", output);
        return 1;
    }
    void pica_raster_start(void);
    void pica_raster_stop(void);
    pica_raster_start();
    if (interactive) {
        int msr_win_run(const char*, const char*, int (*)(const char*, const char*, int));
        return msr_win_run(argv[first], output, run_game);
    }
    int result = run_game(argv[first], output, 0);
    void msr_vk_stop(void);
    msr_vk_stop();
    pica_raster_stop();
    return result;
#else
    if (argc < 3) {
        fprintf(stderr, "usage: msr_probe <extract folder> <output folder>\n");
        return 1;
    }
    return run_game(argv[1], argv[2], 0);
#endif
}

void msr_pin_core(int core) { (void)core; }
