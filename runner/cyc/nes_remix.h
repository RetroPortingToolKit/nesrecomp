/* SPDX-License-Identifier: MIT
 * Optional dynamic 2D visual remix plugin adapter for nesrecomp.
 * Zero compile-time dependency on any remix implementation; when inactive,
 * every hook reduces to a single null check.
 */
#ifndef NESRECOMP_NES_REMIX_H
#define NESRECOMP_NES_REMIX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nes_remix_init(const char *game_id, const char *display_name);
void nes_remix_shutdown(void);
void nes_remix_set_netplay_active(bool active);
bool nes_remix_is_active(void);

/* Present a frame through the active 2D remix plugin, if any.
 * Returns a pointer to the remixed ARGB8888 buffer (1x or HD scaled) and
 * writes its dimensions to out_width / out_height, or returns NULL when
 * inactive or when the plugin has no active overrides. */
const uint32_t *nes_remix_present(const uint32_t *base_argb, int width, int height,
                                  uint64_t generation, int *out_width, int *out_height);

#ifdef __cplusplus
}
#endif

#endif /* NESRECOMP_NES_REMIX_H */
