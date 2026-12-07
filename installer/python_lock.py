#!/usr/bin/env python3
"""Writes installer/python_lock.json: the installer's own Python and its packages, pinned.

    python3 installer/python_lock.py

Python: python-build-standalone (Astral), a relocatable CPython the installer unpacks into its work folder, one
archive per system with its SHA-256 (from the release's SHA256SUMS). Packages: one version each, with the SHA-256 of
every wheel PyPI has for it (pip --require-hashes --only-binary :all: then takes only those files). capstone
translates the game's code; numpy and pillow convert an HD texture pack. Run again to move to newer versions, then
build and test the installer.
"""
import json
import os
import urllib.request

PY_RELEASE, PY_VERSION = '20260929', '3.14.7'
TRIPLES = {'win-x64': 'x86_64-pc-windows-msvc', 'osx-arm64': 'aarch64-apple-darwin', 'osx-x64': 'x86_64-apple-darwin',
           'linux-x64': 'x86_64-unknown-linux-gnu', 'linux-arm64': 'aarch64-unknown-linux-gnu'}
PACKAGES = {'capstone': '5.0.3', 'numpy': '2.5.5', 'pillow': '13.0.0'}


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'SM3DL-nx python_lock'}), timeout=120) as r:
        return r.read()


def main():
    sums = {}
    base = 'https://github.com/astral-sh/python-build-standalone/releases/download/%s/' % PY_RELEASE
    for line in get(base + 'SHA256SUMS').decode().splitlines():
        h, name = line.split()
        sums[name.lstrip('*')] = h
    python = {}
    for plat, triple in TRIPLES.items():
        name = 'cpython-%s+%s-%s-install_only.tar.gz' % (PY_VERSION, PY_RELEASE, triple)
        python[plat] = {'url': base + name.replace('+', '%2B'), 'sha256': sums[name]}
    packages = {}
    for pkg, ver in PACKAGES.items():
        d = json.loads(get('https://pypi.org/pypi/%s/%s/json' % (pkg, ver)))
        packages[pkg] = {'version': ver, 'sha256': sorted(f['digests']['sha256'] for f in d['urls']
                                                           if f['packagetype'] == 'bdist_wheel')}
    out = {'comment': 'written by installer/python_lock.py: do not edit', 'python_version': PY_VERSION,
           'python': python, 'packages': packages}
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'python_lock.json')
    json.dump(out, open(path, 'w'), indent=1)
    print('%s: Python %s for %d systems, %s' % (path, PY_VERSION, len(python),
                                                ', '.join('%s %s (%d wheels)' % (k, v['version'], len(v['sha256']))
                                                          for k, v in packages.items())))


if __name__ == '__main__':
    main()
