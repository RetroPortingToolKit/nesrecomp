# Visual Remix

Visual Remix is an optional presentation adapter for
[recomp-remix-api](https://github.com/RetroPortingToolKit/recomp-remix-api).
A remix changes the finished picture only. It is off by default twice over: the
adapter is not compiled unless a build asks for it, and a build that has it does
nothing until a player enables a remix package on the Mods screen.

## Building

```sh
cmake -S . -B build -DNESRECOMP_ENABLE_VISUAL_REMIX=ON
```

The option adds the adapter to every windowed cycle game that has the mod
runtime (`nesrecomp_add_cycle_game`). Headless targets are left alone.

The option needs the `external/shared-cores/recomp-remix-api` submodule. It is
not needed for any other build and is not one of the required shared cores. If
it is missing, configuring stops with the command to run:

```sh
git submodule update --init external/shared-cores/recomp-remix-api
```

A build without the option contains none of the adapter and needs no extra
checkout. With the option, one of three implementations is linked at build time:

| Setting | Linked | Effect |
| --- | --- | --- |
| (default) | `recomp-remix-api::stub` | No core. An enabled remix package prints one notice and the game runs normally. |
| `NESRECOMP_REMIX_USE_SAMPLE_CORE=ON` | `recomp-remix-api::sample_core` | Small public CPU sample, for tests. |
| `RECOMP_REMIX_CORE_DIR=<path>` | the core at that path | A separately distributed core. A wrong path stops configuring. |

Configuring prints which one was chosen, for example
`nesrecomp: Visual Remix linked: recomp-remix-api::stub`. There is no runtime
library loading, no search path, no environment variable and no `config.ini`
key.

The adapter, the stub and the sample core carry this repository's and the API
project's licenses. A core named by `RECOMP_REMIX_CORE_DIR` is separate work
with its own terms; whoever distributes a build that links one is responsible
for meeting them. This repository never contains or fetches such a core.

## Packages

A remix is a data-only `.nesmod` package ([MOD_PACKAGES.md](MOD_PACKAGES.md)):
a normal `manifest.toml` plus a `remix.json` (and its data files) at the
package root, as described in recomp-remix-api's
`docs/REMIX_PACKAGE_FORMAT.md`. The manifest names the trusted plugin
`nesrecomp.visual_remix`:

```toml
[[target]]
game_id = "my-game"
rom_crc32 = "0123abcd"

[[feature]]
id = "visual-remix"
name = "Visual Remix"
description = "Applies the visual remix pack for this game."
group = "Display"
default_enabled = false

[[plugin]]
feature = "visual-remix"
id = "nesrecomp.visual_remix"
```

The usual package rules apply unchanged: the target must match the game id and
the ROM, the archive carries no code, and an executable built without the
adapter refuses the enabled package ("The executable does not provide this
trusted plugin.") instead of ignoring it. The remix core checks the `game_id`
inside `remix.json` against the game id again and fails closed, with one log
line, on a malformed file, an unsupported version, a missing file or a path
that leaves the package.

The adapter finds its package through `nes_mod_committed_plugin_package`
(`runner/include/mod_runtime.h`), which answers only for a committed plan with
an enabled feature that names the plugin.

## What the adapter does

- With no remix package enabled: nothing is created, logged or observed. The
  hook in the window's present path (`show()` in `runner/cyc/cyc_sdl.c`) is one
  null check.
- With a package enabled: the finished picture is copied and handed to the core
  at present time, and the core's picture is shown instead. The window's own
  later steps (scaling, the post-process shader, the menu) work on it as they
  do on any picture.
- For the machine's own native 256x240 picture the adapter also lists the
  frame's sprites. They are decoded with the PPU's own rules from state the
  compositor already exposes read-only (`cyc_render.h`, `cyc_core.h`): a
  sprite's first line is OAM Y + 1, the first eight in range on a line are
  drawn, the lowest slot with a pixel owns it, and a sprite behind the
  background shows only where the background is transparent. Each listed
  sprite carries its placed pixels and the pixel-only `hash64` the package
  format keys on (computed over the unflipped tile, so both flips and every
  palette of one tile share a hash). `priority` is the hardware bit as it is
  (0 in front of the background, 1 behind). No sprite is guessed to be a HUD.
- A sprite is listed only when the picture agrees with it. A game can change
  OAM, the pattern tables, the palette or `$2000`/`$2001` in the middle of a
  frame, so every sprite is checked against the picture: each pixel the rules
  say is visible must show exactly its color. A sprite that fails the check, is
  dropped on some line by the eight-sprite limit, or crosses a change of sprite
  size, pattern table, greyscale or color emphasis stays part of the frame and
  is not listed.
- No background layer is submitted. The engine has no read-only view of the
  background under the sprites, and the one capture that could give it writes a
  save-state record, so the core gets the frame and the sprite list.
- Every other picture is passed as a plain frame with an empty list, never a
  stale one: widescreen or other non-native sizes, a picture a game changed or
  composed itself, and pictures presented while the machine is in the middle of
  a frame (frame interpolation). A game that supplies its own picture but left
  the machine's pixels as they are (Super Mario Bros. with its extras off) still
  gets the list: the pixels are compared, not where they came from.
- A remixed picture may be larger than the game's. It is drawn where the game's
  own picture would be: the window size, integer scaling and the drive bar keep
  following the game's size.
- The PPU is not changed.

## Limits and safety

- Presentation only. Nothing here writes guest memory, advances a device, or is
  saved in a state. Game logic, saves, screenshots of the game picture, frame
  hashes, replays and diagnostics see the unmodified picture.
- Netplay: a remix is never active in a match. The plugin is registered as
  local only, so an online session leaves the feature out on every peer, and
  the present hook also skips the remix while a match is running.
- With a Zapper attached the remix is skipped, because the aim is mapped
  through the native picture's size.
- Frames that an HD pack draws on the GPU are shown without the remix.
- Headless targets do not have the adapter, so headless runs are never remixed.
- If the core loses its GPU device, the adapter logs
  `[nes_remix] Visual Remix disabled after GPU device loss. Running normally.`
  once, drops the remix and keeps presenting the normal picture.
- If a build has a core linked, the build version in the diagnostics session
  note gains the core's tag (`1.2.3+<tag>`). With no core the version text is
  unchanged.

## Tests

`tests/visual_remix` is a standalone CMake project that builds with the option:

```sh
cmake -S tests/visual_remix -B build/visual-remix-tests
cmake --build build/visual-remix-tests --config Release
ctest --test-dir build/visual-remix-tests -C Release --output-on-failure
```

- `visual_remix_capture`: a recording core and the real machine running a
  synthetic NROM image. Sprite list against the PPU's own picture (flips,
  8x16, both priorities, the eight-sprite limit, the left-column clip, a
  palette changed after the frame), the same list for an unchanged copy of the
  picture and none for a changed one or another size, a failed frame
  on a live backend, device loss and that the input picture is never written.
  Built with an address sanitizer it also checks that the core is shut down
  before the buffer it borrowed is freed.
- `visual_remix_stub`: the default link. Notice path and untouched version text.
- `visual_remix_sample`: the public sample core, malformed, missing and
  mismatched packages.
- `visual_remix_mods`: the whole route through the real mod runtime: nothing
  without a package, nothing while the feature is off, activation when it is
  enabled, and left out of an online session.
- `visual_remix_refused`: the same runtime built without the adapter refuses an
  enabled remix package.
- `visual_remix_core`: the adapter test against `RECOMP_REMIX_CORE_DIR` when one
  is given.

The window itself is tested by `cyc_remix_window` in `runner/cyc`'s own tests,
when that build has mods, the option above and
`NESRECOMP_REMIX_USE_SAMPLE_CORE=ON`: a remixed picture twice the game's size
lands on exactly the window pixels of the unremixed one.
