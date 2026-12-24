#!/usr/bin/env python3
"""Assemble a self-contained, relocatable Pages artifact. No network or publication."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from shutil import copyfile
from subprocess import check_output
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
EARLY_SHA = '08389da5f8bdd74d9fa99ed1836bb38c425537ae82e079e1caaa9291141bc02e'
EARLY_NOTICE_SHAS = {
    'LICENSE.txt': 'b0435e3b3e4e55238f05f4b306f30524a1b2e20147810d436eaa554fa6855c80',
    'COPYRIGHT.txt': 'c2e1bf7250602d3f60d38daebbc0277817875a1c4e20453534573fcf66944ef2',
}
RELEASE_SHA = 'a671fbf483bac8d7eb6c7d8907ceff0aa58f9ef0bb72dc2f8a04d3be951d99c4'
CANDIDATE_SHA = '24317a1b0cdf71dd51962453d3204da7609b05cdd26efe0442cf761c10cd6ccd'
DEMO_REF = 'b761b4cd5718a7118f2c95eb55f181d0a5f004f1'
BUILDS = {
    'r1': {'name': '.1', 'ref': 'f36831cff77e531dbdcb2fa36038e416443a017f',
           'kind': 'early komm64 release', 'variant': 'single-threaded · dlink',
           'tag': 'v4.7.2-webgpu.1'},
    'r17': {'name': '.17', 'ref': '254ee83f69dcc26d5614478a10261a34c16d09bb', 'kind': 'release commit', 'variant': 'single-threaded', 'tag': 'v4.7.2-webgpu.17'},
    'b54r2': {'name': 'B54r2', 'ref': 'f64ea3c09d6406d603aabd4e64b034fc85ad8391', 'kind': 'candidate tree', 'variant': 'single-threaded'},
}
# Only projects intentionally selected by the pack author are included.
DEMOS = {
    'platformer3d': ('3D Platformer', '3d/platformer', 'Terrain, character lighting and shadows'),
    'platformer2d': ('2D Platformer', '2d/platformer', 'Parallax, tilemaps and movement'),
    'dodge': ('Dodge the Creeps', '2d/dodge_the_creeps', 'Sprite animation, input and UI'),
    'shaders': ('Screen-space Shaders', '2d/screen_space_shaders', 'Screen textures and shader effects'),
    'particles2d': ('2D Particles', '2d/particles', 'Canvas particles and blending'),
    'lights2d': ('2D Lights & Shadows', '2d/lights_and_shadows', 'Canvas lights and occlusion'),
    'gallery': ('Control Gallery', 'gui/control_gallery', 'Controls, text and layout'),
    'squash': ('Squash the Creeps', '3d/squash_the_creeps', 'Character movement and animation'),
    'lights3d': ('3D Lights & Shadows', '3d/lights_and_shadows', 'Light types and shadow maps'),
    'particles3d': ('3D Particles', '3d/particles', 'Billboards, simulation and depth'),
    'materials': ('Material Testers', '3d/material_testers', 'Material and lighting comparisons'),
}


def digest(raw):
    return sha256(raw).hexdigest()


def check(path, expected):
    if digest(path.read_bytes()) != expected:
        raise ValueError(f'{path.name}: wrong input archive, expected SHA-256 {expected}')


def assemble(early, early_notices, release, candidate, demos, output):
    check(early, EARLY_SHA)
    check(release, RELEASE_SHA)
    check(candidate, CANDIDATE_SHA)
    if output.exists() and any(output.iterdir()):
        raise ValueError('Use an empty output folder.')
    output.mkdir(parents=True, exist_ok=True)
    data = output / 'data'
    data.mkdir()
    credits = output / 'credits'
    credits.mkdir()
    copyfile(HERE.parents[1] / 'LICENSE.txt', credits / 'godot.txt')
    repo = HERE.parents[1]
    # .17 contains libraries that the current driver and COPYRIGHT.txt no longer have.
    release_copyright = check_output(['git', 'show', BUILDS['r17']['ref'] + ':COPYRIGHT.txt'], cwd=repo)
    notices = [repo/'thirdparty/re-spirv/LICENSE',
               repo/'thirdparty/spirv-cross-wgsl/LICENSE',
               *sorted((repo/'thirdparty/spirv-cross-wgsl/LICENSES').glob('*.txt'))]
    (credits/'engine-notices.txt').write_bytes(
        b'Godot WebGPU engines: .1, .17 and experimental B54r2.\n'
        b'SPIRV-Cross WGSL, Copyright 2026 Ludicon LLC. Apache-2.0 OR MIT.\n'
        b'SPIRV-Cross, Copyright 2015-2021 Arm Limited. Apache-2.0 OR MIT.\n'
        b'Godot engine notices and license terms follow.\n\n' + b'\n\n'.join(
        [b'COPYRIGHT.txt\n' + release_copyright]
        + [str(path.relative_to(repo)).encode() + b'\n' + path.read_bytes() for path in notices]))
    for name, expected in EARLY_NOTICE_SHAS.items():
        notice = early_notices / name
        check(notice, expected)
        copyfile(notice, credits / f'r1-{name.lower()}')
    catalog = {'builds': {}, 'samples': {}, 'demoRef': DEMO_REF}

    def asset(blob, suffix):
        sha = digest(blob)
        filename = sha + suffix
        (data / filename).write_bytes(blob)
        return {'file': 'data/' + filename, 'bytes': len(blob), 'sha256': sha}

    # Never copy an archive wholesale: private notes, old translators and build logs stay out.
    worklets = {}
    archives = {'r1': early, 'r17': release, 'b54r2': candidate}
    for key, metadata in BUILDS.items():
        archive = archives[key]
        with ZipFile(archive) as z:
            def get(name):
                return z.read('runtime/b54r2/' + name if key == 'b54r2' else 'godot' + name[5:])
            extra = {'r1': ['index.side.wasm'], 'r17': [], 'b54r2': ['translator.js']}
            runtime = {name: asset(get(name), Path(name).suffix)
                       for name in ['index.js', 'index.wasm', *extra[key]]}
            worklets[key] = {name: get(name) for name in ['index.audio.worklet.js', 'index.audio.position.worklet.js']}
            catalog['builds'][key] = {**metadata, 'assets': runtime}

    for id_, (name, source, description) in DEMOS.items():
        # B54r2 emits a scene marker despite GPU particle and BC1 sampling failures.
        # Also withhold 2D Platformer pending review of music redistribution rights.
        if id_ not in {'platformer3d','dodge','gallery','squash'}:
            continue
        directory = demos / id_
        pck = directory / 'index.pck'
        if not pck.is_file():
            continue
        raw = pck.read_bytes()
        if raw[:4] != b'GDPC':
            raise ValueError(f'{pck}: not a standalone PCK')
        meta = json.loads((directory / 'config.json').read_text(encoding='utf-8'))
        facts = meta['pck']
        if (meta['sourceDir'] != source or meta['id'] != id_ or meta['sourceCommit'] != DEMO_REF
                or meta['renderer'] != 'mobile' or meta['driver'] != 'webgpu' or facts['shaderBaked']
                or facts['sha256'] != digest(raw) or facts['size'] != len(raw)
                or 'bench_post_draw.gdc' not in facts['benchMarker']):
            raise ValueError(f'{id_}: source, marker or pinned pack mismatch')
        license_files = [p for p in directory.iterdir() if p.is_file() and p.name.upper().startswith(('LICENSE', 'CREDITS', 'NOTICE'))]
        if not license_files:
            raise ValueError(f'{id_}: missing demo license')
        license_links = []
        for i, path in enumerate(sorted(license_files)):
            dest = credits / f'{id_}-{i}.txt'
            copyfile(path, dest)
            license_links.append('credits/' + dest.name)
        catalog['samples'][id_] = {'title': name, 'source': source, 'description': description,
                                   'pck': asset(raw, '.pck'), 'credits': license_links, 'controls': meta['controls']}
    if len(catalog['samples']) != 4:
        raise ValueError('Expected all four approved demo packs.')
    unknown = [p.parent.name for p in demos.glob('*/index.pck') if p.parent.name not in DEMOS]
    if unknown:
        raise ValueError(f'Unknown samples: {unknown}')

    ui = HERE / 'ui'
    seed = json.dumps(catalog, sort_keys=True).encode()
    for path in sorted(ui.glob('*')):
        if path.is_file():
            seed += path.read_bytes()
    rev = digest(seed)[:16]
    catalog['revision'] = rev
    serialized = json.dumps(catalog, separators=(',', ':'))
    play = output / 'play' / rev
    play.mkdir(parents=True)
    for name in ['index.html', 'app.js', 'style.css', 'common.js']:
        copyfile(ui / name, output / name)
    (output / 'catalog.js').write_text('globalThis.LAB = ' + serialized + ';\n', encoding='utf-8')
    for name in ['catalog.js', 'common.js']:
        copyfile(output / name, play / name)
    for name in ['worker.js', 'runner.js']:
        copyfile(ui / name, play / name)
    # Real audio worklets are also served directly when AudioWorklet bypasses a SW.
    for build in catalog['builds']:
        for demo in catalog['samples']:
            for mode in ('cold', 'warm'):
                folder = play / build / demo / mode
                folder.mkdir(parents=True)
                copyfile(ui / 'player.html', folder / 'index.html')
                for name, raw in worklets[build].items():
                    (folder / name).write_bytes(raw)
    (output / '.nojekyll').touch()
    used = sum(p.stat().st_size for p in output.rglob('*') if p.is_file())
    if used > 950_000_000:
        raise ValueError('Site bundle exceeds 950 MB lab budget.')
    print(f'{rev}: {len(catalog["samples"])} shared PCKs, {len(BUILDS)} engines, {used:,} bytes')
    return catalog


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    for key in ('early', 'release', 'candidate', 'demos', 'output'):
        p.add_argument('--' + key, type=Path, required=True)
    p.add_argument('--early-notices', type=Path, required=True)
    assemble(**vars(p.parse_args()))
