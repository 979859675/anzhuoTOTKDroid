// Host tests of runtime/services/heapdef.c (the game's HeapDef, grown): a small BYML table in the game's layout is
// built, grown, and read back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "heapdef.h"
#include "restbl.h"
#include "zstd.h"

static int checks, failures;
#define CHECK(cond, ...)                                       \
    do {                                                       \
        checks++;                                              \
        if (!(cond)) {                                         \
            failures++;                                        \
            fprintf(stderr, "FAIL line %d: ", __LINE__);       \
            fprintf(stderr, __VA_ARGS__);                      \
            fprintf(stderr, "\n");                             \
        }                                                      \
    } while (0)

// The keys of the test table, in the key table's order.
static const char *keys[] = {"Heaps", "DynamicTextureAllocatorMem", "Graphics", "Size"};
#define NKEYS 4

static void put32(uint8_t *b, size_t at, uint32_t v) { memcpy(b + at, &v, 4); }

// A decompressed BYML v2 table: root {Heaps: {DynamicTextureAllocatorMem: {Size: dta}, Graphics: {Size: gfx}}}.
// The sizes' value offsets are returned in *dta_at and *gfx_at.
static uint8_t *make_table(int32_t dta, int32_t gfx, size_t *n, size_t *dta_at, size_t *gfx_at) {
    uint8_t *b = calloc(1, 512);
    memcpy(b, "YB", 2);
    b[2] = 2;   // version 2
    // key table at 16: head 0xC2 | count, offsets (relative to 16), then the strings
    size_t kt = 16;
    put32(b, 4, (uint32_t)kt);
    put32(b, 8, 0);
    uint32_t head = 0xC2u | (NKEYS << 8);
    put32(b, kt, head);
    size_t s = kt + 4 + 4 * NKEYS;
    for (int i = 0; i < NKEYS; i++) {
        put32(b, kt + 4 + 4 * i, (uint32_t)(s - kt));
        strcpy((char *)b + s, keys[i]);
        s += strlen(keys[i]) + 1;
    }
    // nodes, 8-byte entries {u32 type<<24 | key, u32 value}
    size_t root = (s + 3) & ~3u, heaps = root + 4 + 8, dtan = heaps + 4 + 16, gfxn = dtan + 4 + 8 + 4;
    gfxn = (gfxn + 3) & ~3u;
    size_t dtasz = dtan + 4 + 8, gfxsz = gfxn + 4 + 8;
    // root (1 entry: Heaps, hash node at heaps)
    put32(b, 12, (uint32_t)root);
    put32(b, root, 0xC1u | (1u << 8));
    put32(b, root + 4, (0xC1u << 24) | 0);   // key 0 "Heaps"
    put32(b, root + 8, (uint32_t)heaps);
    // heaps (2 entries)
    put32(b, heaps, 0xC1u | (2u << 8));
    put32(b, heaps + 4, (0xC1u << 24) | 1); // "DynamicTextureAllocatorMem"
    put32(b, heaps + 8, (uint32_t)dtan);
    put32(b, heaps + 12, (0xC1u << 24) | 2); // "Graphics"
    put32(b, heaps + 16, (uint32_t)gfxn);
    // DynamicTextureAllocatorMem node (1 entry: Size, int)
    put32(b, dtan, 0xC1u | (1u << 8));
    put32(b, dtan + 4, (0xD1u << 24) | 3);
    put32(b, dtan + 8, (uint32_t)dta);
    // Graphics node
    put32(b, gfxn, 0xC1u | (1u << 8));
    put32(b, gfxn + 4, (0xD1u << 24) | 3);
    put32(b, gfxn + 8, (uint32_t)gfx);
    (void)dtasz;
    (void)gfxsz;
    *dta_at = dtan + 8;
    *gfx_at = gfxn + 8;
    *n = gfxn + 12;
    return b;
}

static int32_t read_at(const uint8_t *b, size_t at) {
    int32_t v;
    memcpy(&v, b + at, 4);
    return v;
}

int main(void) {
    size_t n = 0, dta_at = 0, gfx_at = 0;
    uint8_t *raw = make_table(113664, 201728, &n, &dta_at, &gfx_at);
    size_t zn = 0;
    uint8_t *z = restbl_zstd_raw(raw, n, &zn);
    CHECK(z != NULL, "a frame of the table");

    uint8_t *out = NULL;
    size_t out_n = 0;
    int32_t dta = 0, gfx = 0;
    const char *why = NULL;
    int ok = heapdef_grow(z, zn, 126976u, &out, &out_n, &dta, &gfx, &why);
    CHECK(ok == 1, "the table grows (%s)", why ? why : "no reason");
    CHECK(dta == 113664 && gfx == 201728, "the shipped sizes read back (%d, %d)", dta, gfx);

    // the grown table decodes, with both sizes raised by the same amount
    unsigned long long got_n = out ? ZSTD_getFrameContentSize(out, out_n) : 0;
    CHECK(got_n == n, "the grown table's size (%llu, %zu)", got_n, n);
    uint8_t *g = malloc(n);
    size_t dec = g ? ZSTD_decompress(g, n, out, out_n) : 0;
    CHECK(!ZSTD_isError(dec) && dec == n, "the grown table decompresses");
    if (!ZSTD_isError(dec) && dec == n) {
        CHECK(read_at(g, dta_at) == 113664 + 126976, "DynamicTextureAllocatorMem grown (%d)", read_at(g, dta_at));
        CHECK(read_at(g, gfx_at) == 201728 + 126976, "Graphics grown (%d)", read_at(g, gfx_at));
        // nothing else changed
        size_t outside = 0, diff = 0;
        for (size_t i = 0; i < n; i++) {
            if (g[i] == raw[i]) continue;
            diff++;
            int in_dta = i >= dta_at && i < dta_at + 4, in_gfx = i >= gfx_at && i < gfx_at + 4;
            if (!in_dta && !in_gfx) outside++;
        }
        CHECK(diff > 0 && outside == 0, "only the two sizes changed (%zu bytes differ, %zu outside them)", diff, outside);
    }
    free(g);
    free(out);

    // a zero growth keeps the sizes
    out = NULL;
    ok = heapdef_grow(z, zn, 0, &out, &out_n, &dta, &gfx, &why);
    CHECK(ok == 1, "a zero growth still reads");
    free(out);

    // a table that is not a HeapDef is refused, with a reason
    uint8_t junk[64];
    memset(junk, 7, sizeof junk);
    size_t jzn = 0;
    uint8_t *jz = restbl_zstd_raw(junk, sizeof junk, &jzn);
    out = NULL;
    ok = heapdef_grow(jz, jzn, 1024, &out, &out_n, &dta, &gfx, &why);
    CHECK(ok == 0 && why != NULL, "a non-table is refused");
    free(jz);
    free(z);
    free(raw);

    printf("heapdef: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
