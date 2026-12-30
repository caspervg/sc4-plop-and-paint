"""Writes the SPDX 2.3 SBOM of one SC4 Plop and Paint binary.

A scanner finds nothing in the binaries, since their libraries are compiled in. This reads the vcpkg
packages installed for the triplet and the vendored submodules instead.

    python tools/make-sbom.py --target <dll|cache-builder> --triplet <triplet> --version <tag> --output <file>
"""
import argparse
import json
import os
import re
import subprocess
from datetime import datetime, timezone
from pathlib import Path

REPO = 'https://github.com/caspervg/sc4-plop-and-paint'

TARGETS = {
    'dll': ('SC4PlopAndPaint.dll', 'LIBRARY',
            ['gzcom-dll', 'sc4-render-services', 'mINI', 'DBPFKit', 'sc4-more-building-styles']),
    'cache-builder': ('SC4PlopAndPaintCacheBuilder', 'APPLICATION', ['DBPFKit', 'sc4-properties']),
}


def git(*args):
    return subprocess.run(['git', *args], check=True, capture_output=True, text=True).stdout.strip()


def package(name, version, location='NOASSERTION'):
    return {
        'SPDXID': 'SPDXRef-Package-' + re.sub(r'[^A-Za-z0-9.-]', '-', name),
        'name': name,
        'versionInfo': version,
        'downloadLocation': location,
        'filesAnalyzed': False,
        'licenseConcluded': 'NOASSERTION',
        'licenseDeclared': 'NOASSERTION',
        'copyrightText': 'NOASSERTION',
    }


def submodule(name):
    path = f'vendor/{name}'
    # ls-tree works also when the submodule is not checked out.
    commit = git('ls-tree', 'HEAD', path).split()[2]
    urls = dict(line.split(' ', 1) for line in
                git('config', '-f', '.gitmodules', '--get-regexp', r'\.(path|url)$').splitlines())
    key = next(k for k, v in urls.items() if k.endswith('.path') and v == path)
    return package(name, commit, f'git+{urls[key.removesuffix(".path") + ".url"]}@{commit}')


def vcpkg_packages(installed, triplet):
    # ponytail: every port of the triplet, also those only the other targets link.
    found = []
    for listing in sorted((installed / 'vcpkg' / 'info').glob(f'*_{triplet}.list')):
        name, version, _ = listing.stem.split('_', 2)
        if not name.startswith('vcpkg-'):
            found.append(package(name, version))
    if not found:
        raise SystemExit(f'No vcpkg packages for {triplet} in {installed}')
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--target', required=True, choices=TARGETS)
    parser.add_argument('--triplet', required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--vcpkg-installed', type=Path, default=Path('vcpkg_installed'))
    args = parser.parse_args()

    file_name, purpose, submodules = TARGETS[args.target]
    commit = git('rev-parse', 'HEAD')
    epoch = int(os.environ.get('SOURCE_DATE_EPOCH') or git('show', '-s', '--format=%ct'))

    root = package(file_name, args.version.removeprefix('v'), f'git+{REPO}@{commit}')
    root['packageFileName'] = file_name
    root['primaryPackagePurpose'] = purpose
    contained = [submodule(name) for name in submodules] + vcpkg_packages(args.vcpkg_installed, args.triplet)

    relationships = [{'spdxElementId': 'SPDXRef-DOCUMENT', 'relationshipType': 'DESCRIBES',
                      'relatedSpdxElement': root['SPDXID']}]
    relationships += [{'spdxElementId': root['SPDXID'], 'relationshipType': 'CONTAINS',
                       'relatedSpdxElement': p['SPDXID']} for p in contained]

    doc = {
        'spdxVersion': 'SPDX-2.3',
        'dataLicense': 'CC0-1.0',
        'SPDXID': 'SPDXRef-DOCUMENT',
        'name': f'{file_name}-{args.version}',
        'documentNamespace': f'{REPO}/spdx/{args.target}-{args.version}-{commit}',
        'creationInfo': {'created': datetime.fromtimestamp(epoch, timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
                         'creators': ['Tool: sc4-plop-and-paint tools/make-sbom.py']},
        'packages': [root, *contained],
        'relationships': relationships,
    }
    args.output.write_text(json.dumps(doc, indent=2) + '\n', encoding='utf-8')
    print(f'{args.output}: {len(contained)} contained packages')


if __name__ == '__main__':
    main()
