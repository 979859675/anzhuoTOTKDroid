// Cheats of the mods' Atmosphere cheat files (cheats.h). Each mod that is on may hold <build id>.txt in its cheats
// folder (mods.c mods_cheats_dir), the build id the first 8 bytes of main's NSO build id, as Atmosphere and the
// emulators name it; the file name's case does not matter. A cheat's switch is in the settings (cheats_on: the keys of
// the cheats that are on, FNV-1a 32 of "<mod folder name>/<cheat name>", as the PC port keys them), so two mods' cheats
// of one name keep their own switches.
//
// The game runs its own ARM64 code here (runtime/native.c), in this process at its own addresses, so a cheat's
// memory is ordinary memory: the VM (cheat_vm.c) reads and writes it through guest_ok, which asks the kernel's memory
// regions (kernel_region_of) for the permissions. Writes go through plat_write_prepare, which keeps the GPU copies of
// the page up to date (the write tracking).
// A code cheat (CHEAT_CODE) writes the game's instructions: the VM runs it with a memory whose writes into main's
// code go to the instruction words, once the pages they touch are made writable (cheats_native_ready, in
// native_prepare, before any game thread runs). Each word's value before the first such write is kept, so a cheat
// switched off, or one whose button is released, puts it back (code_apply: the kept words first, then the cheats that
// are on). The instruction cache is flushed after each write. A cheat that writes an instruction the port changes
// itself (native_site_reserved), or one that only puts the code back, is not run.
//
// The mods' ExeFS patch files (IPS, .pchtxt) for this build are main's code writes too: read at boot, checked, and written
// into the game's code before the cheats (the section below the cheats' code writes; exefs_patch.h).
//
// The VM runs in the present path (nvn/objects.c nvnQueuePresentTexture -> cheats_frame), every presented frame while
// the cheat is on, after the game's first 60 frames (as the PC port). The list is read at boot and, while the game is
// not running, again for the Mods page; while it runs, a cheat's switch changes at once but the mods do not (they apply
// at the next start, as the Mods page says).
#include "cheats.h"

#ifdef __ANDROID__
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>

#include "hle.h"
#include "kernel.h"
#include "exefs_patch.h"
#include "mods.h"
#include "platform.h"
#include "rt.h"
#include "settings.h"

// the Switch's buttons held now (hle/input.c; 0 while the menu is open)
uint64_t input_buttons_now(void);

typedef struct {
    CheatInfo info;
    char id[9];          // its settings key: 8 hex digits
    uint32_t *words;     // the opcodes of a data, master or code cheat (the others keep none)
    int n;
    int code;            // writes main's code (CHEAT_CODE): run with the code's writes (code_mem_write)
} Cheat;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;   // g_list, g_count, g_vm, the code state: the present thread runs the VM
static Cheat *g_list;
static int g_count;
static volatile int g_running;        // the game runs (cheats_boot .. the in-place reboot)
static volatile int g_vm;             // a data, master or code cheat is on
static uint64_t g_frames;             // presented frames since the boot (the VM waits for the game to start)
static uint64_t g_statics[256];       // C3's static registers, shared by the cheats (dmnt keeps them too)
static char g_exefs[1024];            // the exefs folder the game booted from
static uint64_t g_code_limit;         // main's code: the offsets below it (its text segment, page-aligned)
static int g_code_ok;                 // the code cheats may write the game's code (cheats_native_ready), g_lock

// main's pages the code cheats write (a bit per 4 KB page of main, up to 64 MB): made writable at cheats_native_ready
enum { CODE_PAGES = 0x4000000 >> 12 };
static uint8_t g_code_pages[CODE_PAGES / 8];

// The code words written, each with its value before the first write there (a place is kept once, until the next
// code_apply). code_apply puts them back, last first (a store of 8 bytes over two stores of 4 is undone in order).
typedef struct {
    uint64_t a;
    int width;
    uint64_t orig;
} Undo;
enum { UNDO_MAX = 8192 };
static Undo g_undo[UNDO_MAX];
static int g_undo_n;

// ---- the settings' list of switched cheats (cheats_on: keys separated by '|')

static int list_has(const char *list, const char *key) {
    size_t n = strlen(key);
    for (const char *s = list; *s;) {
        const char *e = strchr(s, '|');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == n && !strncmp(s, key, n)) return 1;
        if (!e) break;
        s = e + 1;
    }
    return 0;
}

