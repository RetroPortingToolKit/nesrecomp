/* SPDX-License-Identifier: MIT
 * nesrecomp host adapter for the versioned 2D remix plugin ABI (recomp_remix_abi.h).
 *
 * Loads an optional dynamic plugin via dlopen / LoadLibraryA when configured
 * via RECOMP_REMIX_LIB=/path/to/plugin (or a default plugin next to the host).
 * Zero overhead when inactive: background layer capture is only armed while a
 * plugin context is active, and presentation hooks reduce to one null check.
 */
#include "nes_remix.h"

#include "cyc_core.h"
#include "cyc_render.h"
#include "recomp_remix_abi.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define NES_REMIX_MAX_SPRITE_PIXELS (8u * 16u)

static void *g_remix_dl = NULL;
static RrmxPluginV1 g_remix_plugin;
static uint32_t g_remix_plugin_size = 0;
static bool g_remix_plugin_loaded = false;
static RrmxAbiContext *g_remix_ctx = NULL;
static bool g_remix_netplay_active = false;
static char g_remix_game_id[128];
static char g_remix_display_name[128];

static uint32_t *g_work_argb = NULL;
static uint32_t *g_bg1_layer = NULL;
static uint32_t *g_hud_layer = NULL;
static uint32_t *g_obj_layer = NULL;
static size_t g_layer_cap = 0;
static uint32_t g_bg_full[256u * 240u];
static uint32_t *g_sprite_pix_pool = NULL;

static uint64_t g_cached_gen = 0;
static int g_cached_src_w = 0;
static int g_cached_src_h = 0;
static const uint32_t *g_cached_out = NULL;
static int g_cached_out_w = 0;
static int g_cached_out_h = 0;

static bool nes_remix_file_exists(const char *path) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool nes_remix_ram_read(void *user, uint32_t addr, uint8_t *out, size_t len) {
    (void)user;
    const uint8_t *ram = cyc_cpu_ram();
    if (!ram || !out || len == 0 || addr >= 0x800u || len > 0x800u - addr) return false;
    memcpy(out, ram + addr, len);
    return true;
}

static bool nes_remix_resolve_lib(char *out_path, size_t cap) {
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    if (env_lib && env_lib[0]) {
        snprintf(out_path, cap, "%s", env_lib);
        return true;
    }
#if defined(_WIN32)
    static const char *kDefaults[] = {"recomp_remix_plugin.dll", "plugins\\recomp_remix_plugin.dll"};
#elif defined(__APPLE__)
    static const char *kDefaults[] = {"librecomp_remix_plugin.dylib", "plugins/librecomp_remix_plugin.dylib"};
#else
    static const char *kDefaults[] = {"librecomp_remix_plugin.so", "plugins/librecomp_remix_plugin.so"};
#endif
    for (size_t i = 0; i < sizeof(kDefaults) / sizeof(kDefaults[0]); ++i) {
        if (nes_remix_file_exists(kDefaults[i])) {
            snprintf(out_path, cap, "%s", kDefaults[i]);
            return true;
        }
    }
    return false;
}

static bool nes_remix_resolve_config(char *out_path, size_t cap) {
    const char *env_cfg = getenv("RECOMP_REMIX_CONFIG");
    if (env_cfg && env_cfg[0]) {
        snprintf(out_path, cap, "%s", env_cfg);
        return true;
    }
    if (!g_remix_game_id[0]) return false;
    static const char *kPrefixes[] = {"mods/visual-remix/", "plugins/", ""};
    static const char *kExts[] = {".remix.json"};
    char candidate[512];
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++i) {
        for (size_t j = 0; j < sizeof(kExts) / sizeof(kExts[0]); ++j) {
            int n = snprintf(candidate, sizeof(candidate), "%s%s%s", kPrefixes[i], g_remix_game_id, kExts[j]);
            if (n > 0 && (size_t)n < sizeof(candidate) && nes_remix_file_exists(candidate)) {
                snprintf(out_path, cap, "%s", candidate);
                return true;
            }
        }
    }
    return false;
}

