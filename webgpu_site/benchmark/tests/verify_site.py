#!/usr/bin/env python3
"""Verify the packed release against the reviewed launcher sources and all launch entry points."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from stage import check, verify  # noqa: E402

ui = Path(__file__).resolve().parents[1] / 'ui'
site = Path(sys.argv[1])
verified = verify(site)
catalog = json.loads((site/'catalog.js').read_text(encoding='utf-8')[len('globalThis.LAB = '):-2])
play = site/'play'/catalog['revision']
for name in ['index.html','style.css','common.js','app.js']:
    check((site/name).read_bytes() == (ui/name).read_bytes(), f'Stale UI: {name}')
for name in ['worker.js','runner.js','common.js']:
    check((play/name).read_bytes() == (ui/name).read_bytes(), f'Stale worker/player: {name}')
expected = {'gallery','platformer3d','squash','dodge'}
check(set(catalog['samples']) == expected, 'Only approved shared samples may ship')
for arm in catalog['builds']:
    for demo in expected:
        for mode in ('warm','cold'):
            page = play/arm/demo/mode/'index.html'
            check(page.read_bytes() == (ui/'player.html').read_bytes(), 'Inconsistent player shell')
            check((page.parent/'../../../runner.js').resolve() == (play/'runner.js').resolve(), 'Bad player path')
n = len(catalog['builds'])
print(f'{len(verified)} allowed files, {len(expected)} shared demos, {n} engines, {len(expected) * n * 2} valid entry points')
