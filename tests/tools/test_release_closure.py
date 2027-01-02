"""A release package must hold every library its programs load (CMake choice and both packagers)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import release_support  # noqa: E402

CC = shutil.which('gcc')
CMAKE = shutil.which('cmake')
QUIET = {'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}


def run(*argv, **kwargs):
    return subprocess.run([str(a) for a in argv], capture_output=True, text=True, errors='replace', **QUIET, **kwargs)


def library(folder, name, body, *needs):
    """Build one shared library that imports from the libraries in needs."""
    source = folder / (name.split('.')[0] + '.c')
    source.write_text(body)
    done = run(CC, '-shared', '-fPIC', f'-Wl,-soname,{name}', '-o', folder / name, source, *needs, cwd=folder)
    if done.returncode:
        raise AssertionError(done.stderr)


@unittest.skipUnless(CC and os.name == 'nt', 'needs MinGW gcc on Windows')
class WindowsPackage(unittest.TestCase):
    """game.exe -> first.dll -> second.dll through the real packager."""

    def package(self, root, *shipped):
        files = '@{' + ';'.join(f"'{n}'='{root / 'build' / n}'" for n in shipped) + '}'
        command = (f"& '{ROOT / 'tools/package_cycle_windows.ps1'}' -ProjectRoot '{root}' -Target Game -Title Game "
                   f"-BuildDir build -EngineRoot '{ROOT}' -SkipBuild -AdditionalFiles {files}")
        return run('powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', command)

    def test_missing_library_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            build = root / 'build'
            (build / 'assets').mkdir(parents=True)
            (build / 'assets/a.txt').write_text('a')
            imgui = root / 'recomp-ui/src/third_party/imgui'
            imgui.mkdir(parents=True)
            for notice in (root / 'recomp-ui/LICENSE', imgui / 'LICENSE.txt'):
                notice.write_text('notice')
            (build / 'CMakeCache.txt').write_text(
                f'NESRECOMP_BUILD_PROFILE:STRING=release\nCMAKE_BUILD_TYPE:STRING=Release\n'
                f'CMAKE_GENERATOR:INTERNAL=Ninja\nNESRECOMP_ROOT:PATH={ROOT.as_posix()}\n'
                f'Python3_EXECUTABLE:FILEPATH={Path(sys.executable).as_posix()}\n')
            library(build, 'second.dll', '__declspec(dllexport) int second(void){return 2;}')
            library(build, 'first.dll', 'int second(void);__declspec(dllexport) int first(void){return second();}', 'second.dll')
            library(build, 'SDL2.dll', '__declspec(dllexport) int sdl(void){return 0;}')
            (build / 'game.c').write_text('int first(void);int main(void){return first()-2;}')
            done = run(CC, '-o', build / 'Game.exe', build / 'game.c', build / 'first.dll', cwd=build)
            self.assertEqual(done.returncode, 0, done.stderr)
            archive = root / 'release/Game-windows-x64.zip'
            for shipped, missing in (((), 'first.dll'), (('first.dll',), 'second.dll')):
                done = self.package(root, *shipped)
                text = ' '.join((done.stdout + done.stderr).split())
                self.assertNotEqual(done.returncode, 0, text)
                self.assertIn(f"imports '{missing}'", text)
                self.assertFalse(archive.exists())
            done = self.package(root, 'first.dll', 'second.dll')
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            with zipfile.ZipFile(archive) as z:
                names = {n.split('/')[-1] for n in z.namelist()}
            self.assertLessEqual({'Game.exe', 'first.dll', 'second.dll', 'SDL2.dll'}, names)


@unittest.skipUnless(CC and sys.platform.startswith('linux'), 'needs gcc on Linux')
class LinuxPackage(unittest.TestCase):
    def test_missing_library_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            work, app = Path(tmp) / 'work', Path(tmp) / 'AppDir'
            work.mkdir()
            (app / 'usr/bin').mkdir(parents=True)
            (app / 'usr/lib').mkdir()
            library(work, 'libsecond.so', 'int second(void){return 2;}')
            library(work, 'libfirst.so', 'int second(void);int first(void){return second();}', 'libsecond.so')
            (work / 'game.c').write_text('int first(void);int main(void){return first()-2;}')
            done = run(CC, '-o', app / 'usr/bin/game', work / 'game.c', '-L.', '-lfirst', '-Wl,-rpath-link,.', cwd=work)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertIn('libc.so.6', release_support.needed_libraries(app / 'usr/bin/game'))
            with self.assertRaisesRegex(RuntimeError, "usr/bin/game: needs 'libfirst.so'"):
                release_support.check_libraries(app)
            shutil.copy2(work / 'libfirst.so', app / 'usr/lib')
            with self.assertRaisesRegex(RuntimeError, "usr/lib/libfirst.so: needs 'libsecond.so'"):
                release_support.check_libraries(app)
            shutil.copy2(work / 'libsecond.so', app / 'usr/lib')
            self.assertEqual(release_support.check_libraries(app), 3)


@unittest.skipUnless(CMAKE, 'needs CMake')
class SharedZlib(unittest.TestCase):
    def test_release_profile_uses_the_bundled_copy(self):
        for profile, system, expected in (('release', None, 'BUNDLED'), ('release', 'AUTO', 'BUNDLED'), ('quick', None, 'AUTO')):
            with self.subTest(profile=profile, zlib=system), tempfile.TemporaryDirectory() as build:
                extra = [f'-DRECOMP_PERSISTENCE_ZLIB={system}'] if system else []
                ninja = ['-G', 'Ninja'] if shutil.which('ninja') else []
                done = run(CMAKE, '-S', ROOT / 'tests/mod_runtime', '-B', build, *ninja,
                           f'-DNESRECOMP_BUILD_PROFILE={profile}', *extra)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                cache = (Path(build) / 'CMakeCache.txt').read_text(errors='replace')
                self.assertIn(f'RECOMP_PERSISTENCE_ZLIB:STRING={expected}\n', cache)
                if expected == 'BUNDLED':
                    self.assertNotIn('ZLIB_LIBRARY', cache)


if __name__ == '__main__':
    unittest.main(verbosity=2)