// key on or off in the list (the others as they were)
static void list_set(char *list, size_t cap, const char *key, int on) {
    char out[1024] = "";
    size_t k = 0;
    for (const char *s = list; *s;) {
        const char *e = strchr(s, '|');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l && !(l == strlen(key) && !strncmp(s, key, l)) && k + l + 2 < sizeof out) {
            k += (size_t)snprintf(out + k, sizeof out - k, "%s%.*s", k ? "|" : "", (int)l, s);
        }
        if (!e) break;
        s = e + 1;
    }
    if (on && k + strlen(key) + 2 < sizeof out) snprintf(out + k, sizeof out - k, "%s%s", k ? "|" : "", key);
    snprintf(list, cap, "%s", out);
}

// ---- the files

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// main's NSO header: the build id (bytes 0x40-0x5F) and the text segment's end (its memory offset and size)
static int read_main_header(const char *exefs, uint8_t head[0x60]) {
    char path[1200];
    snprintf(path, sizeof path, "%s/main", exefs);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(head, 1, 0x60, f);
    fclose(f);
    return n == 0x60 && !memcmp(head, "NSO0", 4);
}

// the file named want in dir, its name in any case, into out; 0 when there is none
static int find_file(const char *dir, const char *want, char *out, size_t cap) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    for (struct dirent *e; !found && (e = readdir(d));)
        if (e->d_name[0] != '.' && !strcasecmp(e->d_name, want)) found = snprintf(out, cap, "%s/%s", dir, e->d_name) < (int)cap;
    closedir(d);
    return found;
}

// the whole file as text (malloc'd, NUL-terminated; a UTF-8 BOM dropped); NULL when it can't be read
static char *read_text(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *s = (char *)malloc(cap);
    while (s && (n += fread(s + n, 1, cap - n - 1, f)) == cap - 1) {
        cap *= 2;
        char *g = (char *)realloc(s, cap);
        if (!g) { free(s); s = NULL; break; }
        s = g;
    }
    fclose(f);
    if (!s) return NULL;
    s[n] = 0;
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) memmove(s, s + 3, n - 2);
    return s;
}

// The menu's font has no numero sign (U+2116), which cheat names often start with: they show "No" instead.
static void plain_name(char *s) {
    for (char *p; (p = strstr(s, "\xE2\x84\x96")) != NULL;) {
        p[0] = 'N', p[1] = 'o';
        memmove(p + 2, p + 3, strlen(p + 3) + 1);
    }
}

// a cheat that runs in the frames (data and master cheats through the VM; code cheats with the code's writes)
static int runs(const Cheat *c) { return c->info.on && (c->info.kind == CHEAT_DATA || c->info.kind == CHEAT_MASTER || c->code); }
static int vm_wanted(void) {   // g_lock held
    for (int k = 0; k < g_count; k++)
        if (runs(&g_list[k])) return 1;
    return 0;
}