static bool nes_remix_should_enable(void) {
    const char *en = getenv("RECOMP_REMIX_ENABLED");
    if (en && en[0]) return en[0] != '0';
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    return (env_lib && env_lib[0]);
}

static bool nes_remix_load_plugin(void) {
    if (g_remix_plugin_loaded) return true;
    char lib_path[1024];
    if (!nes_remix_resolve_lib(lib_path, sizeof(lib_path))) return false;

    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    g_remix_plugin.struct_size = (uint32_t)sizeof(g_remix_plugin);
    RrmxAbiGetV1Fn get_fn = NULL;
#if defined(_WIN32)
    HMODULE mod = LoadLibraryA(lib_path);
    if (!mod) {
        fprintf(stderr, "[nes_remix] LoadLibraryA failed for '%s'\n", lib_path);
        return false;
    }
    get_fn = (RrmxAbiGetV1Fn)(void *)GetProcAddress(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = (void *)mod;
#else
    void *mod = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!mod) {
        fprintf(stderr, "[nes_remix] dlopen failed for '%s': %s\n", lib_path, dlerror());
        return false;
    }
    *(void **)(&get_fn) = dlsym(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = mod;
#endif
    if (!get_fn || !get_fn(&g_remix_plugin) ||
        g_remix_plugin.struct_size < RRMX_PLUGIN_V1_MIN_SIZE ||
        g_remix_plugin.abi_version != RRMX_ABI_VERSION ||
        (g_remix_plugin.supported_modes & RRMX_ABI_MODE_2D) == 0) {
        fprintf(stderr, "[nes_remix] invalid or incompatible remix plugin '%s'\n", lib_path);
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
        memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
        g_remix_plugin_size = 0;
        return false;
    }
    g_remix_plugin_size = g_remix_plugin.struct_size;
    g_remix_plugin_loaded = true;
    return true;
}

static bool nes_remix_ensure_buffers(size_t pixels) {
    if (pixels <= g_layer_cap && g_work_argb && g_bg1_layer && g_hud_layer && g_obj_layer) return true;
    uint32_t *w = (uint32_t *)realloc(g_work_argb, pixels * sizeof(uint32_t));
    if (!w) return false;
    g_work_argb = w;
    uint32_t *b = (uint32_t *)realloc(g_bg1_layer, pixels * sizeof(uint32_t));
    if (!b) return false;
    g_bg1_layer = b;
    uint32_t *h = (uint32_t *)realloc(g_hud_layer, pixels * sizeof(uint32_t));
    if (!h) return false;
    g_hud_layer = h;
    uint32_t *o = (uint32_t *)realloc(g_obj_layer, pixels * sizeof(uint32_t));
    if (!o) return false;
    g_obj_layer = o;
    g_layer_cap = pixels;
    return true;
}

/* Detect a NES mid-frame scroll/register split used for top or bottom status bars
 * (Sprite-0 hit or mapper scanline IRQ). Returns [top_end, bot_start) playfield rows. */
static void nes_remix_detect_hud_split(int fb_h, int *out_top_end, int *out_bot_start) {
    *out_top_end = 0;
    *out_bot_start = fb_h;
    const CycLine *lines = cyc_frame_lines();
    if (!lines || fb_h < 64) return;

    int top_limit = fb_h < 72 ? fb_h : 72;
    for (int y = 16; y < top_limit; ++y) {
        if (!(lines[y].mask & 0x08u) || !(lines[y - 1].mask & 0x08u)) continue;
        int sx0 = cyc_render_line_scroll_x(y - 1);
        int sx1 = cyc_render_line_scroll_x(y);
        int sy0 = cyc_render_line_scroll_y(y - 1);
        int sy1 = cyc_render_line_scroll_y(y);
        bool sy_step = (sy1 == sy0 + 1) || (sy0 == 239 && sy1 == 0) || (sy0 == 479 && sy1 == 0);
        bool ctrl_changed = ((lines[y].ctrl ^ lines[y - 1].ctrl) & 0x38u) != 0u;
        if (sx0 != sx1 || !sy_step || ctrl_changed) {
            *out_top_end = y + 1;
        }
    }

    int bot_lo = fb_h > 72 ? fb_h - 64 : 176;
    for (int y = bot_lo; y < fb_h - 8; ++y) {
        if (!(lines[y].mask & 0x08u) || !(lines[y - 1].mask & 0x08u)) continue;
        int sx0 = cyc_render_line_scroll_x(y - 1);
        int sx1 = cyc_render_line_scroll_x(y);
        int sy0 = cyc_render_line_scroll_y(y - 1);
        int sy1 = cyc_render_line_scroll_y(y);
        bool sy_step = (sy1 == sy0 + 1) || (sy0 == 239 && sy1 == 0) || (sy0 == 479 && sy1 == 0);
        bool ctrl_changed = ((lines[y].ctrl ^ lines[y - 1].ctrl) & 0x38u) != 0u;
        if (sx0 != sx1 || !sy_step || ctrl_changed) {
            *out_bot_start = y;
            break;
        }
    }
}

static void nes_remix_submit_sprites(int fb_w, int fb_h, int native_x0,
                                     int hud_top_end, int hud_bot_start) {
    if (!g_remix_ctx || !g_remix_plugin.submit_sprites_2d) return;
    const uint8_t *oam = cyc_render_oam();
    if (!oam) return;

    if (!g_sprite_pix_pool) {
        g_sprite_pix_pool =
            (uint32_t *)calloc(64u * NES_REMIX_MAX_SPRITE_PIXELS, sizeof(uint32_t));
        if (!g_sprite_pix_pool) return;
    }

    RrmxAbiSprite2D out_sprites[64];
    size_t out_count = 0;

    for (int slot = 0; slot < 64 && out_count < 64; ++slot) {
        const uint8_t *o = &oam[slot * 4];
        if (o[0] >= 0xEFu) continue;
        int sy = (int)o[0] + 1;
        int sx = (int)o[3];
        int line_y = sy < 240 ? sy : 239;
        uint8_t mask = cyc_render_line_mask(line_y);
        if (!(mask & 0x10u)) continue;

        bool tall = cyc_render_line_sprite16(line_y);
        uint8_t sw = 8u;
        uint8_t sh = tall ? 16u : 8u;
        int draw_x = native_x0 + sx;
        int draw_y = sy;
        if (draw_x + (int)sw <= 0 || draw_x >= fb_w || draw_y + (int)sh <= 0 || draw_y >= fb_h) {
            continue;
        }

        uint8_t attr = o[2];
        uint8_t pal = attr & 3u;
        uint8_t prio = (attr & 0x20u) ? 0u : 1u;
        bool hflip = (attr & 0x40u) != 0;
        bool vflip = (attr & 0x80u) != 0;
        uint16_t table = cyc_render_line_sprite_table(line_y);
        uint16_t tile_id = tall ? (uint16_t)(((o[1] & 1u) ? 0x100u : 0u) | (o[1] & 0xFEu))
                                : (uint16_t)((table ? 0x100u : 0u) | o[1]);

        uint32_t *dst_px = g_sprite_pix_pool + out_count * NES_REMIX_MAX_SPRITE_PIXELS;

        /* Canonical unflipped FNV-1a hash so mirrored instances share hash64. */
        uint64_t hash = 14695981039346656037ULL;
        hash ^= (uint64_t)tile_id;
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)pal;
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)sw;
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)sh;
        hash *= 1099511628211ULL;

        int opaque_count = 0;
        for (int src_y = 0; src_y < (int)sh; ++src_y) {
            int dst_y = vflip ? ((int)sh - 1 - src_y) : src_y;
            uint16_t pattern = tall
                ? (uint16_t)(((o[1] & 1u) ? 0x1000u : 0u) + (uint16_t)(o[1] & 0xFEu) * 16u +
                             (src_y >= 8 ? 16u : 0u))
                : (uint16_t)(table + (uint16_t)o[1] * 16u);
            uint8_t lo = cyc_render_chr((uint16_t)(pattern + (src_y & 7)));
            uint8_t hi = cyc_render_chr((uint16_t)(pattern + (src_y & 7) + 8));
            for (int src_x = 0; src_x < 8; ++src_x) {
                int dst_x = hflip ? (7 - src_x) : src_x;
                int bit = 7 - src_x;
                uint8_t ci = (uint8_t)(((lo >> bit) & 1u) | (((hi >> bit) & 1u) << 1));
                uint32_t argb = 0u;
                if (ci != 0u) {
                    argb = cyc_render_color(16 + (int)pal * 4 + (int)ci);
                    opaque_count++;
                }
                dst_px[(size_t)dst_y * 8u + (size_t)dst_x] = argb;
                hash ^= (uint64_t)(ci + 1u);
                hash *= 1099511628211ULL;
            }
        }
        if (opaque_count == 0) continue;

        bool is_hud = (hud_top_end > 0 && (draw_y < hud_top_end || (slot == 0 && draw_y <= hud_top_end + 4))) ||
                      (hud_bot_start < fb_h && draw_y + (int)sh > hud_bot_start);

        RrmxAbiSprite2D *sp = &out_sprites[out_count++];
        memset(sp, 0, sizeof(*sp));
        sp->struct_size = (uint32_t)sizeof(*sp);
        sp->tile_id = tile_id;
        sp->palette_id = pal;
        sp->priority = prio;
        sp->x = (int16_t)draw_x;
        sp->y = (int16_t)draw_y;
        sp->w = sw;
        sp->h = sh;
        sp->hflip = hflip;
        sp->vflip = vflip;
        sp->is_hud = is_hud;
        sp->hash64 = hash;
        sp->pixels_argb = dst_px;
    }

    g_remix_plugin.submit_sprites_2d(g_remix_ctx, out_sprites, out_count);
}

