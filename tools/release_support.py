"""Common package checks and notices for NES game release recipes."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import zipfile
from build_record import cache_values, require_player_build, stage as stage_build_record


def run(argv, **kwargs):
    flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
    return subprocess.run([str(x) for x in argv], check=True, creationflags=flags, **kwargs)


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def check_files(names):
    for name in names:
        p = Path(name)
        if p.suffix.lower() in {'.nes', '.fds', '.sav', '.srm', '.cycstate', '.state', '.log', '.dmp'}:
            raise RuntimeError(f'Player or original-image data in package: {name}')
        if p.name.lower() in {'rom.cfg', 'config.ini', 'state.toml', 'keybinds.ini', 'debug.ini'}:
            raise RuntimeError(f'Player settings in package: {name}')
        if 'cd-speed' in str(name).lower() or 'fast-loading' in str(name).lower():
            raise RuntimeError(f'Forbidden release package: {name}')


def collect_licenses(stage, cache, project):
    project, stage = Path(project), Path(stage)
    engine = Path(cache['NESRECOMP_ROOT'])
    ui = Path(cache.get('NESRECOMP_RECOMP_UI') or cache.get('RECOMP_UI_ROOT') or project / 'recomp-ui')
    notices = {'NESRecomp-LICENSE.txt': engine / 'LICENSE',
               'SDL2-COPYING.txt': engine / 'runner/external/SDL2/COPYING.txt',
               'recomp-ui-LICENSE.txt': ui / 'LICENSE',
               'ImGui-LICENSE.txt': ui / 'src/third_party/imgui/LICENSE.txt'}
    if (project / 'LICENSE').is_file():
        notices['Game-LICENSE.txt'] = project / 'LICENSE'
    if cache.get('SDL2_DIR'):
        notice = Path(cache['SDL2_DIR']).parents[2] / 'share/licenses/SDL2/LICENSE.txt'
        if notice.is_file():
            notices['SDL2-COPYING.txt'] = notice
    for name in ('LatoLatin-OFL.txt', 'NotoSansSymbols2-OFL.txt', 'OpenMoji-LICENSE.txt'):
        notices[name] = engine / 'tools/release-licenses' / name
    for key, fallback, name in [('recomp_net_SOURCE_DIR', engine / 'lib/recomp-net', 'recomp-net'),
                                ('retcomm_rbengine_SOURCE_DIR', engine / 'lib/retcomm-rbengine', 'retcomm-rbengine')]:
        notices[name + '-LICENSE.txt'] = Path(cache.get(key, str(fallback))) / 'LICENSE'
    if cache.get('libjuice_SOURCE_DIR'):
        notices['libjuice-LICENSE.txt'] = Path(cache['libjuice_SOURCE_DIR']) / 'LICENSE'
    # Every shared core is compiled into every program (cmake/NesSharedRuntime.cmake),
    # so each notice is required; a missing one fails the copy below.
    for provider in ('mod', 'persistence', 'input', 'diagnostics', 'audio', 'presentation'):
        directory = Path(cache.get('NESRECOMP_SHARED_CORE_ROOT', str(engine / 'external/shared-cores')))
        notices['recomp-' + provider + '-core-LICENSE.txt'] = directory / ('recomp-' + provider + '-core') / 'LICENSE'
    dest = stage / 'licenses'
    dest.mkdir(exist_ok=True)
    for name, path in notices.items():
        if not Path(path).is_file():
            raise RuntimeError(f'Missing license: {path}')
        shutil.copy2(path, dest / name)
    return notices


# Libraries an AppImage leaves to the player's system: the AppImage project's
# excludelist, which linuxdeploy (recomp-platform-core linux/appimage.py) obeys.
SYSTEM_LIBRARIES = frozenset("""
ld-linux.so.2 ld-linux-x86-64.so.2 libanl.so.1 libBrokenLocale.so.1 libcidn.so.1 libc.so.6 libdl.so.2
libm.so.6 libmvec.so.1 libnss_compat.so.2 libnss_dns.so.2 libnss_files.so.2 libnss_hesiod.so.2
libnss_nis.so.2 libnss_nisplus.so.2 libpthread.so.0 libresolv.so.2 librt.so.1 libthread_db.so.1
libutil.so.1 libstdc++.so.6 libgcc_s.so.1 libGL.so.1 libEGL.so.1 libGLdispatch.so.0 libGLX.so.0
libOpenGL.so.0 libdrm.so.2 libglapi.so.0 libgbm.so.1 libxcb.so.1 libX11.so.6 libX11-xcb.so.1
libxcb-dri2.so.0 libxcb-dri3.so.0 libwayland-client.so.0 libasound.so.2 libjack.so.0
libpipewire-0.3.so.0 libfontconfig.so.1 libfreetype.so.6 libfribidi.so.0 libharfbuzz.so.0
libcom_err.so.2 libexpat.so.1 libgmp.so.10 libgpg-error.so.0 libICE.so.6 libSM.so.6
libusb-1.0.so.0 libuuid.so.1 libz.so.1
""".split())


def needed_libraries(path):
    """DT_NEEDED names of a little-endian ELF64 file; None for any other file."""
    data = Path(path).read_bytes()
    if data[:6] != b'\x7fELF\x02\x01':
        return None
    table, = struct.unpack_from('<Q', data, 32)
    stride, count = struct.unpack_from('<HH', data, 54)
    headers = [struct.unpack_from('<IIQQQQQQ', data, table + i * stride) for i in range(count)]
    dynamic = next(((h[2], h[5]) for h in headers if h[0] == 2), None)
    if not dynamic:
        return []
    names, strings = [], None
    for offset in range(dynamic[0], dynamic[0] + dynamic[1], 16):
        tag, value = struct.unpack_from('<qQ', data, offset)
        if tag == 0:
            break
        if tag == 1:
            names.append(value)
        elif tag == 5:
            strings = next(value - h[3] + h[2] for h in headers
                           if h[0] == 1 and h[3] <= value < h[3] + h[5])
    if names and strings is None:
        raise RuntimeError(f'Unreadable dynamic section: {path}')
    return [data[strings + n:data.index(b'\0', strings + n)].decode() for n in names]


def check_libraries(appdir):
    """Every library needed by any staged program or library is staged or part of the system."""
    appdir = Path(appdir)
    library = appdir / 'usr/lib'          # AppRun's LD_LIBRARY_PATH
    checked, problems = 0, []
    for path in sorted(p for p in appdir.rglob('*') if p.is_file()):
        needed = needed_libraries(path)
        if needed is None:
            continue
        checked += 1
        problems += [f"{path.relative_to(appdir)}: needs '{name}', which is neither staged nor part of the system"
                     for name in needed if name not in SYSTEM_LIBRARIES and not (library / name).is_file()]
    if not checked:
        raise RuntimeError(f'No program in the package: {appdir}')
    if problems:
        raise RuntimeError('Release stage is not self-contained:\n  ' + '\n  '.join(problems))
    return checked


def verify_zip(path, expected):
    """Verify safe unique paths, CRCs and exact staged bytes."""
    with zipfile.ZipFile(path) as archive:
        seen = set()
        for item in archive.infolist():
            name = item.filename
            if item.is_dir():
                continue
            if '\\' in name or name.startswith('/') or '..' in Path(name).parts or name in seen:
                raise RuntimeError(f'Unsafe or duplicate archive path: {name}')
            seen.add(name)
            if name not in expected or archive.read(item) != expected[name]:
                raise RuntimeError(f'Archive content differs from staging: {name}')
        if seen != set(expected):
            raise RuntimeError('Archive missing staged payload')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', required=True, type=Path)
    parser.add_argument('--build', required=True, type=Path)
    parser.add_argument('--project', required=True, type=Path)
    parser.add_argument('--licenses', action='store_true')
    parser.add_argument('--build-record', metavar='TARGET')
    parser.add_argument('--check-libraries', metavar='APPDIR', type=Path)
    args = parser.parse_args()
    require_player_build(cache_values(args.build))
    if args.licenses:
        collect_licenses(args.stage, cache_values(args.build), args.project)
    if args.build_record:
        stage_build_record(args.build, args.stage, args.build_record)
    if args.check_libraries:
        print(f'      {check_libraries(args.check_libraries)} programs and libraries: every needed library is present')
    check_files(p.relative_to(args.stage) for p in args.stage.rglob('*') if p.is_file())


if __name__ == '__main__':
    main()
