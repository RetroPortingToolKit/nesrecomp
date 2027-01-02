"""A release package must hold every library its programs load (CMake choice and the Windows packager)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]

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
                self.assertIn(f'needs {missing}', text)
                self.assertFalse(archive.exists())
            done = self.package(root, 'first.dll', 'second.dll')
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            with zipfile.ZipFile(archive) as z:
                names = {n.split('/')[-1] for n in z.namelist()}
            self.assertLessEqual({'Game.exe', 'first.dll', 'second.dll', 'SDL2.dll'}, names)


@unittest.skipUnless(CMAKE, 'needs CMake')
class SharedZlib(unittest.TestCase):
    def test_the_bundled_copy_is_the_default(self):
        for profile in ('release', 'quick'):
            with self.subTest(profile=profile), tempfile.TemporaryDirectory() as build:
                ninja = ['-G', 'Ninja'] if shutil.which('ninja') else []
                done = run(CMAKE, '-S', ROOT / 'tests/mod_runtime', '-B', build, *ninja,
                           f'-DNESRECOMP_BUILD_PROFILE={profile}')
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                cache = (Path(build) / 'CMakeCache.txt').read_text(errors='replace')
                self.assertIn('RECOMP_PERSISTENCE_ZLIB:STRING=BUNDLED\n', cache)
                self.assertNotIn('ZLIB_LIBRARY', cache)


if __name__ == '__main__':
    unittest.main(verbosity=2)