static void nes_remix_submit_layers(const uint32_t *base_argb, int fb_w, int fb_h, int native_x0,
                                    int hud_top_end, int hud_bot_start) {
    if (!g_remix_ctx || !g_remix_plugin.submit_layers_2d) return;
    if (fb_w <= 0 || fb_h <= 0 || fb_h > 240) return;
    if (!cyc_render_background(g_bg_full)) return;

    const uint8_t *bg_opaque = cyc_frame_bg_opaque();
    if (!bg_opaque) return;

    size_t n = (size_t)fb_w * (size_t)fb_h;
    memset(g_bg1_layer, 0, n * sizeof(uint32_t));
    memset(g_hud_layer, 0, n * sizeof(uint32_t));
    memset(g_obj_layer, 0, n * sizeof(uint32_t));

    /* Draw decoded OAM sprites into the transparent OBJ layer first, then
     * reconcile against the exact scanout diff (base_argb vs bg_full) so both
     * BG-matching sprite pixels and mid-frame CHR-switched sprites are exact. */
    cyc_render_sprites(g_obj_layer, fb_w, fb_h, native_x0, bg_opaque, NULL, NULL);

    bool has_hud = (hud_top_end > 0) || (hud_bot_start < fb_h);
    for (int y = 0; y < fb_h; ++y) {
        size_t nrow = (size_t)y * 256u;
        size_t frow = (size_t)y * (size_t)fb_w;
        bool in_hud_row = (y < hud_top_end) || (y >= hud_bot_start);
        for (int x = 0; x < 256; ++x) {
            int dx = native_x0 + x;
            if (dx < 0 || dx >= fb_w) continue;
            size_t ni = nrow + (size_t)x;
            size_t fi = frow + (size_t)dx;
            uint32_t nat_c = base_argb[fi];
            if (in_hud_row) {
                g_hud_layer[fi] = 0xFF000000u | (nat_c & 0x00FFFFFFu);
                g_obj_layer[fi] = 0u;
                continue;
            }
            uint32_t bg_c = g_bg_full[ni];
            if (bg_opaque[ni]) {
                g_bg1_layer[fi] = bg_c;
            }
            if (nat_c != bg_c) {
                g_obj_layer[fi] = nat_c;
            }
        }
    }

    RrmxAbiLayer2D layers[3];
    size_t layer_count = 0;
    memset(layers, 0, sizeof(layers));

    RrmxAbiLayer2D *bg1 = &layers[layer_count++];
    bg1->struct_size = (uint32_t)sizeof(*bg1);
    bg1->layer_id = 0u; /* BG1 */
    bg1->z_plane = 2u;  /* near BG */
    bg1->scroll_x = (int16_t)cyc_render_line_scroll_x(120);
    bg1->scroll_y = (int16_t)cyc_render_line_scroll_y(120);
    bg1->width = fb_w;
    bg1->height = fb_h;
    bg1->stride_pixels = (size_t)fb_w;
    bg1->pixels_argb = g_bg1_layer;

    if (has_hud) {
        RrmxAbiLayer2D *hud = &layers[layer_count++];
        hud->struct_size = (uint32_t)sizeof(*hud);
        hud->layer_id = 2u; /* BG3 / HUD */
        hud->z_plane = 4u;  /* HUD */
        hud->width = fb_w;
        hud->height = fb_h;
        hud->stride_pixels = (size_t)fb_w;
        hud->pixels_argb = g_hud_layer;
    }

    RrmxAbiLayer2D *obj = &layers[layer_count++];
    obj->struct_size = (uint32_t)sizeof(*obj);
    obj->layer_id = 4u; /* OBJ */
    obj->z_plane = 3u;  /* sprites */
    obj->width = fb_w;
    obj->height = fb_h;
    obj->stride_pixels = (size_t)fb_w;
    obj->pixels_argb = g_obj_layer;

    g_remix_plugin.submit_layers_2d(g_remix_ctx, layers, layer_count);
}

