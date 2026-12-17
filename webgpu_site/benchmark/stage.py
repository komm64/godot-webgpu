#!/usr/bin/env python3
"""Audit exact bytes and pack/unpack only deployable relative files, with no symlinks."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED


def verify(site, private=False):
    prefix = 'globalThis.LAB = '
    js = (site / 'catalog.js').read_text(encoding='utf-8')
    check(js.startswith(prefix) and js.endswith(';\n'), 'Unexpected manifest envelope')
    lab = json.loads(js[len(prefix):-2])
    rev = lab['revision']
    check(re.fullmatch('[0-9a-f]{16}',rev), 'Bad revision')
    assets_by_engine = {
        'r1': {'index.js', 'index.wasm', 'index.side.wasm'},
        'r17': {'index.js', 'index.wasm'},
        'b54r2': {'index.js', 'index.wasm', 'translator.js'},
    }
    check(list(lab['builds']) == list(assets_by_engine), 'Unexpected build set or order')
    names = set(lab['samples'])
    check(len(names) >= 2 and all(re.fullmatch('[a-z0-9]+',i) for i in names), 'Unexpected sample set')
    check(not names.intersection({'particles2d','shaders'}), 'Known broken case in timing table')
    check(private or 'platformer2d' not in names, 'Check music rights before publishing 2D Platformer')
    allow = {'index.html', 'style.css', 'app.js','catalog.js','common.js','.nojekyll',
             'credits/godot.txt','credits/engine-notices.txt','credits/r1-license.txt','credits/r1-copyright.txt'}
    base = 'play/' + rev + '/'
    allow.update(base+i for i in ('runner.js','worker.js','catalog.js','common.js'))
    for name in ('catalog.js','common.js'):
        check((site/name).read_bytes() == (site/base/name).read_bytes(), 'Mismatched shared scripts')
    def file(asset):
        key = asset['file']
        check(re.fullmatch(r'data/[a-f0-9]{64}\.(js|pck|wasm)',key), 'Invalid key')
        content = (site / key).read_bytes()
        digest = sha256(content).hexdigest()
        check(digest == asset['sha256'] == Path(key).stem and len(content) == asset['bytes'], 'Asset hash: '+key)
        allow.add(key)
    for demo, details in lab['samples'].items():
        file(details['pck'])
        check(len(details['credits']) >= 3, 'Require upstream, MIT and attribution notes')
        for credit in details['credits']:
            check(re.fullmatch('credits/'+demo+r'-[0-9]+\.txt',credit), 'Invalid license path')
            allow.add(credit)
    for build, details in lab['builds'].items():
        check(set(details['assets']) == assets_by_engine[build], f'Unexpected runtime inventory: {build}')
        for asset in details['assets'].values():
            file(asset)
        for demo in names:
            for mode in ('cold','warm'):
                slot = base+build+'/'+demo+'/'+mode+'/'
                allow.update(slot+i for i in ['index.html','index.audio.worklet.js','index.audio.position.worklet.js'])
    actual = set()
    for path in site.rglob('*'):
        check(not path.is_symlink(), 'No symlinks allowed')
        if path.is_file():
            actual.add(path.relative_to(site).as_posix())
    check(actual == allow, 'Unexpected or missing paths: '+str(actual^allow))
    for rel in sorted(actual):
        raw = (site/rel).read_bytes()
        for value in (b'/workspace/', b'/agent_notes/', b'libfile_', b'C:\\Users\\', b'ghp_', b'github_pat_'):
            check(value not in raw, 'Disallowed private reference in '+rel)
        check(not re.search(br'-----BEGIN [A-Z ]*PRIVATE KEY-----[\r\n]+[a-zA-Z0-9+/=\r\n]{80,}',raw),
              'Unexpected key material in '+rel)
    return sorted(actual)


def check(condition, why):
    if not condition:
        raise ValueError(why)


def pack(site, archive, private=False):
    files = verify(site, private)
    with ZipFile(archive,'x',compression=ZIP_DEFLATED,compresslevel=6) as z:
        for rel in files:
            info = ZipInfo(rel, date_time=(2026,12,17,0,0,0))
            info.compress_type = ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            z.writestr(info,(site/rel).read_bytes())
    print(sha256(archive.read_bytes()).hexdigest(), archive.name)


def unpack(archive, site, expected):
    check(expected and sha256(archive.read_bytes()).hexdigest() == expected, 'Wrong archive digest')
    site.mkdir(parents=True,exist_ok=False)
    with ZipFile(archive) as z:
        check(sum(i.file_size for i in z.infolist()) <= 950_000_000, 'Site too large')
        for info in z.infolist():
            rel = info.filename
            check(re.fullmatch(r'[A-Za-z0-9_./-]+',rel)
                  and not set(rel.split('/')).intersection({'','.','..'}), 'Unsafe path')
            check((info.external_attr >> 16) & 0o170000 == 0o100000, 'Not a plain file')
            target = site/rel
            target.parent.mkdir(parents=True,exist_ok=True)
            with target.open('xb') as out:
                out.write(z.read(info))
    verify(site)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['pack','unpack'])
    parser.add_argument('site',type=Path)
    parser.add_argument('archive',type=Path)
    parser.add_argument('--expected')
    parser.add_argument('--private',action='store_true',help='Owner-only pack, rejected by the Pages unpacker')
    args = parser.parse_args()
    if args.action == 'pack':
        pack(args.site,args.archive,args.private)
    else:
        unpack(args.archive,args.site,args.expected)
