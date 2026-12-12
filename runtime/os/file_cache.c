// SM3DL-nx: the game's file cache across scene changes.
//
// The game keeps the files it has read in one array of requests (0xBC bytes each: +8 name chars,
// +0x50 state, 3 = loaded, +0x94 heap, +0xB8 the loaded archive). F_00109264 looks a name up there
// before reading a file again. After a file is picked on the file select screen, a background step
// ("second resident", F_00154DB0 state 2) reads ~70 always-needed archives into the resident heap
// through that cache, ahead of the scenes that use them. Every scene change empties the whole array
// (F_001BB8FC -> F_001C4EA0), so the map and the first course read each of those archives again
// into the resident heap: the 3.3 MB heap ran out and the second copies' textures went into VRAM
// a later scene reuses (the item box mushroom).
//
// Here the clear keeps the requests whose data is in the resident heap, which lives for the whole
// game, and new requests reuse the emptied slots (F_00289C50 only ever appends). The array's four
// users are covered: the clear, new requests, the lookup (an emptied slot's name is empty) and the
// wait for all requests (F_001C4F04, which must skip emptied slots).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "msr_cpu.h"
#include "msr_log.h"

void F_001BF804(Cpu* __restrict c);
void F_00288CF0(Cpu* __restrict c);

#define SLOT 0xBCu
static u32 g_res_heap, g_arr;
static int g_warm;
static int g_on = -1;
static int on(void) {
    if (g_on < 0) {
#ifdef __SWITCH__
        g_on = 1;
#else
        g_on = getenv("MSR_NO_FILE_CACHE_KEEP") == 0;
#endif
    }
    return g_on;
}

// Around the second-resident step's call (0x154E78), and every request made (F_00289C50, its heap).
void msr_fc_warm(int w) { g_warm = w; }
void msr_fc_request_heap(u32 heap) {
    if (g_warm && heap && !g_res_heap) { g_res_heap = heap; msr_receipt("file cache: resident heap %08X", heap); }
}

u32 msr_fc_res_heap(void) { return g_res_heap; }

// The model setup (F_0027264C, 0x2727C4: r9 = memory area for its buffers, [r5+0x94] its heap). The
// game's VRAM is a frame allocator rewound at every scene change to a mark saved when the scene
// starts (F_001C0ED4 / F_0024F208); a resident model set up during the World map got VRAM after
// that mark, and the next scene's uploads overwrote its vertices (the item box mushroom drawn with
// positions near 1e33). Resident-heap models keep their buffers in FCRAM, in the resident heap.
u32 msr_fc_model_area(u32 heap, u32 area) {
    if (!on() || !g_res_heap || heap != g_res_heap || area == 0x10000u) return area;
    static unsigned n;
    if (n++ < 4) msr_log("file cache: resident model buffers in FCRAM (was area %X)", area);
    return 0x10000u;
}

static u32 slot(u32 arr, u32 i) { return rd32(arr + 4) + i * SLOT; }
static int empty(u32 req) { u32 nm = rd32(req + 8); return rd32(req + 0x50) == 0 && (!nm || !g_mem[nm]); }

