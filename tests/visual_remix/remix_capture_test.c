/*
 * What the Visual Remix adapter (runner/cyc/cyc_remix.c) hands a core, checked
 * with a recording core defined in this file and the real machine:
 *   - nothing is created, submitted or logged with no package active;
 *   - the sprite list follows the PPU's own rules: every listed sprite, drawn
 *     over the same frame without sprites, gives the real picture;
 *   - a sprite the picture does not show as decoded is left out;
 *   - a picture that is not the machine's native 256x240 one carries no list;
 *   - no layer plane is ever submitted, no HUD is ever guessed;
 *   - the caller's picture is never modified;
 *   - nothing is installed in the machine (compositor, background capture);
 *   - GPU device loss logs one line, ends the remix and leaves play running.
 */
#include "cyc_remix.h"

#include "cyc_core.h"
#include "cyc_render.h"
#include "hw.h"
#include "hw_internal.h"
#include "recomp_remix_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- recording core ---- */
typedef struct {
    RrmxSprite2D meta;
    uint32_t pixels[8 * 16];
} SpySprite;
static struct {
    int created, destroyed, frames, sprite_calls, layer_calls, layers_given;
    bool device_lost, frame_fails, sprites_null, order_ok;
    int sprites_since_frame;
    size_t count;
    SpySprite sprites[RECOMP_REMIX_MAX_SPRITES];
    RrmxCreateDesc desc;
    char engine[32], platform[32], game_id[64], root[256], entry[64];
} g_spy;

struct RrmxContext { int unused; };
static struct RrmxContext g_context;

uint32_t rrmx_api_version(void) { return RECOMP_REMIX_API_VERSION; }
void rrmx_api_get_build_info(RrmxBuildInfo *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->api_version = RECOMP_REMIX_API_VERSION;
    out->core_present = true;
    out->platform_supported = true;
    out->core_version = "spy";
    out->version_tag = "remix-spy-1";
    out->default_backend = "spy";
}
bool rrmx_api_core_present(void) { return true; }
bool rrmx_api_platform_supported(char *notice, size_t cap) { (void)notice; (void)cap; return true; }
RrmxStatus rrmx_api_create(const RrmxCreateDesc *desc, RrmxContext **out_ctx, char *err, size_t cap)
{
    (void)err; (void)cap;
    ++g_spy.created;
    g_spy.desc = *desc;
    snprintf(g_spy.engine, sizeof g_spy.engine, "%s", desc->engine ? desc->engine : "");
    snprintf(g_spy.platform, sizeof g_spy.platform, "%s", desc->platform ? desc->platform : "");
    snprintf(g_spy.game_id, sizeof g_spy.game_id, "%s", desc->game_id ? desc->game_id : "");
    snprintf(g_spy.root, sizeof g_spy.root, "%s", desc->package_root ? desc->package_root : "");
    snprintf(g_spy.entry, sizeof g_spy.entry, "%s", desc->entry_file ? desc->entry_file : "");
    *out_ctx = &g_context;
    return RRMX_STATUS_OK;
}
/* The frame a core was last given is the host's buffer, and a core may still
 * use it while it shuts down: it must be alive here (a sanitizer build of this
 * test fails if the adapter frees it first). */