// Reads the enabled mods' cheats for this build into a new list, then replaces the running one.
static void scan(const char *exefs) {
    uint8_t head[0x60];
    Cheat *list = NULL;
    int n = 0, cap = 0;
    uint64_t code_limit = 0;
    char file[24] = "";
    if (!read_main_header(exefs, head)) {
        LOG("[cheats] no main module in %s: no cheats\n", exefs);
    } else {
        char bid[17];
        for (int i = 0; i < 8; i++) snprintf(bid + 2 * i, 3, "%02X", head[0x40 + i]);
        snprintf(file, sizeof file, "%s.txt", bid);
        code_limit = ((uint64_t)le32(head + 0x14) + le32(head + 0x18) + 0xFFF) & ~0xFFFull;
        ModInfo mods[MODS_MAX];
        int nm = mods_list(mods, MODS_MAX), files = 0;
        for (int k = 0; k < nm; k++) {
            if (!mods[k].on) continue;
            char dir[1200], path[1400];
            if (!mods_cheats_dir(mods[k].name, dir, sizeof dir) || !find_file(dir, file, path, sizeof path)) continue;
            char *text = read_text(path);
            if (!text) {
                LOG("[cheats] %s: cannot read %s\n", mods[k].name, path);
                continue;
            }
            CheatRec *recs = NULL;
            int nr = cheat_parse(text, &recs);
            free(text);
            files++;
            for (int j = 0; j < nr; j++) {
                CheatRec *r = &recs[j];
                if (n == cap) {
                    int ncap = cap ? cap * 2 : 64;
                    Cheat *grown = (Cheat *)realloc(list, sizeof *list * (size_t)ncap);
                    if (!grown) break;
                    list = grown, cap = ncap;
                }
                Cheat *c = &list[n];
                memset(c, 0, sizeof *c);
                snprintf(c->info.mod, sizeof c->info.mod, "%s", mods[k].name);
                char named[300];
                if (r->dup > 1) snprintf(named, sizeof named, "%s/%s#%d", mods[k].name, r->name, r->dup);
                else snprintf(named, sizeof named, "%s/%s", mods[k].name, r->name);
                snprintf(c->id, sizeof c->id, "%08X", cheat_fnv(named, strlen(named)));
                snprintf(c->info.name, sizeof c->info.name, "%s", r->name);
                plain_name(c->info.name);
                CheatKind kind = cheat_classify(r->words, r->n, code_limit, c->info.note, sizeof c->info.note);
                if (r->master && kind == CHEAT_DATA) kind = CHEAT_MASTER;
                if (kind == CHEAT_CODE && !native_wanted()) {
                    kind = CHEAT_UNSUPPORTED;
                    snprintf(c->info.note, sizeof c->info.note, "%s",
                             "the game's code runs recompiled here (LARECOMP_NATIVE=0): code cheats need the native code");
                }
                c->info.kind = kind;
                c->code = kind == CHEAT_CODE;
                c->info.always = kind == CHEAT_MASTER || (c->code && r->master);
                c->info.on = c->info.always || ((kind == CHEAT_DATA || c->code) && list_has(g_settings.cheats_on, c->id));
                if (kind == CHEAT_DATA || kind == CHEAT_MASTER || c->code) {
                    c->words = r->words;   // (moved: cheat_parse_free leaves them out)
                    c->n = r->n;
                    r->words = NULL;
                }
                n++;
            }
            cheat_parse_free(recs, nr);
        }
        LOG("[cheats] %s in %d mods (%d cheats)\n", file, files, n);
    }
    pthread_mutex_lock(&g_lock);
    Cheat *old = g_list;
    int old_n = g_count;
    g_list = list;
    g_count = n;
    g_code_limit = code_limit;
    g_vm = vm_wanted();
    if (code_limit) {
        int code = 0, data = 0, master = 0, unsupported = 0, on = 0;
        for (int i = 0; i < n; i++) {
            const CheatInfo *c = &list[i].info;
            code += c->kind == CHEAT_CODE;
            data += c->kind == CHEAT_DATA;
            master += c->kind == CHEAT_MASTER;
            unsupported += c->kind == CHEAT_UNSUPPORTED;
            on += c->on;
        }
        LOG("[cheats] main's code ends at %llx: %d code, %d data, %d master, %d not run, %d on\n",
            (unsigned long long)code_limit, code, data, master, unsupported, on);
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < old_n; i++) free(old[i].words);
    free(old);
}

// ---- guest memory: main's image, and the guest's regions the kernel knows

static uint64_t main_base(void) { return g_nmodules > 0 ? g_modules[0].base : 0; }

static int in_main(uint64_t a, uint64_t n) {
    uint64_t b = main_base();
    return b && a >= b && a + n <= b + g_modules[0].size;
}

// n bytes at a touch main's code (its text segment with the padding up to the data)?
static int in_code(uint64_t a, uint64_t n) {
    uint64_t b = main_base();
    return b && a < b + g_code_limit && a + n > b;
}

// need: 1 read, 2 write. Main's image is read and written as the game's own memory (the loader maps it so).
static int guest_ok(uint64_t a, uint64_t n, uint32_t need) {
    if (in_main(a, n)) return 1;
    uint64_t base, size;
    uint32_t perm;
    if (!kernel_region_of(a, &base, &size, &perm)) return 0;
    return (perm & need) == need && a + n <= base + size;
}

static uint64_t mem_region(void *ctx, int m) {
    (void)ctx;
    switch (m) {
    case 0: return main_base();
    case 1: return HEAP_BASE;
    case 2: return ALIAS_BASE;
    default: return 0;   // (no ASLR region in this runtime)
    }
}

static int mem_read(void *ctx, uint64_t a, int width, uint64_t *v) {
    (void)ctx;
    if (!a || !guest_ok(a, (uint64_t)width, 1)) return 0;
    uint64_t x = 0;
    memcpy(&x, (const void *)(uintptr_t)a, (size_t)width);
    *v = x;
    return 1;
}

static void mem_write(void *ctx, uint64_t a, int width, uint64_t v) {
    (void)ctx;
    if (in_code(a, (uint64_t)width)) {   // not run: a data cheat has no code writes (cheat_classify: CHEAT_CODE)
        static int warned;
        if (!warned++) LOG("[cheats] a data cheat writes the game's code at %llx: skipped\n", (unsigned long long)a);
        return;
    }
    if (!guest_ok(a, (uint64_t)width, 2)) return;
    plat_write_prepare(a, (uint64_t)width);
    memcpy((void *)(uintptr_t)a, &v, (size_t)width);
}

static const CheatMem g_mem = {NULL, mem_region, mem_read, mem_write};

// ---- the game's code: the instruction words the code cheats write (g_lock held)

static uint64_t main_size(void) { return g_nmodules > 0 ? g_modules[0].size : 0; }

