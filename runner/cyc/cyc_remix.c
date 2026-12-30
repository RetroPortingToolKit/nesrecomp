/*
 * cyc_remix.c - optional Visual Remix presentation adapter; see cyc_remix.h.
 *
 * Hard rules kept here:
 *   - No dlopen / LoadLibrary, no plugin search path, no environment variable,
 *     no config.ini key.
 *   - Activated strictly by an enabled data-only .nesmod package through the
 *     mod runtime (nes_mod_committed_plugin_package).
 *   - Presentation only, read-only inputs. The machine is read through the
 *     compositor seams a game's own picture code uses (cyc_render.h,
 *     cyc_core.h); nothing here writes guest memory, advances a device, turns
 *     a capture on or is serialized.
 *   - With no remix package enabled: no probe, no log line, no allocation, and
 *     cyc_remix_process() returns on one null check.
 */
#include "cyc_remix.h"

#include "cyc_core.h"
#include "cyc_render.h"
#include "recomp_remix_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef NESRECOMP_ENABLE_MODS
#define NESRECOMP_ENABLE_MODS 0
#endif
#if NESRECOMP_ENABLE_MODS
#include "../include/mod_runtime.h"
#ifndef CYC_MOD_GAME_ID
#error "a cycle game built with mods defines CYC_MOD_GAME_ID (nesrecomp_add_cycle_game)"
#endif
#endif

_Static_assert(RECOMP_REMIX_API_VERSION_MAJOR == 1u && RECOMP_REMIX_API_VERSION_MINOR == 0u,
               "cyc_remix.c requires recomp-remix-api v1.0.x");

enum { NES_W = 256, NES_H = 240, SLOTS = 64, SPRITE_W = 8, SPRITE_MAX_H = 16 };

static RrmxContext *s_ctx;
static uint32_t    *s_frame;       /* the core's working copy of the picture */
static size_t       s_frame_cap;

/* ---- the frame's sprites ----
 *
 * Decoded with the PPU's own rules (hw_ppu_native.inc pn_object_table,
 * pn_object_row and pn_draw; the same rules as cyc_render_sprites): a sprite's
 * first line is OAM Y + 1, the first eight in range on a line are drawn, the
 * lowest slot with a pixel owns it, and a sprite behind the background shows
 * only where the background is transparent.
 *
 * The state is the frame's as the compositor seams give it: the OAM at the end
 * of the frame, each line's $2000/$2001 bits, and pattern and palette memory
 * as they are now. A game can change any of them in the middle of a frame, so
 * every listed sprite is checked against the picture itself: a sprite is
 * listed only when each pixel the rules say is visible shows exactly its
 * color. Anything else stays part of the frame and is not listed. */
typedef struct {
    bool     in_frame, listed;
    int      x, y, h;                              /* y: its first line */
    uint8_t  tile, attr;
    uint16_t pattern;                              /* pattern address of its first tile */
    uint64_t hash;
    uint8_t  index[SPRITE_W * SPRITE_MAX_H];       /* color 0-3, as placed (flips applied) */
    uint32_t argb[SPRITE_W * SPRITE_MAX_H];        /* 0 = transparent */
} Sprite;

static Sprite   s_sprites[SLOTS];
static uint64_t s_selected[NES_H];                 /* per line: the slots the PPU draws */

static int sprite_height(const CycLine *lines, int evaluated_on)
{
    return (lines[evaluated_on].ctrl & 0x20) ? 16 : 8;
}