static uint32_t *g_borrowed_frame;
void rrmx_api_destroy(RrmxContext *ctx)
{
    (void)ctx;
    ++g_spy.destroyed;
    if (g_borrowed_frame) {
        volatile uint32_t touched = g_borrowed_frame[0];
        g_borrowed_frame[0] = touched;
    }
    g_borrowed_frame = NULL;
}
void rrmx_api_submit_layers_2d(RrmxContext *ctx, const RrmxLayer2D *layers, size_t count)
{
    (void)ctx;
    ++g_spy.layer_calls;
    if (layers || count) ++g_spy.layers_given;
}
void rrmx_api_submit_sprites_2d(RrmxContext *ctx, const RrmxSprite2D *sprites, size_t count)
{
    (void)ctx;
    ++g_spy.sprite_calls;
    ++g_spy.sprites_since_frame;
    g_spy.sprites_null = sprites == NULL;
    g_spy.count = 0;
    for (size_t i = 0; sprites && i < count && i < RECOMP_REMIX_MAX_SPRITES; ++i) {
        SpySprite *s = &g_spy.sprites[g_spy.count++];
        s->meta = sprites[i];
        memcpy(s->pixels, sprites[i].pixels_argb, sizeof(uint32_t) * sprites[i].w * sprites[i].h);
    }
}
void rrmx_api_submit_frame_3d(RrmxContext *ctx, const RrmxFrame3D *frame) { (void)ctx; (void)frame; }
bool rrmx_api_on_frame_argb(RrmxContext *ctx, uint32_t *pixels, size_t stride, int width, int height)
{
    (void)ctx; (void)stride; (void)width; (void)height;
    ++g_spy.frames;
    g_borrowed_frame = pixels;
    /* The scene is described once, before the frame it belongs to. */
    g_spy.order_ok = g_spy.sprites_since_frame == 1;
    g_spy.sprites_since_frame = 0;
    if (g_spy.device_lost || g_spy.frame_fails) return false;
    pixels[0] ^= 0x00010000u;                 /* visible proof the core's frame is presented */
    return true;
}
bool rrmx_api_get_output_frame_argb(const RrmxContext *ctx, const uint32_t **out_pixels, int *w, int *h, int *scale)
{
    (void)ctx; (void)out_pixels; (void)w; (void)h; (void)scale;
    return false;                             /* an in-place core */
}
bool rrmx_api_has_active_overrides(const RrmxContext *ctx) { (void)ctx; return true; }
const char *rrmx_api_active_backend_name(const RrmxContext *ctx)
{
    (void)ctx;
    return g_spy.device_lost ? "none" : "spy";
}
const char *rrmx_api_status_message(RrmxStatus status) { (void)status; return "spy"; }

/* ---- test support ---- */
static int g_failures;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; printf("FAIL %d: %s\n", __LINE__, #cond); } } while (0)

static const char *kStderrFile = "visual_remix_capture_stderr.txt";
static char g_log[8192];
static const char *stderr_text(void)
{
    fflush(stderr);
    FILE *f = fopen(kStderrFile, "rb");
    size_t n = f ? fread(g_log, 1, sizeof g_log - 1, f) : 0;
    if (f) fclose(f);
    g_log[n] = 0;
    return g_log;
}
static int count_of(const char *text, const char *what)
{
    int n = 0;
    for (const char *at = strstr(text, what); at; at = strstr(at + 1, what)) ++n;
    return n;
}

/* ---- the machine: a synthetic NROM cartridge, no program ---- */
enum { W = 256, H = 240 };
static uint8_t g_rom[16 + 32768 + 8192];

/* Color 0-3 of pixel (x, y) of a tile, as this file defines the art. */
static uint8_t g_art[2][256][8][8];
static void put(unsigned table, unsigned tile, unsigned x, unsigned y, unsigned color)
{
    uint8_t *chr = g_rom + 16 + 32768 + table * 4096 + tile * 16;
    g_art[table][tile][y][x] = (uint8_t)color;
    chr[y] = (uint8_t)((chr[y] & ~(0x80u >> x)) | ((color & 1) ? 0x80u >> x : 0));
    chr[y + 8] = (uint8_t)((chr[y + 8] & ~(0x80u >> x)) | ((color & 2) ? 0x80u >> x : 0));
}
static void make_cartridge(void)
{
    memset(g_rom, 0, sizeof g_rom);
    memset(g_art, 0, sizeof g_art);
    memcpy(g_rom, "NES\032", 4);
    g_rom[4] = 2;
    g_rom[5] = 1;
    /* tile 1: an asymmetric mark, so flips show */
    put(0, 1, 0, 0, 1); put(0, 1, 1, 0, 2); put(0, 1, 0, 1, 3); put(0, 1, 7, 7, 1); put(0, 1, 3, 5, 2);
    /* tile 2: solid color 1 (the background's opaque tile); tile 3: solid color 2 */
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) { put(0, 2, x, y, 1); put(0, 3, x, y, 2); }
    /* tiles 4 and 5: the halves of an 8x16 sprite */
    put(0, 4, 0, 0, 1); put(0, 4, 6, 2, 3); put(0, 5, 7, 7, 3); put(0, 5, 1, 4, 2);
    /* the other pattern table: its own tile 1, and its own 8x16 halves */
    put(1, 1, 3, 3, 2); put(1, 1, 4, 3, 1); put(1, 1, 0, 7, 3);
    put(1, 4, 2, 1, 2); put(1, 5, 5, 6, 1);
}

