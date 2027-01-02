"""The generated package manifests have the same bytes on every system.

Online play compares the bytes of each package (mod_runtime.cpp, content_digest),
so a CRLF manifest from a Windows build would not match the LF one of a Linux build.
"""
import hashlib
from pathlib import Path
import sys
import tomllib

EXPECTED = {'nesrecomp.developer.replay', 'nesrecomp.interpolation', 'nesrecomp.slowdown',
            'nesrecomp.twitch-chat', 'nesrecomp.widescreen'}

packages = Path(sys.argv[1])
found = {}
for path in sorted(packages.glob('*/1.0.0/manifest.toml')):
    data = path.read_bytes()
    name = path.parts[-3]
    assert b'\r' not in data, f'{name}: CR in the manifest'
    found[name] = tomllib.loads(data.decode('utf-8'))
    assert found[name]['id'] == name
    print(hashlib.sha256(data).hexdigest(), name)
assert set(found) == EXPECTED, sorted(found)
assert len(found['nesrecomp.developer.replay']['target']) == 2
assert found['nesrecomp.widescreen']['option'][-1]['label'] == 'One; two'
