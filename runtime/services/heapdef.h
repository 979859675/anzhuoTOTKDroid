// The game's HeapDef (System/HeapSize/Product.Nin_NX_NVN.HeapDef.byml.zs, zstd-compressed BYML): the sizes of the
// game's heaps in KiB. heapdef_grow raises DynamicTextureAllocatorMem and Graphics (which carves it out) by the same
// amount, so the game's texture allocator has room for what a mod or a larger output needs. fs.c serves the grown table
// and the kernel's SetHeapSize adds the same amount to the guest heap (settings heap_grow_mb). Ported from valentderah/
// totk-pc-recomp (runtime/resolution.c, MIT; see NOTICE.md).
#pragma once
#include <stddef.h>
#include <stdint.h>

// The table in[0..n) grown by grow_kib: *out a zstd frame (malloc'd, *out_n its size), *dta_kib and *gfx_kib the
// shipped sizes. Returns 0 when the table cannot be read, with *why the reason.
int heapdef_grow(const uint8_t *in, size_t n, uint32_t grow_kib, uint8_t **out, size_t *out_n, int32_t *dta_kib,
                 int32_t *gfx_kib, const char **why);