// F_001C4EA0 (arr = {capacity, slots, count}); 1 when it was done here.
unsigned long long msr_fs_read_ns;   // all file reads since start (time in them, count): the load log
unsigned msr_fs_reads;
volatile unsigned msr_scene_changes;
// Test option: World 1's course list swapped with world N's (1-based, 2 to 17: 9 is the final
// castle's world, 10 to 17 the special worlds) in the game's course table (GameSystemDataTable's
// CourseList.byml, kept in memory once loaded), so a save with World 1 open reaches the other
// worlds' courses: 1-1 loads world N's first course and so on. Done when F_0016A114 is about to
// read the table (0x16A170), which copies what it needs. Probe: MSR_WORLD_SWAP=N; Switch:
// world_swap.txt holding N in the game folder. "N a b" instead swaps only World 1's 1-1 and 1-2
// slots with world N's slots a and b (0 is the start pipe, 1 the first course, 7 the castle or
// airship), for courses a save cannot reach on the map: "9 3 7" the final world's lava course and
// last castle. Looked for at each scene change until found.
static int g_swap = -1, g_sa, g_sb, g_swap_done;
void msr_world_swap(void) {
#ifdef _WIN32
    int msr_coop_final_test_world(void);
    const int final_world = msr_coop_final_test_world();
#else
    const int final_world = 0;
#endif
    if (g_swap < 0) {
        g_swap = 0;
#ifdef __SWITCH__
        FILE* f = fopen("sdmc:/switch/sm3dl/world_swap.txt", "r");
        if (f) { if (fscanf(f, "%d %d %d", &g_swap, &g_sa, &g_sb) < 1) g_swap = 0; fclose(f); }
#else
        const char* e = getenv("MSR_WORLD_SWAP");
        if (e && sscanf(e, "%d %d %d", &g_swap, &g_sa, &g_sb) < 1) g_swap = 0;
#endif
        if (final_world) g_swap = final_world;
        else if (g_swap) msr_receipt("test: World 1's courses swapped with world %d's (slots %d, %d) once the course table is loaded", g_swap, g_sa, g_sb);
    }
    if (g_swap_done || g_swap < 1 || (g_swap < 2 && g_sa <= 0)) return;   // world 1 only with slots
    // the BYML header: "YB", version 1, key table 0x10, string table 0x70, root 0xD94
    static const u8 sig[16] = {'Y', 'B', 1, 0, 0x10, 0, 0, 0, 0x70, 0, 0, 0, 0x94, 0x0D, 0, 0};
    for (u32 a = 0x14000000u; a < 0x18000000u; a += 4) {
        if (g_mem[a] != 'Y' || memcmp(g_mem + a, sig, 16)) continue;
        u32 root = a + 0xD94;
        if (g_mem[root] != 0xC1 || g_mem[root + 7] != 0xC0) continue;   // {Worlds: array}
        u32 arr = a + rd32(root + 8), n = rd32(arr) >> 8;
        if (g_mem[arr] != 0xC0 || n < (u32)g_swap) continue;
        u32 vo = arr + 4 + ((n + 3) & ~3u);
        // the values inside each course's entry are swapped (the game keeps pointers to the
        // world and course entries): {Worlds: [{Course: [{key: value}]}]}
        u32 c1 = a + rd32(a + rd32(vo) + 8), cn = a + rd32(a + rd32(vo + 4 * (g_swap - 1)) + 8);   // each world's Course array
        u32 n1 = rd32(c1) >> 8, nn = rd32(cn) >> 8, done = 0;
        for (u32 k = 0; k < n1 && k < nn; k++) {
            u32 kn = k;   // world N's slot paired with World 1's slot k
            if (final_world) {
                if (k != 1) continue;
                kn = final_world == 9 ? 7 : 0;   // World 8's last castle or Special 8's crown.
            } else if (g_sa > 0) { if (k == 1) kn = (u32)g_sa; else if (k == 2 && g_sb > 0) kn = (u32)g_sb; else continue; }
            if (kn >= nn) continue;
            u32 d1 = a + rd32(c1 + 4 + ((n1 + 3) & ~3u) + 4 * k), dn = a + rd32(cn + 4 + ((nn + 3) & ~3u) + 4 * kn);
            u32 m1 = rd32(d1) >> 8, mn = rd32(dn) >> 8;
            for (u32 i = 0; i < m1; i++)
                for (u32 j = 0; j < mn; j++) {
                    u32 e1 = d1 + 4 + 8 * i, en = dn + 4 + 8 * j;
                    u32 v1 = rd32(e1 + 4), vn = rd32(en + 4), t1 = rd32(e1), tn = rd32(en);
                    u32 key = t1 & 0xFFFFFFu;
                    if (key != (tn & 0xFFFFFFu)) continue;
                    if (final_world && key != 3 && key != 4) continue;   // Scenario and Stage only
                    if (final_world == 9 && key == 4) {
                        // The world table names the approach to the last castle. The door
                        // normally loads KoopaLastStage separately, where the pole lives.
                        u32 strings = a + rd32(a + 8);
                        u32 name = strings + rd32(strings + 4 + 4 * vn);
                        static const char approach[] = "KoopaLavaTruckStage", arena[] = "KoopaLastStage";
                        if (memcmp(g_mem + name, approach, sizeof approach) == 0)
                            memcpy(g_mem + name, arena, sizeof arena);
                    }
                    wr32(e1, key | (tn & 0xFF000000u));
                    wr32(e1 + 4, vn);
                    if (!final_world) {
                        wr32(en, key | (t1 & 0xFF000000u));
                        wr32(en + 4, v1);
                    }
                    done++;
                }
        }
        if (final_world) msr_receipt("2P test: opening %s through the first course slot",
                                    final_world == 9 ? "World 8 final castle" : "Special 8-Crown");
        else msr_receipt("test: course table at %08X, World 1 and world %d swapped (%u values)", a, g_swap, done);
        g_swap_done = 1;
        return;
    }
}

