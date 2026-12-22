#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Refresh the bundled native corpus from a reviewed Dark Reader Git revision.

After fetching upstream, run python3 Meta/update-dark-reader.py CHECKOUT origin/main.
Use --check for a read-only comparison. Run the page_appearance Rust tests before
shipping. Android's JS package is versioned separately on npm.
"""

import argparse
import json
from pathlib import Path
import re
import subprocess

DEST = Path(__file__).resolve().parents[1] / 'Base/res/ladybird/dark-appearance'
FILES = ('dark-sites.config', 'detector-hints.config', 'dynamic-theme-fixes.config',
         'inversion-fixes.config', 'static-themes.config', 'color-schemes.drconf')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('checkout', type=Path)
    parser.add_argument('revision')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    def git(*arguments):
        return subprocess.check_output(['git', '-C', args.checkout, *arguments])

    commit = git('rev-parse', '--verify', '--end-of-options', args.revision + '^{commit}').decode().strip()

    def read(path):
        return git('cat-file', 'blob', f'{commit}:{path}')

    package = json.loads(read('package.json'))
    version = package['version']
    if package['name'] != 'darkreader' or not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise SystemExit('Unexpected Dark Reader package metadata')
    if read('LICENSE') != (DEST / 'LICENSE').read_bytes():
        raise SystemExit('Review changed Dark Reader license before refreshing')
    files = {name: read('src/config/' + name) for name in FILES}
    for name, data in files.items():
        if not data.strip() or b'\0' in data or len(data) > 2 * 1024 * 1024:
            raise SystemExit(f'Invalid or oversized {name}')
        data.decode('utf-8')
    if sum(map(len, files.values())) > 8 * 1024 * 1024:
        raise SystemExit('Corpus exceeds native limit')

    notice = (DEST / 'NOTICE.md').read_text(encoding='utf-8')
    notice, count = re.subn(r'(?<=copied from Dark Reader\n)\d+\.\d+\.\d+, commit `[0-9a-f]{40}`',
                            f'{version}, commit `{commit}`', notice)
    if count != 1:
        raise SystemExit('Review changed provenance notice')
    files['NOTICE.md'] = notice.encode()
    policy = DEST.parents[3] / 'Libraries/LibWebCommon/Rust/PAGE_APPEARANCE_NOTICE.txt'
    text, count = re.subn(r'(?<=copied from Dark Reader )\d+\.\d+\.\d+\n\(commit [0-9a-f]{40}\)',
                          f'{version}\n(commit {commit})', policy.read_text(encoding='utf-8'))
    if count != 1:
        raise SystemExit('Review changed policy notice')
    files[policy] = text.encode()
    changed = [name for name, data in files.items() if (DEST / name).read_bytes() != data]
    print(f'Dark Reader {version} at {commit}. Differences: {changed}')
    if args.check:
        return int(bool(changed))
    for name in changed:
        (DEST / name).write_bytes(files[name])
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
