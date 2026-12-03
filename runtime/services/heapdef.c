// The game's HeapDef: see heapdef.h. The BYML reader is the one of valentderah/totk-pc-recomp's resolution.c (MIT).
#include <stdlib.h>
#include <string.h>

#include "heapdef.h"
#include "restbl.h"
#include "zstd.h"

// BYML version 2..7, little endian ("YB"): a hash node is {u8 0xC1, u24 count} and count entries {u24 key index,
// u8 type, u32 value}; an int (type 0xD1) is stored in the entry, so a size changes in place.
typedef struct { uint8_t *p; size_t n; uint32_t keys; } Byml;

static int u32_at(const Byml *b, size_t off, uint32_t *v) {
    if (off + 4 > b->n) return 0;
    memcpy(v, b->p + off, 4);
    return 1;
}

static const char *key_name(const Byml *b, uint32_t k) {
    uint32_t head, at;
    if (!u32_at(b, b->keys, &head) || (head & 0xff) != 0xc2 || k >= head >> 8 || !u32_at(b, b->keys + 4 + 4 * k, &at) ||
        b->keys + at >= b->n || !memchr(b->p + b->keys + at, 0, b->n - b->keys - at))
        return NULL;
    return (const char *)b->p + b->keys + at;
}

// The offset of the value of hash node `node`'s entry `name`, which must have type `type`; 0 when there is none.
static size_t field(const Byml *b, uint32_t node, const char *name, uint8_t type) {
    uint32_t head;
    if (!u32_at(b, node, &head) || (head & 0xff) != 0xc1) return 0;
    for (uint32_t i = 0; i < head >> 8; i++) {
        uint32_t e;
        if (!u32_at(b, node + 4 + 8 * (size_t)i, &e)) return 0;
        const char *k = key_name(b, e & 0xffffff);
        if (k && !strcmp(k, name)) return e >> 24 == type ? node + 8 + 8 * (size_t)i : 0;
    }
    return 0;
}

static size_t heap_size_field(const Byml *b, uint32_t heaps, const char *heap) {
    size_t at = field(b, heaps, heap, 0xc1);
    uint32_t node;
    return at && u32_at(b, at, &node) ? field(b, node, "Size", 0xd1) : 0;
}

// The decompressed table of the zstd frame in[0..n) into b (b.p malloc'd) and its "Heaps" node; 0 when it is not one.
static int heapdef_open(const uint8_t *in, size_t n, Byml *b, uint32_t *heaps, const char **why) {
    b->p = NULL;
    unsigned long long raw = ZSTD_getFrameContentSize(in, n);
    if (raw == ZSTD_CONTENTSIZE_UNKNOWN || raw == ZSTD_CONTENTSIZE_ERROR || raw > (64u << 20)) {
        *why = "it is not a zstd frame with a size";
        return 0;
    }
    *b = (Byml){malloc((size_t)raw), (size_t)raw, 0};
    if (!b->p) {
        *why = "out of memory";
        return 0;
    }
    size_t got = ZSTD_decompress(b->p, b->n, in, n);
    uint32_t root;
    uint16_t ver = 0;
    if (!ZSTD_isError(got) && got == b->n && b->n >= 16) memcpy(&ver, b->p + 2, 2);
    size_t heaps_at = 0;
    if (ver >= 2 && ver <= 7 && !memcmp(b->p, "YB", 2) && u32_at(b, 4, &b->keys) && u32_at(b, 12, &root) &&
        (heaps_at = field(b, root, "Heaps", 0xc1)) && u32_at(b, heaps_at, heaps))
        return 1;
    free(b->p);
    b->p = NULL;
    *why = "it is not a HeapDef table (BYML version 2..7 with a Heaps node)";
    return 0;
}

int heapdef_grow(const uint8_t *in, size_t n, uint32_t grow_kib, uint8_t **out, size_t *out_n, int32_t *dta_kib,
                 int32_t *gfx_kib, const char **why) {
    *out = NULL;
    *out_n = 0;
    *why = NULL;
    Byml b = {0};
    uint32_t heaps = 0;
    if (!heapdef_open(in, n, &b, &heaps, why)) return 0;
    size_t dta_at = heap_size_field(&b, heaps, "DynamicTextureAllocatorMem");
    size_t gfx_at = heap_size_field(&b, heaps, "Graphics");
    if (!dta_at || !gfx_at) {
        free(b.p);
        *why = "it has no DynamicTextureAllocatorMem / Graphics sizes";
        return 0;
    }
    int32_t dta, gfx;
    memcpy(&dta, b.p + dta_at, 4);
    memcpy(&gfx, b.p + gfx_at, 4);
    int64_t dta2 = (int64_t)dta + grow_kib, gfx2 = (int64_t)gfx + grow_kib;
    if (dta2 > INT32_MAX || gfx2 > INT32_MAX) {
        free(b.p);
        *why = "the grown sizes do not fit";
        return 0;
    }
    int32_t d2 = (int32_t)dta2, g2 = (int32_t)gfx2;
    memcpy(b.p + dta_at, &d2, 4);
    memcpy(b.p + gfx_at, &g2, 4);
    size_t zn = 0;
    uint8_t *z = restbl_zstd_raw(b.p, b.n, &zn);
    free(b.p);
    if (!z) {
        *why = "out of memory";
        return 0;
    }
    *out = z;
    *out_n = zn;
    *dta_kib = dta;
    *gfx_kib = gfx;
    return 1;
}