// Whether a write of width bytes at a may go to the game's code: the pages it touches are made writable (cheats_native_ready)
static int code_ready(uint64_t a, uint64_t width) {
    uint64_t b = main_base();
    if (!g_code_ok || !b || a < b || a + width > b + main_size()) return 0;
    for (uint64_t p = (a - b) >> 12; p <= (a + width - 1 - b) >> 12; p++)
        if (p >= (uint64_t)CODE_PAGES || !(g_code_pages[p >> 3] & (1u << (p & 7)))) return 0;
    return 1;
}

// The bytes of v at a, then the instruction cache flushed over them: the game runs these words natively.
static void put_bytes(uint64_t a, int width, uint64_t v) {
    memcpy((void *)(uintptr_t)a, &v, (size_t)width);
    __builtin___clear_cache((char *)(uintptr_t)a, (char *)(uintptr_t)(a + (uint64_t)width));
}

// Keeps the value before the first write at (a, width). 0 when the table is full.
static int undo_remember(uint64_t a, int width, uint64_t orig) {
    for (int i = 0; i < g_undo_n; i++)
        if (g_undo[i].a == a && g_undo[i].width == width) return 1;
    if (g_undo_n == UNDO_MAX) return 0;
    g_undo[g_undo_n].a = a;
    g_undo[g_undo_n].width = width;
    g_undo[g_undo_n].orig = orig;
    g_undo_n++;
    return 1;
}

// Puts back every code word written since the last call, last first.
static void undo_all(void) {
    for (int i = g_undo_n - 1; i >= 0; i--) put_bytes(g_undo[i].a, g_undo[i].width, g_undo[i].orig);
    g_undo_n = 0;
}

static void code_write(uint64_t a, int width, uint64_t v) {
    if (!code_ready(a, (uint64_t)width)) return;
    uint64_t now = 0;
    memcpy(&now, (const void *)(uintptr_t)a, (size_t)width);
    if (!memcmp(&now, &v, (size_t)width)) return;
    if (!undo_remember(a, width, now)) {
        static int warned;
        if (!warned++) LOG("[cheats] more than %d code words written: the rest are skipped\n", UNDO_MAX);
        return;
    }
    static int logged;   // (the first writes, to see what a code cheat changes: its address in main, the words)
    if (logged++ < 200)
        LOG("[cheats] code write main+%llx: %llx -> %llx (%d bytes)\n", (unsigned long long)(a - main_base()),
            (unsigned long long)now, (unsigned long long)v, width);
    put_bytes(a, width, v);
}

// The code cheats' memory: writes into main's code are instruction words (code_write), others as a data cheat's.
static void code_mem_write(void *ctx, uint64_t a, int width, uint64_t v) {
    if (in_code(a, (uint64_t)width)) code_write(a, width, v);
    else mem_write(ctx, a, width, v);
}

static const CheatMem g_code_mem = {NULL, mem_region, mem_read, code_mem_write};

// The code cheats that are on, applied: the words written before are put back first (a cheat switched off goes, the
// others take their places again). g_lock held; the game's code is writable (g_code_ok).
static void code_apply(void) {
    uint64_t keys = input_buttons_now();
    undo_all();
    for (int i = 0; i < g_count; i++)
        if (g_list[i].code && g_list[i].info.on) cheat_vm_run(g_list[i].words, g_list[i].n, &g_code_mem, keys, g_statics);
}

// A branch word (B, BL, B.cond, CBZ / CBNZ, TBZ / TBNZ) written at main's offset off whose target is a zero word of main:
// a code cave (PC's cheats are compiled with the cave's body; here there is none, and a zero word traps).
static int64_t sext(uint32_t v, int bits) { return ((int64_t)v ^ ((int64_t)1 << (bits - 1))) - ((int64_t)1 << (bits - 1)); }
// (the cave's body is the cheat's own writes: a target one of them writes is no cave; the note says the offset)
static int written_by(const CheatStore *st, int k, uint64_t t) {
    for (int j = 0; j < k; j++)
        if (t >= st[j].off && t < st[j].off + (uint64_t)st[j].width) return 1;
    return 0;
}
static int branch_into_cave(uint64_t b, uint64_t off, uint32_t w, const CheatStore *st, int k, char *note, size_t cap) {
    int64_t imm;
    if ((w & 0xFC000000u) == 0x14000000u || (w & 0xFC000000u) == 0x94000000u) imm = sext(w & 0x3FFFFFFu, 26);
    else if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u) imm = sext((w >> 5) & 0x7FFFFu, 19);
    else if ((w & 0x7E000000u) == 0x36000000u) imm = sext((w >> 5) & 0x3FFFu, 14);
    else return 0;
    int64_t t = (int64_t)off + imm * 4;
    if (t < 0 || (uint64_t)t + 4 > main_size()) return 0;
    if (written_by(st, k, (uint64_t)t)) return 0;
    if (*(const uint32_t *)(uintptr_t)(b + (uint64_t)t) != 0) return 0;
    snprintf(note, cap, "a branch into a zero word of the game's code at main+%llx (no cave of the cheat)",
             (unsigned long long)t);
    return 1;
}