void nes_remix_init(const char *game_id, const char *display_name) {
    if (game_id && game_id[0]) {
        snprintf(g_remix_game_id, sizeof(g_remix_game_id), "%s", game_id);
    } else {
        g_remix_game_id[0] = 0;
    }
    if (display_name && display_name[0]) {
        snprintf(g_remix_display_name, sizeof(g_remix_display_name), "%s", display_name);
    } else {
        g_remix_display_name[0] = 0;
    }

    if (g_remix_ctx) return;
    if (!nes_remix_should_enable()) return;
    if (!nes_remix_load_plugin() || !g_remix_plugin.create_from_env) return;

    RrmxAbiGameplayHooks gameplay;
    memset(&gameplay, 0, sizeof(gameplay));
    gameplay.struct_size = (uint32_t)sizeof(gameplay);
    gameplay.ram_ptr = g_remix_netplay_active ? NULL : (uint8_t *)cyc_cpu_ram();
    gameplay.ram_size = g_remix_netplay_active ? 0u : 0x800u;
    gameplay.ram_read = nes_remix_ram_read;

    RrmxAbiConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = (uint32_t)sizeof(cfg);
    cfg.abi_version = RRMX_ABI_VERSION;
    cfg.mode = RRMX_ABI_MODE_2D;
    cfg.engine = "nesrecomp";
    cfg.platform = "nes";
    cfg.game_id = g_remix_game_id[0] ? g_remix_game_id : NULL;
    cfg.display_name = g_remix_display_name[0] ? g_remix_display_name : NULL;
    char resolved_cfg[1024];
    cfg.config_path = nes_remix_resolve_config(resolved_cfg, sizeof(resolved_cfg)) ? resolved_cfg : NULL;
    cfg.gameplay = &gameplay;
    cfg.allow_dev_control = false;

    g_remix_ctx = g_remix_plugin.create_from_env(&cfg);
    if (!g_remix_ctx) return;

    if (g_remix_netplay_active &&
        g_remix_plugin_size >=
            offsetof(RrmxPluginV1, set_netplay_active) + sizeof(g_remix_plugin.set_netplay_active) &&
        g_remix_plugin.set_netplay_active) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, true);
    }

    cyc_render_capture_background(true);
    g_cached_gen = 0;
    g_cached_out = NULL;
}