int msr_fc_clear(Cpu* c, u32 arr) {
    msr_scene_changes++;
    msr_world_swap();
    if (!on() || !g_res_heap) return 0;
    g_arr = arr;
    u32 cap = rd32(arr), n = rd32(arr + 8), keep = 0, kept = 0;
    for (u32 i = 0; i < n && i < cap; i++) {
        u32 req = slot(arr, i);
        if (rd32(req + 0x94) == g_res_heap && rd32(req + 0x50) == 3) { keep = i + 1; kept++; continue; }
        if (empty(req)) continue;
        c->r[0] = req;
        F_001BF804(c);
    }
    wr32(arr + 8, keep);
    static unsigned nlog;
    if (nlog++ < 8) msr_log("file cache: scene change keeps %u of %u (count %u)", kept, n, keep);
    return 1;
}

// The resident heap (a frame heap) emptied (F_002F3104) or destroyed (F_002F30B0): the kept files
// are gone with it, so their requests are emptied now and the game's own clear is back until the
// next file is picked.
void msr_fc_heap_reset(Cpu* c, u32 heap) {
    if (!g_res_heap || heap != g_res_heap) return;
    u32 r0 = c->r[0], r1 = c->r[1], r2 = c->r[2], r3 = c->r[3], dropped = 0;
    if (g_arr) {
        u32 cap = rd32(g_arr), n = rd32(g_arr + 8);
        for (u32 i = 0; i < n && i < cap; i++) {
            u32 req = slot(g_arr, i);
            if (rd32(req + 0x94) != g_res_heap || empty(req)) continue;
            c->r[0] = req;
            F_001BF804(c);
            dropped++;
        }
    }
    c->r[0] = r0; c->r[1] = r1; c->r[2] = r2; c->r[3] = r3;
    msr_receipt("file cache: resident heap %08X reset, %u kept files dropped", heap, dropped);
    g_res_heap = 0;
}

// F_001C4F04 waits for every request below the count that is not loaded (state 3); the game's
// clear never left an emptied one below the count, this one does: those count as done.
int msr_fc_is_empty(u32 req) { return on() && g_arr && empty(req); }

// F_00289C50 (r0 = arr, r1 name, r2 heap, r3): an emptied slot below the count, or 0.
u32 msr_fc_free_slot(u32 arr) {
    if (!on() || !g_res_heap) return 0;
    u32 cap = rd32(arr), n = rd32(arr + 8);
    for (u32 i = 0; i < n && i < cap; i++) {
        u32 req = slot(arr, i);
        if (empty(req)) return req;
    }
    return 0;
}