static void read_cycle(void) { hw_cycle_start(0, HW_READ); (void)hw_read(0); hw_cycle_finish(true); }
static void write_cycle(uint16_t address, uint8_t value)
{
    hw_cycle_start(address, HW_WRITE);
    hw_write(address, value);
    hw_cycle_finish(true);
}
/* A $2002 read brings the picture service up to this cycle (and ppu.scanline
 * with it); nothing here depends on the flags it clears. */
static void sync_ppu(void) { hw_cycle_start(0x2002, HW_READ); (void)hw_read(0x2002); hw_cycle_finish(true); }
/* Whole frames, ending in vertical blank with the last picture complete. */
static void run_frames(int count)
{
    for (int i = 0; i < count * 29781; ++i) read_cycle();
    for (int guard = 0; guard < 40000; ++guard) {
        sync_ppu();
        if (ppu.scanline >= 243 && ppu.scanline < 250) return;
    }
    CHECK(!"the machine did not reach vertical blank");
}

typedef struct { uint8_t y, tile, attr, x; } Obj;
static uint32_t g_picture[W * H], g_plain[W * H];
static uint8_t  g_bg_opaque[W * H];

/* Power the machine on with `objs` in OAM and run whole frames with $2000 =
 * ctrl and $2001 = mask. g_picture is the finished picture. */
static void run_scene(const Obj *objs, size_t count, uint8_t ctrl, uint8_t mask)
{
    CHECK(cyc_load_ines(g_rom, sizeof g_rom));
    cyc_power_on(0);
    memset(ppu.ciram, 0, sizeof ppu.ciram);
    /* an opaque block of background: columns 4-8, rows 10-12 */
    for (unsigned row = 10; row <= 12; ++row)
        for (unsigned col = 4; col <= 8; ++col) ppu.ciram[row * 32 + col] = 2;
    static const uint8_t palette[32] = {
        0x0F, 0x21, 0x00, 0x10, 0x0F, 0x06, 0x16, 0x26, 0x0F, 0x09, 0x19, 0x29, 0x0F, 0x01, 0x11, 0x31,
        0x0F, 0x16, 0x2A, 0x30, 0x0F, 0x14, 0x24, 0x34, 0x0F, 0x12, 0x27, 0x38, 0x0F, 0x05, 0x15, 0x25,
    };
    memcpy(ppu.palette, palette, sizeof palette);
    memset(ppu.oam, 0xFF, sizeof ppu.oam);
    for (size_t i = 0; i < count; ++i) memcpy(ppu.oam + i * 4, &objs[i], 4);
    write_cycle(0x4017, 0x40);
    write_cycle(0x2000, ctrl);
    write_cycle(0x2001, mask);
    run_frames(3);
    memcpy(g_picture, cyc_frame_argb(), sizeof g_picture);
    memcpy(g_bg_opaque, cyc_frame_bg_opaque(), sizeof g_bg_opaque);
}

/* The same scene with sprites off: what the listed sprites are drawn over. */
static void run_plain(uint8_t ctrl, uint8_t mask)
{
    run_scene(NULL, 0, ctrl, (uint8_t)(mask & ~0x10u));
    memcpy(g_plain, g_picture, sizeof g_plain);
}

/* Draw what the core was told over the plain frame, by the console's rules. */
static void composite(uint32_t *out, bool left_column)
{
    memcpy(out, g_plain, sizeof g_plain);
    for (size_t i = g_spy.count; i-- > 0;) {
        const SpySprite *s = &g_spy.sprites[i];
        for (int r = 0; r < s->meta.h; ++r)
            for (int c = 0; c < s->meta.w; ++c) {
                const int x = s->meta.x + c, y = s->meta.y + r;
                const uint32_t pixel = s->pixels[r * s->meta.w + c];
                if (!pixel || x < 0 || x >= W || y < 0 || y >= H) continue;
                if (x < 8 && !left_column) continue;
                if (s->meta.priority && g_bg_opaque[y * W + x]) continue;
                out[y * W + x] = pixel;
            }
    }
}
static int differing(const uint32_t *a, const uint32_t *b, int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (a[y * W + x] != b[y * W + x] && !(x >= x0 && x < x1 && y >= y0 && y < y1)) ++n;
    return n;
}

