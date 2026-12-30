#!/usr/bin/env python3
"""A remixed picture larger than the game's keeps the game's place in the window.

Runs the real window built with mods and the public sample remix core
(cyc_window_mods) twice, with one data-only package switched off and on, and
reads back what the window presented. The sample core returns twice the size
with half the green. The window keeps its size and every presented pixel is the
unremixed one with half the green, at whole-number and at fractional scaling.
"""
import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def package(app, crc, enabled):
    root = app / 'mods/packages/example.remix/1.0.0'
    root.mkdir(parents=True)
    (root / 'manifest.toml').write_text(
        'format_version = 1\nid = "example.remix"\nversion = "1.0.0"\nname = "Example Remix"\n'
        'author = "nesrecomp"\ndescription = "Data-only Visual Remix package."\nlicense = "MIT"\n'
        'resolver = "declarative"\nsave_compatibility = "stock"\n\n'
        f'[[target]]\ngame_id = "cyc-replay-test"\nrom_crc32 = "{crc}"\n\n'
        '[[feature]]\nid = "visual-remix"\nname = "Visual Remix"\ndescription = "Example."\n'
        f'group = "Display"\ndefault_enabled = {str(enabled).lower()}\n\n'
        '[[plugin]]\nfeature = "visual-remix"\nid = "nesrecomp.visual_remix"\n', newline='\n')
    (root / 'remix.json').write_text(json.dumps({
        'schema_version': 1, 'name': 'Example', 'game_id': 'cyc-replay-test',
        'overrides': [{'target_path': 'world/atmosphere', 'hd_scale': 2,
                       'gain_r': 1.0, 'gain_g': 0.5, 'gain_b': 1.0}]}), newline='\n')


def present(replay, png, exe, out, integer, enabled):
    app = out / f'integer{integer}-{"on" if enabled else "off"}'
    shutil.rmtree(app, ignore_errors=True)
    app.mkdir(parents=True)
    shutil.copy2(exe, app / exe.name)
    shutil.copytree(exe.parent / 'mods', app / 'mods', ignore=shutil.ignore_patterns('state.toml'))
    replay_manifest = next((app / 'mods/packages').glob('nesrecomp.developer.replay/*/manifest.toml')).read_text()
    package(app, re.search(r'rom_crc32 = "([0-9a-f]+)"', replay_manifest).group(1), enabled)
    replay.make_nes_rom(app / 'rom.nes')
    (app / 'config.ini').write_text(f'[Display]\nWindowScale = 3\nIntegerScale = {integer}\n', newline='\n')
    env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy', NESRECOMP_NO_LAUNCHER='1')
    run = subprocess.run([str(app / exe.name), str(app / 'rom.nes'), '--config', str(app / 'config.ini'),
                          '--hidden', '--present-out', str(app / 'p.png'), '--present-every', '30',
                          '--exit-after', '31'], cwd=app, env=env, capture_output=True, text=True,
                         errors='replace', timeout=60)
    shots = sorted(app.glob('p_*.png'))
    assert run.returncode == 0 and shots, (run.returncode, run.stdout[-2000:], run.stderr[-2000:])
    return png(shots[-1])


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--window-mods', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    replay, shots = load('test_cyc_replay'), load('test_cyc_mmc5_public')
    out, exe = args.out.resolve(), args.window_mods.resolve()
    for integer in (1, 0):
        off = present(replay, shots.png, exe, out, integer, False)
        on = present(replay, shots.png, exe, out, integer, True)
        w, h = len(off[0]), len(off)
        assert (w, h) == (len(on[0]), len(on)), 'the window changed size'
        assert any(max(p) > 16 for row in off for p in row), 'the test picture is blank'
        wrong = sum(abs(b[0] - a[0]) > 1 or abs(b[1] - a[1] / 2) > 1 or abs(b[2] - a[2]) > 1
                    for ra, rb in zip(off, on) for a, b in zip(ra, rb))
        assert wrong == 0, f'integer={integer}: {wrong} of {w * h} presented pixels moved or lost the remix'
        print(f'integer={integer}: {w}x{h}, every presented pixel remixed in place')
    return 0


if __name__ == '__main__':
    sys.exit(main())