// At boot, before native_prepare rewrites the game's code: a code cheat that writes an instruction the port changes
// itself, or only puts the game's code back as it is, or a branch into a code cave, is not run. g_lock held.
static void check_code_sites(void) {
    uint64_t b = main_base();
    for (int i = 0; i < g_count; i++) {
        Cheat *c = &g_list[i];
        if (!c->code) continue;
        enum { MAX_STORES = 256 };
        CheatStore st[MAX_STORES];
        int k = cheat_code_stores(c->words, c->n, g_code_limit, st, MAX_STORES);
        const char *why = NULL;
        char note[200];
        if (k > MAX_STORES || !b) why = "too many writes into the game's code";
        for (int j = 0; j < k && !why; j++) {
            if (st[j].off + (uint64_t)st[j].width > main_size()) {
                why = "a write outside the game's code";
                break;
            }
            for (int q = 0; q < st[j].width / 4 && !why; q++) {
                uint64_t a = b + st[j].off + 4 * (uint64_t)q;
                uint32_t cur = *(const uint32_t *)(uintptr_t)a;
                uint32_t want = (uint32_t)(st[j].value >> (32 * q));
                if (native_site_reserved(a, cur) || native_site_reserved(a, want)) why = "the port changes this instruction itself";
                else if (branch_into_cave(b, st[j].off + 4 * (uint64_t)q, want, st, k, note, sizeof note)) why = note;
            }
        }
        if (!why) continue;   // (a cheat that writes the words as they are, a restore one, stays: switching it on is harmless)
        LOG("[cheats] %s/%s is not run: %s\n", c->info.mod, c->info.name, why);
        c->info.kind = CHEAT_UNSUPPORTED;
        snprintf(c->info.note, sizeof c->info.note, "%s", why);
        c->info.on = 0;
        c->info.always = 0;
        c->code = 0;
    }
}

// ---- the mods' ExeFS patches (exefs_patch.h): the IPS and .pchtxt files of main's build, in the mods' exefs folders.
// Read at boot (collect_patches), checked against main (check_patches, before native_prepare rewrites the code), and
// written into main's code by cheats_native_ready, before the code cheats. A file applies whole or not at all: its
// writes are whole instructions into main's code, none of them one the port changes itself, and no branch of them goes
// to a zero word of the game's code that the file does not write (a code cave of the file is written by it). Like the
// emulators, the writes are the game's own, for as long as the mod is on (they are not put back as a cheat's are).

typedef struct {
    char mod[96];       // the mod's folder
    char file[200];     // the patch file's name
    ExefsWrites w;      // its writes into main's image
    int ok;             // applies (check_patches; cheats_native_ready writes it)
    char note[200];     // why it does not, when not ok
} Patch;

static Patch *g_patch;
static int g_npatch;
enum { PATCH_MAX = 64, PATCH_FILE_MAX = 64 << 20 };

static void patches_free(void) {
    for (int i = 0; i < g_npatch; i++) exefs_writes_free(&g_patch[i].w);
    free(g_patch);
    g_patch = NULL;
    g_npatch = 0;
}

// a file's bytes (malloc'd; NULL when it can't be read or is too big)
static uint8_t *read_bytes(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *b = NULL;
    long sz = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (sz >= 0 && sz <= PATCH_FILE_MAX && fseek(f, 0, SEEK_SET) == 0) {
        b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
        if (b && fread(b, 1, (size_t)sz, f) != (size_t)sz) {
            free(b);
            b = NULL;
        }
        if (b) *n = (size_t)sz;
    }
    fclose(f);
    return b;
}

// Adds a file's writes (w, moved in) to the list; false when the list is full
static int add_patch(const char *mod, const char *file, ExefsWrites *w, int ok, const char *note) {
    if (g_npatch == PATCH_MAX) return 0;
    Patch *grown = (Patch *)realloc(g_patch, sizeof *g_patch * (size_t)(g_npatch + 1));
    if (!grown) return 0;
    g_patch = grown;
    Patch *p = &g_patch[g_npatch++];
    memset(p, 0, sizeof *p);
    snprintf(p->mod, sizeof p->mod, "%s", mod);
    snprintf(p->file, sizeof p->file, "%s", file);
    p->w = *w;
    p->ok = ok;
    snprintf(p->note, sizeof p->note, "%s", note ? note : "");
    return 1;
}