static void decode_sprite(Sprite *s, const uint8_t *o, const CycLine *lines)
{
    memset(s, 0, sizeof *s);
    if (o[0] >= 0xEF) return;                      /* first line 240 or later */
    const int evaluated_on = o[0];                 /* the line before its first */
    s->in_frame = true;
    s->y = o[0] + 1;
    s->x = o[3];
    s->h = sprite_height(lines, evaluated_on);
    s->tile = o[1];
    s->attr = o[2];
    const bool tall = s->h == 16, hflip = (o[2] & 0x40) != 0, vflip = (o[2] & 0x80) != 0;
    const uint16_t table = (lines[evaluated_on].ctrl & 0x08) ? 0x1000 : 0;
    s->pattern = tall ? (uint16_t)(((o[1] & 1) ? 0x1000 : 0) + (o[1] & 0xFE) * 16) : (uint16_t)(table + o[1] * 16);
    const bool grey = (lines[s->y].mask & 0x01) != 0;
    /* Pixel-only FNV-1a over the unflipped picture, per recomp_remix_api.h. */
    uint64_t hash = 14695981039346656037ull;
    hash = (hash ^ (uint64_t)SPRITE_W) * 1099511628211ull;
    hash = (hash ^ (uint64_t)s->h) * 1099511628211ull;
    bool any = false;
    for (int row = 0; row < s->h; ++row) {
        const uint16_t at = (uint16_t)(s->pattern + (row >= 8 ? 16 : 0) + (row & 7));
        const uint8_t lo = cyc_render_chr(at), hi = cyc_render_chr((uint16_t)(at + 8));
        for (int col = 0; col < SPRITE_W; ++col) {
            const unsigned v = ((lo >> (7 - col)) & 1u) | (((hi >> (7 - col)) & 1u) << 1);
            hash = (hash ^ (uint64_t)(v + 1u)) * 1099511628211ull;
            const int placed = (vflip ? s->h - 1 - row : row) * SPRITE_W + (hflip ? SPRITE_W - 1 - col : col);
            s->index[placed] = (uint8_t)v;
            if (!v) continue;
            uint8_t color = cyc_render_palette(16 + (int)(o[2] & 3) * 4 + (int)v);
            if (grey) color &= 0x30;
            s->argb[placed] = cyc_render_color_value(color);
            any = true;
        }
    }
    s->hash = hash;
    /* Listed unless a rule below, or the picture, says otherwise. */
    s->listed = any;
}

/* The sprites of the native picture `picture` (256x240), or none. */
static size_t capture_sprites(const uint32_t *picture, RrmxSprite2D *out)
{
    const uint8_t *oam = cyc_render_oam();
    const CycLine *lines = cyc_frame_lines();
    const uint8_t *bg_opaque = cyc_frame_bg_opaque();
    if (!oam || !lines || !bg_opaque) return 0;
    for (int slot = 0; slot < SLOTS; ++slot) decode_sprite(&s_sprites[slot], oam + slot * 4, lines);

    /* What the PPU draws on each line: the first eight sprites in range,
     * found on the line before with that line's sprite size. */
    s_selected[0] = 0;
    for (int line = 1; line < NES_H; ++line) {
        const int h = sprite_height(lines, line - 1);
        uint64_t selected = 0;
        for (int slot = 0, n = 0; slot < SLOTS && n < 8; ++slot) {
            const int row = line - 1 - oam[slot * 4];
            if (row < 0 || row >= h) continue;
            selected |= (uint64_t)1 << slot;
            ++n;
        }
        s_selected[line] = selected;
    }

    /* A sprite is described by one size, one pattern table, one palette
     * rendition and one position. Leave out any whose lines disagree: dropped
     * on a line by the eight-sprite limit, sprites off on a line, a size,
     * table, greyscale or emphasis change inside it. */
    const unsigned emphasis = lines[NES_H - 1].mask >> 5;   /* what cyc_render_color_value uses */
    for (int slot = 0; slot < SLOTS; ++slot) {
        Sprite *s = &s_sprites[slot];
        if (!s->listed) continue;
        const uint8_t ctrl = lines[s->y - 1].ctrl & 0x28, mask = lines[s->y].mask & 0xF1;
        if (!(mask & 0x10) || (unsigned)(mask >> 5) != emphasis) s->listed = false;
        for (int line = s->y; s->listed && line < s->y + s->h && line < NES_H; ++line) {
            if (!((s_selected[line] >> slot) & 1u) || (lines[line - 1].ctrl & 0x28) != ctrl ||
                (lines[line].mask & 0xF1) != mask)
                s->listed = false;
        }
    }

    /* The picture decides: where the rules say a sprite's pixel shows, the
     * picture must show that color. */
    for (int line = 1; line < NES_H; ++line) {
        const uint64_t selected = s_selected[line];
        if (!selected || !(lines[line].mask & 0x10)) continue;
        const bool left = (lines[line].mask & 0x04) != 0;
        for (int x = left ? 0 : 8; x < NES_W; ++x) {
            for (int slot = 0; slot < SLOTS; ++slot) {
                if (!((selected >> slot) & 1u)) continue;
                const Sprite *s = &s_sprites[slot];
                const int col = x - s->x, row = line - s->y;
                if (!s->in_frame || col < 0 || col >= SPRITE_W || row < 0 || row >= s->h) continue;
                const int placed = row * SPRITE_W + col;
                if (!s->index[placed]) continue;
                /* The lowest slot with a pixel here owns it. */
                if (!((s->attr & 0x20) && bg_opaque[line * NES_W + x]) &&
                    picture[line * NES_W + x] != s->argb[placed])
                    s_sprites[slot].listed = false;
                break;
            }
        }
    }

    size_t count = 0;
    for (int slot = 0; slot < SLOTS && count < RECOMP_REMIX_MAX_SPRITES; ++slot) {
        const Sprite *s = &s_sprites[slot];
        if (!s->listed) continue;
        RrmxSprite2D *sprite = &out[count++];
        memset(sprite, 0, sizeof *sprite);
        sprite->tile_id = (uint16_t)(s->pattern >> 4);        /* 0-511 over both pattern tables */
        sprite->palette_id = s->attr & 3;
        /* The hardware bit as it is: 0 in front of the background, 1 behind. */
        sprite->priority = (s->attr & 0x20) ? 1 : 0;
        sprite->x = (int16_t)s->x;
        sprite->y = (int16_t)s->y;
        sprite->w = SPRITE_W;
        sprite->h = (uint8_t)s->h;
        sprite->hflip = (s->attr & 0x40) != 0;
        sprite->vflip = (s->attr & 0x80) != 0;
        sprite->is_hud = false;                                /* never guessed */
        sprite->hash64 = s->hash;
        sprite->pixels_argb = s->argb;
    }
    return count;
}

