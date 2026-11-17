// MSR-nx: logs. msr.log gets everything; receipt.txt gets the probe's summary lines.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "msr_log.h"

static FILE* g_log;
static FILE* g_receipt;
int msr_full_log = 1;   // the detailed msr.log; the Switch build turns it off unless asked for

void msr_log_open(const char* dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/msr.log", dir);
    if (msr_full_log) g_log = fopen(path, "w");
    snprintf(path, sizeof path, "%s/receipt.txt", dir);
    g_receipt = fopen(path, "w");
}

static void vlog(FILE* f, const char* fmt, va_list ap) {
    if (!f) return;
    vfprintf(f, fmt, ap);
    fputc('\n', f);
    fflush(f);
}

void msr_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(g_log, fmt, ap);
    va_end(ap);
}

#ifdef __SWITCH__
// The Switch: receipt lines are written by a thread of their own. Each line was written and flushed
// to the SD card by whoever logged it, and the report every 5 s (some 30 lines) held the game up for
// 100 to 125 ms each time: a freeze every 5 seconds in play (user, 11-15: "significant stuttering").
#include <pthread.h>
#include <unistd.h>
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static char* q_buf;
static size_t q_len, q_cap;
static pthread_t q_th;
static int q_started;
static volatile int q_stop;
static void q_write(void) {
    pthread_mutex_lock(&q_lock);
    char* b = q_buf; size_t n = q_len;
    q_buf = 0; q_len = q_cap = 0;
    pthread_mutex_unlock(&q_lock);
    if (!b) return;
    if (g_receipt) { fwrite(b, 1, n, g_receipt); fflush(g_receipt); }
    fwrite(b, 1, n, stdout); fflush(stdout);
    if (g_log) { fwrite(b, 1, n, g_log); fflush(g_log); }
    free(b);
}
static void* q_main(void* arg) {
    (void)arg;
    while (!q_stop) { usleep(200000); q_write(); }
    return 0;
}
static void q_finish(void) {
    if (q_started) { q_stop = 1; pthread_join(q_th, 0); q_started = 0; q_stop = 0; }
    q_write();
}
void msr_receipt(const char* fmt, ...) {
    char line[1536];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    pthread_mutex_lock(&q_lock);
    if (q_len + (size_t)n > q_cap && q_cap < (4u << 20)) {
        size_t nc = q_cap ? q_cap * 2 : 16384;
        while (nc < q_len + (size_t)n) nc *= 2;
        char* nb = (char*)realloc(q_buf, nc);
        if (nb) { q_buf = nb; q_cap = nc; }
    }
    if (q_len + (size_t)n <= q_cap) { memcpy(q_buf + q_len, line, (size_t)n); q_len += (size_t)n; }
    if (!q_started) q_started = pthread_create(&q_th, 0, q_main, 0) == 0;
    pthread_mutex_unlock(&q_lock);
}
#else
void msr_receipt(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(g_receipt, fmt, ap);
    va_end(ap);
    va_start(ap, fmt);
    vlog(stdout, fmt, ap);   // the window shows the receipt too
    va_end(ap);
    va_start(ap, fmt);
    vlog(g_log, fmt, ap);
    va_end(ap);
}
#endif

void msr_dump_state(Cpu* c);
void msr_dump_trace(void);

void msr_fatal(Cpu* c, const char* why) {
    msr_receipt("stopped: %s", why);
    if (c) msr_dump_state(c);
    msr_dump_trace();
    msr_log_close();
    exit(2);
}

void msr_log_close(void) {
#ifdef __SWITCH__
    q_finish();
#endif
    if (g_log) fclose(g_log);
    if (g_receipt) fclose(g_receipt);
    g_log = g_receipt = 0;
}

unsigned long long msr_perf_ns[PERF_COUNT];
unsigned msr_perf_n[PERF_COUNT];

void msr_perf_report(double seconds) {
    static const char* names[PERF_COUNT] = {"transfers", "copies", "readbacks", "surface uploads",
                                            "texture uploads", "vertex fetch", "GPU waits", "present", "file reads", "in-between frames", "their matching", "command lists", "draw records and blends", "draws in the renderer"};
    char line[900];
    int n = 0;
    for (int k = 0; k < PERF_COUNT; k++) {
        if (!msr_perf_n[k]) continue;
        n += snprintf(line + n, sizeof line - n, "%s%s %u in %.0f ms", n ? ", " : "", names[k], msr_perf_n[k],
                      msr_perf_ns[k] / 1e6);
        if (n >= (int)sizeof line) break;
        msr_perf_ns[k] = 0;
        msr_perf_n[k] = 0;
    }
    msr_receipt("  time per %.1f s: %s", seconds, n ? line : "(nothing measured)");
}