// The mod's code plugin (exefs/subsdk<N>) in one of its exefs folders: its name into which; 1 when there is one.
// The port runs no mod plugin, so a mod with one has its ExeFS patch files left out: the patches were made for the
// plugin's code too (PC: "Use <mod> without its code"). The mod's other files stay.
static int mod_plugin(char (*dirs)[1200], int nd, char *which, size_t cap) {
    for (int d = 0; d < nd; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        int found = 0;
        for (struct dirent *e; !found && (e = readdir(dir));) {
            if (exefs_is_plugin_name(e->d_name)) {
                snprintf(which, cap, "%s", e->d_name);
                found = 1;
            }
        }
        closedir(dir);
        if (found) return 1;
    }
    return 0;
}

// The patch files of the mods that are on, for main's build (head: main's NSO header). They go to g_patch.
static void collect_patches(const uint8_t head[0x60]) {
    char bid[65];
    for (int i = 0; i < 32; i++) snprintf(bid + 2 * i, 3, "%02X", head[0x40 + i]);
    ModInfo mods[MODS_MAX];
    int nm = mods_list(mods, MODS_MAX);
    for (int k = 0; k < nm; k++) {
        if (!mods[k].on) continue;
        char dirs[8][1200];
        int nd = mods_exefs_dirs(mods[k].name, dirs, 8);
        char plugin[80] = "";
        if (mod_plugin(dirs, nd, plugin, sizeof plugin)) {
            LOG("[exefs] %s: its code plugin %s does not run in the port; its ExeFS patch files are left out (its other files stay)\n",
                mods[k].name, plugin);
            continue;
        }
        for (int d = 0; d < nd; d++) {
            DIR *dir = opendir(dirs[d]);
            if (!dir) continue;
            for (struct dirent *e; (e = readdir(dir));) {
                if (e->d_name[0] == '.') continue;
                const char *dot = strrchr(e->d_name, '.');
                if (!dot) continue;
                int ips = !strcasecmp(dot, ".ips"), pch = !strcasecmp(dot, ".pchtxt");
                if (!ips && !pch) continue;
                char path[1600];
                snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name);
                ExefsWrites w = {0};
                char err[200] = "";
                int r = -1;
                if (ips) {
                    size_t stem = (size_t)(dot - e->d_name);
                    char name[96];
                    if (stem >= sizeof name) continue;
                    memcpy(name, e->d_name, stem);
                    name[stem] = 0;
                    if (!exefs_bid_match(name, bid)) continue;   // another build's file
                    size_t n = 0;
                    uint8_t *raw = read_bytes(path, &n);
                    if (!raw) {
                        snprintf(err, sizeof err, "%s", "cannot read the file");
                    } else {
                        r = exefs_parse_ips(raw, n, &w, err, sizeof err);
                        free(raw);
                    }
                } else {
                    char *text = read_text(path);
                    if (!text) continue;
                    char pbid[80] = "";
                    r = exefs_parse_pchtxt(text, pbid, sizeof pbid, &w, err, sizeof err);
                    free(text);
                    if (!exefs_bid_match(pbid, bid)) {   // another build's file (or none)
                        exefs_writes_free(&w);
                        continue;
                    }
                }
                if (!add_patch(mods[k].name, e->d_name, &w, r == 0, r == 0 ? "" : err)) exefs_writes_free(&w);
            }
            closedir(dir);
        }
    }
    LOG("[exefs] %d patch files of the mods for this build\n", g_npatch);
}