/* ---- the core ---- */

/* The core's device is gone. Runs on the window's thread, which is also where
 * mods activate, so the context and the buffers can go at once. */
static void device_lost(void)
{
    cyc_remix_shutdown();
    fprintf(stderr, "[nes_remix] Visual Remix disabled after GPU device loss. Running normally.\n");
}

int cyc_remix_activate_package(const char *game_id, const char *display_name, const char *package_root,
                               char *error, size_t error_cap)
{
    cyc_remix_shutdown();
    if (error && error_cap) error[0] = '\0';
    if (!package_root || !*package_root) {
        if (error && error_cap) snprintf(error, error_cap, "missing remix package root");
        return RRMX_STATUS_INVALID_ARGUMENT;
    }
    RrmxCreateDesc desc;
    memset(&desc, 0, sizeof desc);
    desc.api_version = RECOMP_REMIX_API_VERSION;
    desc.mode = RECOMP_REMIX_MODE_2D;
    desc.preferred_backend = RRMX_BACKEND_AUTO;
    desc.engine = "nesrecomp";
    desc.platform = "nes";
    desc.game_id = game_id ? game_id : "";
    desc.display_name = (display_name && *display_name) ? display_name : desc.game_id;
    desc.package_root = package_root;
    desc.entry_file = "remix.json";

    char local[256] = "";
    RrmxContext *ctx = NULL;
    const RrmxStatus status = rrmx_api_create(&desc, &ctx, local, sizeof local);
    if (status != RRMX_STATUS_OK || !ctx) {
        const char *message = local[0] ? local : rrmx_api_status_message(status);
        if (!message) message = "unknown error";
        if (error && error_cap) snprintf(error, error_cap, "%s", message);
        /* Reached only with a remix package enabled. */
        if (status == RRMX_STATUS_PLATFORM_UNSUPPORTED || status == RRMX_STATUS_CORE_ABSENT)
            fprintf(stderr, "[nes_remix] %s Running normally.\n", message);
        else
            fprintf(stderr, "[nes_remix] package disabled: %s\n", message);
        if (ctx) rrmx_api_destroy(ctx);
        return status == RRMX_STATUS_OK ? (int)RRMX_STATUS_INVALID_ARGUMENT : (int)status;
    }
    s_ctx = ctx;
    return RRMX_STATUS_OK;
}

bool cyc_remix_active(void) { return s_ctx != NULL; }