static uint64_t art_hash(unsigned table, unsigned tile, unsigned h)
{
    uint64_t hash = 14695981039346656037ull;
    hash = (hash ^ 8u) * 1099511628211ull;
    hash = (hash ^ h) * 1099511628211ull;
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < 8; ++x)
            hash = (hash ^ (uint64_t)(g_art[table][tile + (y >> 3)][y & 7][x] + 1u)) * 1099511628211ull;
    return hash;
}

static const SpySprite *at(int x, int y)
{
    for (size_t i = 0; i < g_spy.count; ++i)
        if (g_spy.sprites[i].meta.x == x && g_spy.sprites[i].meta.y == y) return &g_spy.sprites[i];
    return NULL;
}

/* Present the machine's own picture through the adapter. */
static const uint32_t *present_native(void)
{
    int w = 0, h = 0;
    const uint32_t *out = cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h);
    CHECK(out != NULL && w == W && h == H);
    CHECK(g_spy.order_ok);
    return out;
}

static uint32_t g_expected[W * H], g_other[512 * H];

int main(void)
{
    if (!freopen(kStderrFile, "w", stderr)) return 2;
    make_cartridge();
    int w = 9, h = 9;

    /* ---- nothing enabled: one null check ---- */
    const Obj basic[] = {
        {49, 1, 0x00, 40},       /* 0: the mark, palette 0 */
        {49, 1, 0xC2, 60},       /* 1: the same art, both flips, palette 2 */
        {84, 1, 0x20, 28},       /* 2: half behind the background block */
        {99, 3, 0x01, 252},      /* 3: cut by the right edge */
        {236, 3, 0x03, 150},     /* 4: cut by the bottom edge */
        {99, 0, 0x00, 100},      /* 5: an empty tile */
        {119, 3, 0x00, 120},     /* 6: over ... */
        {121, 1, 0x02, 122},     /* 7: ... this one */
    };
    run_scene(basic, sizeof basic / sizeof basic[0], 0x00, 0x1E);
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h) == NULL);
    CHECK(w == 9 && h == 9);
    cyc_remix_shutdown();                     /* harmless when idle */
    CHECK(g_spy.created == 0 && g_spy.frames == 0 && g_spy.sprite_calls == 0 && g_spy.layer_calls == 0);
    CHECK(stderr_text()[0] == 0);
    CHECK(!cyc_render_has_compositor() && !cyc_background_enabled);

    /* ---- activation: what the core is told about the game ---- */
    char error[128] = "x";
    CHECK(cyc_remix_activate_package("test-game", "Test Game", "/packages/remix", error, sizeof error) ==
          RRMX_STATUS_OK);
    CHECK(cyc_remix_active() && error[0] == 0 && g_spy.created == 1);
    CHECK(!strcmp(g_spy.engine, "nesrecomp") && !strcmp(g_spy.platform, "nes"));
    CHECK(!strcmp(g_spy.game_id, "test-game") && !strcmp(g_spy.root, "/packages/remix"));
    CHECK(!strcmp(g_spy.entry, "remix.json"));
    CHECK(g_spy.desc.mode == RECOMP_REMIX_MODE_2D && g_spy.desc.api_version == RECOMP_REMIX_API_VERSION);
    CHECK(g_spy.desc.preferred_backend == RRMX_BACKEND_AUTO);
    char version[64] = "";
    CHECK(!strcmp(cyc_remix_format_build_version("1.2.3", version, sizeof version), "1.2.3+remix-spy-1"));

    /* ---- the native picture: the list is what the PPU drew ---- */
    static uint32_t before[W * H];
    memcpy(before, cyc_frame_argb(), sizeof before);
    const uint32_t *out = present_native();
    CHECK(out != cyc_frame_argb());
    CHECK(!memcmp(before, cyc_frame_argb(), sizeof before));       /* the input is read-only */
    CHECK(out && out[0] == (before[0] ^ 0x00010000u));              /* the core's frame is shown */
    CHECK(out && !memcmp(out + 1, before + 1, sizeof before - sizeof before[0]));
    CHECK(g_spy.frames == 1 && g_spy.sprite_calls == 1 && g_spy.layer_calls == 1 && g_spy.layers_given == 0);
    CHECK(g_spy.count == 7);                  /* every slot but the empty tile */
    const SpySprite *a = at(40, 50), *b = at(60, 50), *behind = at(28, 85), *right = at(252, 100);
    const SpySprite *bottom = at(150, 237), *upper = at(120, 120), *lower = at(122, 122);
    CHECK(a && b && behind && right && bottom && upper && lower && !at(100, 100));
    if (a && b && behind && right && bottom && upper && lower) {
        CHECK(a->meta.w == 8 && a->meta.h == 8 && a->meta.tile_id == 1 && a->meta.palette_id == 0);
        CHECK(!a->meta.hflip && !a->meta.vflip && a->meta.priority == 0);
        CHECK(b->meta.hflip && b->meta.vflip && b->meta.palette_id == 2 && b->meta.tile_id == 1);
        CHECK(behind->meta.priority == 1 && right->meta.palette_id == 1 && bottom->meta.palette_id == 3);
        /* pixel-only hash: the same art in another palette and orientation is the same sprite */
        CHECK(a->meta.hash64 == art_hash(0, 1, 8) && b->meta.hash64 == a->meta.hash64);
        CHECK(right->meta.hash64 == art_hash(0, 3, 8) && right->meta.hash64 != a->meta.hash64);
        CHECK(lower->meta.hash64 == a->meta.hash64);
        /* pixels as placed: (0,0) of the art is color 1, (1,0) color 2, (0,1) color 3 */
        const uint32_t c1 = hw_palette_argb[0x16], c2 = hw_palette_argb[0x2A], c3 = hw_palette_argb[0x30];
        CHECK(a->pixels[0] == c1 && a->pixels[1] == c2 && a->pixels[8] == c3 && a->pixels[63] == c1);
        CHECK(a->pixels[2] == 0);
        const uint32_t d1 = hw_palette_argb[0x12], d2 = hw_palette_argb[0x27], d3 = hw_palette_argb[0x38];
        CHECK(b->pixels[63] == d1 && b->pixels[62] == d2 && b->pixels[55] == d3 && b->pixels[0] == d1);
        for (size_t i = 0; i < g_spy.count; ++i) CHECK(!g_spy.sprites[i].meta.is_hud);
    }
    static uint32_t seen[W * H];
    memcpy(seen, g_picture, sizeof seen);
    run_plain(0x00, 0x1E);
    composite(g_expected, true);
    CHECK(differing(g_expected, seen, 0, 0, 0, 0) == 0);
    CHECK(differing(g_plain, seen, 0, 0, 0, 0) > 100);            /* the sprites are in the picture */

    /* ---- the picture decides: a sprite it does not show as decoded is left out ---- */
    run_scene(basic, sizeof basic / sizeof basic[0], 0x00, 0x1E);
    ppu.oam[3] = 200;                         /* OAM changed after the frame was drawn */
    present_native();
    CHECK(g_spy.count == 6 && !at(200, 50) && !at(40, 50) && at(60, 50));
    ppu.palette[0x19] = 0x02;                 /* so did a palette entry slot 1 uses */
    present_native();
    CHECK(g_spy.count == 4 && !at(60, 50) && !at(122, 122) && at(252, 100) && at(120, 120));

    /* ---- the eight-sprite limit ---- */
    Obj row[10];
    for (int i = 0; i < 9; ++i) { row[i].y = 59; row[i].tile = 3; row[i].attr = 0; row[i].x = (uint8_t)(10 + 12 * i); }
    row[9].y = 63; row[9].tile = 3; row[9].attr = 0; row[9].x = 200;   /* dropped on its first four lines */
    run_scene(row, 10, 0x00, 0x1E);
    memcpy(seen, g_picture, sizeof seen);
    present_native();
    CHECK(g_spy.count == 8 && !at(10 + 12 * 8, 60) && !at(200, 64));
    run_plain(0x00, 0x1E);
    composite(g_expected, true);
    CHECK(differing(g_expected, seen, 200, 68, 208, 72) == 0);    /* all but the half-shown sprite */
    CHECK(differing(g_expected, seen, 0, 0, 0, 0) == 32);         /* which stays part of the frame */

    /* A ninth sprite that the picture cannot speak for (behind the opaque
     * block all over) is still left out: the PPU never drew it. */
    for (int i = 0; i < 8; ++i) { row[i].y = 83; row[i].tile = 3; row[i].attr = 0; row[i].x = (uint8_t)(100 + 12 * i); }
    row[8].y = 83; row[8].tile = 3; row[8].attr = 0x20; row[8].x = 40;
    run_scene(row, 9, 0x00, 0x1E);
    present_native();
    CHECK(g_spy.count == 8 && !at(40, 84) && at(100, 84));

    /* ---- 8x16 sprites ---- */
    const Obj tall[] = {
        {89, 4, 0x80, 80},       /* tiles 4 and 5 of table 0, upside down */
        {89, 5, 0x41, 100},      /* an odd tile number: tiles 4 and 5 of table 1 */
    };
    run_scene(tall, 2, 0x20, 0x1E);
    memcpy(seen, g_picture, sizeof seen);
    present_native();
    CHECK(g_spy.count == 2);
    a = at(80, 90);
    b = at(100, 90);
    CHECK(a && a->meta.h == 16 && a->meta.w == 8 && a->meta.tile_id == 4 && a->meta.vflip);
    CHECK(a && a->meta.hash64 == art_hash(0, 4, 16));
    CHECK(b && b->meta.h == 16 && b->meta.tile_id == 0x104 && b->meta.hflip && b->meta.hash64 == art_hash(1, 4, 16));
    CHECK(a && a->pixels[15 * 8 + 0] == hw_palette_argb[0x16]);    /* (0,0) of the art, flipped to the last row */
    run_plain(0x20, 0x1E);
    composite(g_expected, true);
    CHECK(differing(g_expected, seen, 0, 0, 0, 0) == 0);
    CHECK(differing(g_plain, seen, 0, 0, 0, 0) == 6);

    /* ---- the other pattern table, and the hidden left column ---- */
    const Obj table[] = { {29, 1, 0x00, 4}, {29, 1, 0x00, 90} };
    run_scene(table, 2, 0x08, 0x1A);          /* sprites from $1000; no sprites in the left 8 pixels */
    memcpy(seen, g_picture, sizeof seen);
    present_native();
    CHECK(g_spy.count == 2);
    a = at(90, 30);
    CHECK(a && a->meta.tile_id == 0x101 && a->meta.hash64 == art_hash(1, 1, 8));
    run_plain(0x08, 0x1A);
    composite(g_expected, false);
    CHECK(differing(g_expected, seen, 0, 0, 0, 0) == 0);
    CHECK(differing(g_plain, seen, 0, 0, 0, 0) == 4);             /* one whole sprite, one pixel of the other */

    /* ---- sprites off: an empty list, not a stale one ---- */
    run_scene(basic, sizeof basic / sizeof basic[0], 0x00, 0x0E);
    present_native();
    CHECK(g_spy.count == 0 && g_spy.sprites_null);

    /* ---- other pictures carry no list ---- */
    run_scene(basic, sizeof basic / sizeof basic[0], 0x00, 0x1E);
    present_native();
    CHECK(g_spy.count == 7);
    static uint32_t copy[W * H];
    memcpy(copy, cyc_frame_argb(), sizeof copy);
    /* a game's own picture function that left the machine's picture as it is */
    CHECK(cyc_remix_process(copy, W, H, true, &w, &h) != NULL);
    CHECK(g_spy.count == 7 && w == W && h == H);
    CHECK(cyc_remix_process(copy, W, H, false, &w, &h) != NULL);
    CHECK(g_spy.count == 0 && g_spy.sprites_null);
    copy[W * H - 1] ^= 1u;                                                 /* one that drew into it */
    CHECK(cyc_remix_process(copy, W, H, true, &w, &h) != NULL);
    CHECK(g_spy.count == 0 && g_spy.sprites_null && w == W && h == H);
    present_native();
    CHECK(g_spy.count == 7);
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, false, &w, &h) != NULL);   /* a machine frame is running */
    CHECK(g_spy.count == 0 && g_spy.sprites_null);
    for (size_t i = 0; i < sizeof g_other / sizeof g_other[0]; ++i) g_other[i] = 0xFF000000u | (uint32_t)(i * 7u);
    present_native();
    CHECK(cyc_remix_process(g_other, 512, H, true, &w, &h) != NULL);           /* a widescreen picture */
    CHECK(g_spy.count == 0 && g_spy.sprites_null && w == 512 && h == H);
    CHECK(g_spy.layers_given == 0 && g_spy.layer_calls == g_spy.frames);
    /* refused input never reaches the core */
    const int frames = g_spy.frames;
    CHECK(cyc_remix_process(NULL, W, H, true, &w, &h) == NULL);
    CHECK(cyc_remix_process(copy, 0, H, true, &w, &h) == NULL);
    CHECK(cyc_remix_process(copy, W, H, true, NULL, &h) == NULL);
    CHECK(cyc_remix_process(copy, RECOMP_REMIX_MAX_OUTPUT_DIM + 1, 1, true, &w, &h) == NULL);
    CHECK(g_spy.frames == frames);

    /* ---- nothing was installed in the machine ---- */
    CHECK(!cyc_render_has_compositor() && !cyc_background_enabled);
    static uint32_t background[W * H];
    CHECK(!cyc_render_background(background));
    CHECK(stderr_text()[0] == 0);

    /* ---- activating again replaces the context ---- */
    CHECK(cyc_remix_activate_package("test-game", "", "/packages/other", NULL, 0) == RRMX_STATUS_OK);
    CHECK(g_spy.created == 2 && g_spy.destroyed == 1 && !strcmp(g_spy.root, "/packages/other"));
    CHECK(cyc_remix_activate_package("test-game", "", NULL, error, sizeof error) == RRMX_STATUS_INVALID_ARGUMENT);
    CHECK(!cyc_remix_active() && g_spy.destroyed == 2 && error[0] != 0);
    CHECK(stderr_text()[0] == 0);

    /* ---- GPU device loss: one line, the remix ends, play goes on ---- */
    CHECK(cyc_remix_activate_package("test-game", "", "/packages/remix", NULL, 0) == RRMX_STATUS_OK);
    present_native();
    g_spy.device_lost = true;
    memcpy(before, cyc_frame_argb(), sizeof before);
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h) == NULL);
    CHECK(!cyc_remix_active() && g_spy.destroyed == g_spy.created);
    CHECK(!memcmp(before, cyc_frame_argb(), sizeof before));
    const int lost_frames = g_spy.frames;
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h) == NULL);
    run_frames(1);                            /* the machine is untouched */
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h) == NULL);
    CHECK(g_spy.frames == lost_frames);
    const char *log = stderr_text();
    CHECK(!strcmp(log, "[nes_remix] Visual Remix disabled after GPU device loss. Running normally.\n"));
    CHECK(count_of(log, "\n") == 1);
    /* a failed frame on a live backend is not device loss: the game's own
     * picture is shown and the remix stays */
    g_spy.device_lost = false;
    CHECK(cyc_remix_activate_package("test-game", "", "/packages/remix", NULL, 0) == RRMX_STATUS_OK);
    g_spy.frame_fails = true;
    CHECK(cyc_remix_process(cyc_frame_argb(), W, H, true, &w, &h) == NULL);
    CHECK(cyc_remix_active());
    g_spy.frame_fails = false;
    present_native();
    cyc_remix_shutdown();
    cyc_remix_shutdown();
    CHECK(!cyc_remix_active() && g_spy.destroyed == g_spy.created);
    CHECK(count_of(stderr_text(), "\n") == 1);

    fflush(stderr);
    if (g_failures) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("visual_remix_capture: OK\n");
    return 0;
}