void nes_remix_shutdown(void) {
    if (g_remix_ctx) {
        cyc_render_capture_background(false);
        if (g_remix_plugin.destroy) {
            g_remix_plugin.destroy(g_remix_ctx);
        }
        g_remix_ctx = NULL;
    }
    if (g_remix_dl) {
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
    }
    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    g_remix_plugin_size = 0;
    g_remix_plugin_loaded = false;
    free(g_work_argb);
    free(g_bg1_layer);
    free(g_hud_layer);
    free(g_obj_layer);
    free(g_sprite_pix_pool);
    g_work_argb = NULL;
    g_bg1_layer = NULL;
    g_hud_layer = NULL;
    g_obj_layer = NULL;
    g_sprite_pix_pool = NULL;
    g_layer_cap = 0;
    g_cached_gen = 0;
    g_cached_out = NULL;
}

void nes_remix_set_netplay_active(bool active) {
    g_remix_netplay_active = active;
    if (g_remix_ctx &&
        g_remix_plugin_size >=
            offsetof(RrmxPluginV1, set_netplay_active) + sizeof(g_remix_plugin.set_netplay_active) &&
        g_remix_plugin.set_netplay_active) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, active);
    }
}

bool nes_remix_is_active(void) {
    return g_remix_ctx != NULL;
}