const uint32_t *cyc_remix_process(const uint32_t *argb, int width, int height, bool machine_idle,
                                  int *out_width, int *out_height)
{
    RrmxContext *ctx = s_ctx;
    if (!ctx) return NULL;
    if (!argb || width <= 0 || height <= 0 || !out_width || !out_height ||
        width > RECOMP_REMIX_MAX_OUTPUT_DIM || height > RECOMP_REMIX_MAX_OUTPUT_DIM)
        return NULL;
    const size_t count = (size_t)width * (size_t)height;
    if (count > s_frame_cap) {
        uint32_t *grown = (uint32_t *)realloc(s_frame, count * sizeof *grown);
        if (!grown) return NULL;
        s_frame = grown;
        s_frame_cap = count;
    }
    /* The core may change its frame in place; the caller's picture is not its. */
    memcpy(s_frame, argb, count * sizeof *s_frame);

    /* Only the machine's own native picture is described. A game that supplies
     * its own picture hands over a copy, so the pixels decide, not the pointer.
     * A wider, changed or HD picture is a plain frame: an empty list, never a
     * stale one. */
    RrmxSprite2D sprites[SLOTS];
    size_t sprite_count = 0;
    const uint32_t *machine = cyc_frame_argb();
    const bool native = machine_idle && width == NES_W && height == NES_H && machine &&
                        (argb == machine || !memcmp(argb, machine, NES_W * NES_H * sizeof *argb));
    if (native) sprite_count = capture_sprites(s_frame, sprites);
    rrmx_api_submit_sprites_2d(ctx, sprite_count ? sprites : NULL, sprite_count);
    /* The background under the sprites is not available read-only (docs/VISUAL_REMIX.md). */
    rrmx_api_submit_layers_2d(ctx, NULL, 0);

    if (!rrmx_api_on_frame_argb(ctx, s_frame, (size_t)width, width, height)) {
        const char *backend = rrmx_api_active_backend_name(ctx);
        if (backend && !strcmp(backend, "none")) device_lost();
        return NULL;
    }
    const uint32_t *pixels = NULL;
    int w = 0, h = 0;
    if (!rrmx_api_get_output_frame_argb(ctx, &pixels, &w, &h, NULL) || !pixels || w <= 0 || h <= 0 ||
        w > RECOMP_REMIX_MAX_OUTPUT_DIM || h > RECOMP_REMIX_MAX_OUTPUT_DIM) {
        /* The core changed the base frame in place. */
        pixels = s_frame;
        w = width;
        h = height;
    }
    *out_width = w;
    *out_height = h;
    return pixels;
}

const char *cyc_remix_format_build_version(const char *base, char *out, size_t cap)
{
    RrmxBuildInfo info;
    memset(&info, 0, sizeof info);
    rrmx_api_get_build_info(&info);
    /* No core linked (or no room to say so): the caller's own string, not a copy. */
    if (!info.core_present || !info.version_tag || !info.version_tag[0] || !out || !cap) return base;
    snprintf(out, cap, "%s+%s", (base && *base) ? base : "dev", info.version_tag);
    return out;
}

void cyc_remix_shutdown(void)
{
    /* The context goes BEFORE any buffer it may still borrow. */
    RrmxContext *ctx = s_ctx;
    s_ctx = NULL;
    if (ctx) rrmx_api_destroy(ctx);
    free(s_frame);
    s_frame = NULL;
    s_frame_cap = 0;
}

/* ---- the mod plugin ---- */

#if NESRECOMP_ENABLE_MODS
/* Every activation pass starts with no remix; the package, when its feature is
 * enabled, then activates it. */
static void remix_reset(void) { cyc_remix_shutdown(); }

/* Called by the mod runtime only when an enabled feature of the committed plan
 * names CYC_REMIX_PLUGIN_ID. */
static void remix_activate(void)
{
    char package[128] = "", root[2048] = "";
    if (!nes_mod_committed_plugin_package(CYC_REMIX_PLUGIN_ID, package, (uint32_t)sizeof package, root,
                                          (uint32_t)sizeof root))
        return;
    (void)cyc_remix_activate_package(CYC_MOD_GAME_ID, CYC_MOD_GAME_ID, root, NULL, 0);
}

/* Registration alone changes nothing. Local only: the picture of one computer
 * is no part of a match, so an online session leaves the feature out on every
 * peer (mod_runtime.h nes_mod_register_local_only_plugin). */
NES_MOD_CONSTRUCTOR(register_engine_visual_remix)
{
    if (!nes_mod_register_reset_callback(remix_reset) ||
        !nes_mod_register_local_only_plugin(CYC_REMIX_PLUGIN_ID, "changes the picture on this computer only") ||
        !nes_mod_register_activation_plugin(CYC_REMIX_PLUGIN_ID, remix_activate))
        fprintf(stderr, "[Mods] Failed to register Visual Remix\n");
}
#endif