// Each patch file checked against main (g_lock held; main is loaded, the code not rewritten yet).
static void check_patches(void) {
    uint64_t b = main_base(), size = main_size();
    for (int i = 0; i < g_npatch; i++) {
        Patch *p = &g_patch[i];
        if (!p->ok) {
            LOG("[exefs] %s/%s is not applied: %s\n", p->mod, p->file, p->note);
            continue;
        }
        char note[200] = "";
        const char *why = NULL;
        if (!native_wanted()) {
            why = "the game's code runs recompiled here (LARECOMP_NATIVE=0): patches need the native code";
        } else if (!b || !g_code_limit) {
            why = "main is not loaded";
        } else {
            // the file's runs, all of them first: a branch may go to a cave the file writes later in its order
            CheatStore *st = (CheatStore *)calloc((size_t)p->w.n + 1, sizeof *st);
            if (!st) why = "out of memory";
            for (int r = 0; !why && r < p->w.n; r++) {
                st[r].off = p->w.runs[r].off;
                st[r].width = (int)p->w.runs[r].len;
            }
            for (int r = 0; r < p->w.n && !why; r++) {
                ExefsRun *run = &p->w.runs[r];
                if (run->len == 0) continue;
                if (run->off + run->len > size) {
                    why = "a write outside main's image";
                } else if (run->off + run->len > g_code_limit) {
                    snprintf(note, sizeof note, "a write into main's data at main+%llx (only code patches run here)",
                             (unsigned long long)run->off);
                    why = note;
                } else if (run->off % 4 || run->len % 4) {
                    why = "a write that is not whole instructions";
                } else {
                    for (uint32_t q = 0; q < run->len && !why; q += 4) {
                        uint64_t a = b + run->off + q;
                        uint32_t cur = *(const uint32_t *)(uintptr_t)a, want;
                        memcpy(&want, run->bytes + q, 4);
                        if (native_site_reserved(a, cur) || native_site_reserved(a, want)) why = "the port changes this instruction itself";
                        else if (branch_into_cave(b, run->off + q, want, st, p->w.n, note, sizeof note)) why = note;
                    }
                }
            }
            free(st);
        }
        if (why) {
            p->ok = 0;
            snprintf(p->note, sizeof p->note, "%s", why);
            LOG("[exefs] %s/%s is not applied: %s\n", p->mod, p->file, why);
        } else {
            LOG("[exefs] %s/%s checked: applies at the native start\n", p->mod, p->file);
        }
    }
}

// ---- the interface

// the Mods page's list (the game not running) reads the default folder: the data root's, where the game is set up
static const char *default_exefs(void) { return "extracted/exefs"; }

void cheats_boot(const char *exefs) {
    snprintf(g_exefs, sizeof g_exefs, "%s", exefs);
    memset(g_statics, 0, sizeof g_statics);
    g_frames = 0;
    scan(g_exefs);
    patches_free();
    uint8_t head[0x60];
    if (read_main_header(g_exefs, head)) collect_patches(head);
    pthread_mutex_lock(&g_lock);
    g_code_ok = 0;
    g_undo_n = 0;
    check_code_sites();
    check_patches();
    g_vm = vm_wanted();
    pthread_mutex_unlock(&g_lock);
    g_running = 1;
}

void cheats_native_ready(void) {
    pthread_mutex_lock(&g_lock);
    memset(g_code_pages, 0, sizeof g_code_pages);
    g_undo_n = 0;
    g_code_ok = 0;
    uint64_t b = main_base();
    int any = 0, failed = 0, pages = 0;
    for (int i = 0; i < g_count && b && !failed; i++) {
        Cheat *c = &g_list[i];
        if (!c->code) continue;
        any = 1;
        enum { MAX_STORES = 256 };
        CheatStore st[MAX_STORES];
        int k = cheat_code_stores(c->words, c->n, g_code_limit, st, MAX_STORES);
        if (k > MAX_STORES) failed = 1;
        for (int j = 0; j < k && !failed; j++) {
            uint64_t first = st[j].off >> 12, last = (st[j].off + (uint64_t)st[j].width - 1) >> 12;
            for (uint64_t p = first; p <= last && !failed; p++) {
                if (p >= (uint64_t)CODE_PAGES) {
                    failed = 1;
                    break;
                }
                if (g_code_pages[p >> 3] & (1u << (p & 7))) continue;
                if (mprotect((void *)(uintptr_t)(b + (p << 12)), 4096, PROT_READ | PROT_WRITE | PROT_EXEC)) {
                    LOG("[cheats] the game's code page %llx can't be made writable (errno %d)\n",
                        (unsigned long long)(b + (p << 12)), errno);
                    failed = 1;
                    break;
                }
                g_code_pages[p >> 3] |= (uint8_t)(1u << (p & 7));
                pages++;
            }
        }
    }
    // the ExeFS patches that apply: their pages made writable, their bytes written (never put back), then the cheats
    for (int i = 0; i < g_npatch && b; i++) {
        Patch *p = &g_patch[i];
        if (!p->ok) continue;
        int bad = 0;
        for (int r = 0; r < p->w.n && !bad; r++) {
            ExefsRun *run = &p->w.runs[r];
            if (!run->len) continue;
            uint64_t first = run->off >> 12, last = (run->off + run->len - 1) >> 12;
            for (uint64_t pg = first; pg <= last && !bad; pg++) {
                if (pg >= (uint64_t)CODE_PAGES) {
                    bad = 1;
                    break;
                }
                if (g_code_pages[pg >> 3] & (1u << (pg & 7))) continue;
                if (mprotect((void *)(uintptr_t)(b + (pg << 12)), 4096, PROT_READ | PROT_WRITE | PROT_EXEC)) {
                    LOG("[exefs] the game's code page %llx can't be made writable (errno %d)\n",
                        (unsigned long long)(b + (pg << 12)), errno);
                    bad = 1;
                    break;
                }
                g_code_pages[pg >> 3] |= (uint8_t)(1u << (pg & 7));
                pages++;
            }
        }
        if (bad) {
            p->ok = 0;
            snprintf(p->note, sizeof p->note, "%s", "the game's code can't be written here");
            LOG("[exefs] %s/%s is not applied: %s\n", p->mod, p->file, p->note);
            continue;
        }
        int writes = 0;
        uint64_t total = 0;
        for (int r = 0; r < p->w.n; r++) {
            ExefsRun *run = &p->w.runs[r];
            if (!run->len) continue;
            uint8_t *dst = (uint8_t *)(uintptr_t)(b + run->off);
            {   // (diagnosis: each ExeFS write's first word, before and after, to find what it overwrites)
                uint32_t was = 0, now = 0;
                memcpy(&was, dst, 4);
                memcpy(&now, run->bytes, 4);
                LOG("[exefs] write %s/%s main+%llx (%llu bytes): %08x -> %08x\n", p->mod, p->file,
                    (unsigned long long)run->off, (unsigned long long)run->len, was, now);
            }
            memcpy(dst, run->bytes, run->len);
            __builtin___clear_cache((char *)dst, (char *)dst + run->len);
            writes++;
            total += run->len;
        }
        LOG("[exefs] %s/%s applied: %d writes, %llu bytes of main's code\n", p->mod, p->file, writes,
            (unsigned long long)total);
    }
    if (failed) {
        for (int i = 0; i < g_count; i++) {
            Cheat *c = &g_list[i];
            if (!c->code) continue;
            c->info.kind = CHEAT_UNSUPPORTED;
            snprintf(c->info.note, sizeof c->info.note, "%s", "the game's code can't be written here");
            c->info.on = 0;
            c->info.always = 0;
            c->code = 0;
        }
    } else if (any) {
        g_code_ok = 1;
        code_apply();
        LOG("[cheats] code cheats: %d pages of the game's code made writable\n", pages);
    }
    g_vm = vm_wanted();
    pthread_mutex_unlock(&g_lock);
}

