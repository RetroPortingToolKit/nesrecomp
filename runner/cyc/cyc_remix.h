/*
 * cyc_remix.h - optional Visual Remix presentation adapter.
 *
 * Compile-time adapter for recomp-remix-api (recomp_remix_api.h). Built only
 * with NESRECOMP_ENABLE_VISUAL_REMIX (cmake/NesVisualRemix.cmake); a build
 * without it contains none of this code. See docs/VISUAL_REMIX.md.
 *
 * Presentation only, read-only inputs. The adapter is activated strictly by an
 * enabled data-only .nesmod package that names the trusted plugin
 * "nesrecomp.visual_remix" (runner/include/mod_runtime.h). There is no runtime
 * library loading, no environment variable, no config.ini key and no startup
 * probe. With no remix package enabled nothing is logged or allocated, nothing
 * observes the machine and the window's present hook is one null check.
 *
 * Every call belongs to the thread that owns the window: mods activate there
 * and pictures are presented there.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CYC_REMIX_PLUGIN_ID "nesrecomp.visual_remix"

/* Activate from a package folder (the mod plugin's callback, and tests).
 * Replaces an active remix. Fails closed with one log line. Returns the
 * RrmxStatus value; 0 is success. */
int cyc_remix_activate_package(const char *game_id, const char *display_name, const char *package_root,
                               char *error, size_t error_cap);

bool cyc_remix_active(void);

/* One finished ARGB8888 picture, width x height with no row padding. The
 * input is never modified. Returns the remixed picture and its size, or NULL
 * when inactive or when the core produced nothing, so the caller presents its
 * own picture. The result stays valid until the next call here.
 *
 * machine_picture: the caller knows no machine frame is running now and the
 * picture may be the machine's own. Only then, and only for the machine's
 * native 256x240 picture itself (cyc_frame_argb), the frame's sprites are
 * listed for the core. Any other picture is passed as a plain frame. */
const uint32_t *cyc_remix_process(const uint32_t *argb, int width, int height, bool machine_picture,
                                  int *out_width, int *out_height);

/* Build version text. With no core linked this returns `base` itself (the
 * same pointer, NULL included) and leaves `out` untouched. */
const char *cyc_remix_format_build_version(const char *base, char *out, size_t cap);

/* Destroy the remix context first, then release the adapter's buffers. */
void cyc_remix_shutdown(void);

#ifdef __cplusplus
}
#endif
