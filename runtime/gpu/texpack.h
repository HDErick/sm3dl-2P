// SM3DL-nx: HD texture packs (gpu/texpack.c, tools/texpack.py).
#pragma once
#include <stddef.h>
#include "msr_cpu.h"

typedef struct {
    u64 hash;                 // CityHash64 of the original texture's bytes
    u16 w, h;                 // the replacement's largest level
    u16 orig_w, orig_h;       // the game texture it replaces
    u8 orig_fmt, bc, levels, pad;   // bc: 1 = BC1, 3 = BC3
    u32 offset, size;         // its levels in the file
    u32 pad2;
} TexPackEntry;   // 32 bytes, as tools/texpack.py writes it
_Static_assert(sizeof(TexPackEntry) == 32, "pack index entry");

u64 msr_city64(const u8* s, size_t n);
int texpack_open(const char* path);
int texpack_loaded(void);
// The replacement for a texture (its bytes in memory, size, PICA format), or 0.
const TexPackEntry* texpack_find(const u8* data, u32 w, u32 h, u32 fmt);
int texpack_read(const TexPackEntry* e, void* dst);
// The whole file's size, and reading all of it into dst (the entries' offsets index it).
u32 texpack_file_size(void);
int texpack_read_all(void* dst, u32 size);
extern unsigned texpack_hits, texpack_misses;
