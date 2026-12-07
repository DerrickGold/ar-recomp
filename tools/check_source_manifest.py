#!/usr/bin/env python3
"""Check the source lists for shipped builds and the retail US core.

The Builder reads snesbuild.ini, and constrained ports use the stock core
source list. This check validates both lists without a ROM or generated code.

  * every source file and include directory in a source list must exist,
  * no source may be listed twice (it would compile and link twice), and
  * every authored C source under src/ must belong to a build. src/gen is
    generated and discovered separately.

Lines are read the way snesbuild's manifest loader reads them: trimmed, with
blank lines and lines starting with '#' or ';' ignored.
"""

import argparse
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
GENERATED_DIRS = ('src/gen', 'src/generated')


def read_manifest(path):
    entries = {'source': [], 'include': []}
    for number, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith(('#', ';')):
            continue
        key, separator, value = line.partition('=')
        key, value = key.strip(), value.strip()
        if separator and key in entries and value:
            entries[key].append((number, value))
    return entries


def authored_sources(root):
    sources = set()
    for path in (root / 'src').rglob('*.c'):
        relative = path.relative_to(root).as_posix()
        if not relative.startswith(tuple(d + '/' for d in GENERATED_DIRS)):
            sources.add(relative)
    return sources


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', type=Path, default=ROOT,
                        help='project root holding snesbuild.ini')
    args = parser.parse_args()
    root = args.root.resolve()
    manifest = root / 'snesbuild.ini'
    if not manifest.is_file():
        sys.exit(f'check_source_manifest: {manifest} is missing')

    entries = {'source': [], 'include': []}
    problems = []
    # Shared helpers may be compiled once into each isolated link unit.
    # Reject duplicates within a manifest, not across the host and modules.
    inputs = [manifest, *sorted((root / 'recomp').glob('*/module.ini'))]
    sources_by_manifest = [(path, read_manifest(path)) for path in inputs]
    if not any(local['source'] for _, local in sources_by_manifest):
        problems.append('snesbuild.ini declares no `source =` entries')
    stock_manifest = root / 'cmake/StockUsCoreSources.txt'
    if stock_manifest.is_file():
        stock_sources = [
            (number, line) for number, line in
            enumerate(stock_manifest.read_text().splitlines(), 1)
            if line.startswith('src/')
        ]
        if not stock_sources:
            problems.append(f'{stock_manifest.relative_to(root)} declares no sources')
        sources_by_manifest.append((stock_manifest, {'source': stock_sources}))
    for path, local in sources_by_manifest:
        seen = {}
        for number, value in local['source']:
            label = f'{path.relative_to(root)}:{number}'
            if not (root / value).is_file():
                problems.append(f'{label}: source {value} does not exist')
            if value in seen:
                problems.append(f'{label}: source {value} is already listed on line {seen[value]}')
            seen.setdefault(value, number)
        for key, values in local.items():
            entries[key].extend(values)
    for number, value in entries['include']:
        if not (root / value).is_dir():
            problems.append(f'snesbuild.ini:{number}: include {value} is not a directory')
    listed = {value for _, value in entries['source']}
    for source in sorted(authored_sources(root) - listed):
        problems.append(f'{source} is missing from the build source lists')

    if problems:
        print('Source manifest check failed:', file=sys.stderr)
        for problem in problems:
            print(f'  {problem}', file=sys.stderr)
        sys.exit(1)
    print(f'Source manifest: {len(listed)} sources and '
          f'{len(entries["include"])} include directories present; '
          'every authored src/ source is listed')


if __name__ == '__main__':
    main()