void cheats_refresh(void) {
    if (g_running) return;
    scan(g_exefs[0] ? g_exefs : default_exefs());
}

int cheats_count(void) {
    pthread_mutex_lock(&g_lock);
    int n = g_count;
    pthread_mutex_unlock(&g_lock);
    return n;
}

int cheats_get(int i, CheatInfo *out) {
    pthread_mutex_lock(&g_lock);
    int ok = i >= 0 && i < g_count;
    if (ok) *out = g_list[i].info;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int cheats_set(int i, int on) {
    pthread_mutex_lock(&g_lock);
    int ok = i >= 0 && i < g_count && (g_list[i].info.kind == CHEAT_DATA || (g_list[i].code && !g_list[i].info.always));
    if (ok) {
        Cheat *c = &g_list[i];
        c->info.on = on != 0;
        list_set(g_settings.cheats_on, sizeof g_settings.cheats_on, c->id, on != 0);
        if (c->code && g_code_ok) code_apply();   // its words at once; a switched off cheat's put back
        g_vm = vm_wanted();
        LOG("[cheats] %s/%s %s\n", c->info.mod, c->info.name, on ? "on" : "off");
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void cheats_frame(void) {
    if (!g_running || !g_vm) return;
    if (++g_frames < 60) return;   // the game polls its input and starts before this (as the PC port)
    uint64_t keys = input_buttons_now();
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_count; i++) {
        Cheat *c = &g_list[i];
        if (!c->info.on) continue;
        if (c->code) {
            if (g_code_ok) cheat_vm_run(c->words, c->n, &g_code_mem, keys, g_statics);
        } else if (c->info.kind == CHEAT_DATA || c->info.kind == CHEAT_MASTER) {
            cheat_vm_run(c->words, c->n, &g_mem, keys, g_statics);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

// the in-place reboot (main.c): the game's memory goes; its cheats stop with it, and the next boot reads them again
RT_ON_RESET(cheats_reset) {
    pthread_mutex_lock(&g_lock);
    g_running = 0;
    g_vm = 0;
    g_code_ok = 0;
    g_undo_n = 0;
    pthread_mutex_unlock(&g_lock);
}

#else   // (the runtime is Android's; elsewhere there are no cheats)
void cheats_boot(const char *exefs) { (void)exefs; }
void cheats_refresh(void) {}
int cheats_count(void) { return 0; }
int cheats_get(int i, CheatInfo *out) { (void)i, (void)out; return 0; }
int cheats_set(int i, int on) { (void)i, (void)on; return 0; }
void cheats_frame(void) {}
void cheats_native_ready(void) {}
#endif