const uint32_t *nes_remix_present(const uint32_t *base_argb, int width, int height,
                                  uint64_t generation, int *out_width, int *out_height) {
    if (!g_remix_ctx || !base_argb || width <= 0 || height <= 0) return NULL;
    if (g_cached_gen == generation && g_cached_src_w == width && g_cached_src_h == height &&
        g_cached_out) {
        *out_width = g_cached_out_w;
        *out_height = g_cached_out_h;
        return g_cached_out;
    }

    size_t n = (size_t)width * (size_t)height;
    if (!nes_remix_ensure_buffers(n)) return NULL;

    int native_x0 = cyc_render_native_origin(width);
    int hud_top_end = 0, hud_bot_start = height;
    nes_remix_detect_hud_split(height, &hud_top_end, &hud_bot_start);

    nes_remix_submit_sprites(width, height, native_x0, hud_top_end, hud_bot_start);
    nes_remix_submit_layers(base_argb, width, height, native_x0, hud_top_end, hud_bot_start);

    memcpy(g_work_argb, base_argb, n * sizeof(uint32_t));
    if (g_remix_plugin.on_frame_argb) {
        g_remix_plugin.on_frame_argb(g_remix_ctx, g_work_argb, (size_t)width, width, height);
    }

    const uint32_t *result = g_work_argb;
    int res_w = width;
    int res_h = height;

    if (g_remix_plugin.get_hd_frame_argb) {
        const uint32_t *hd_px = NULL;
        int hd_w = 0, hd_h = 0, hd_scale = 1;
        if (g_remix_plugin.get_hd_frame_argb(g_remix_ctx, &hd_px, &hd_w, &hd_h, &hd_scale) &&
            hd_px && hd_w > 0 && hd_h > 0) {
            result = hd_px;
            res_w = hd_w;
            res_h = hd_h;
        }
    }

    g_cached_gen = generation;
    g_cached_src_w = width;
    g_cached_src_h = height;
    g_cached_out = result;
    g_cached_out_w = res_w;
    g_cached_out_h = res_h;

    *out_width = res_w;
    *out_height = res_h;
    return result;
}
