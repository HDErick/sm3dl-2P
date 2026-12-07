#!/usr/bin/env python3
"""SM3DL-nx: the pinned Switch tools, downloaded from devkitPro's own package server and unpacked into a folder.

    python3 tools/toolchain/fetch.py <dest> [--platform win-x64|osx-arm64|osx-x64|linux-x64|linux-arm64]

Gets exactly the packages in lock.json (devkitA64's gcc and binutils, newlib, libnx, deko3d, the libraries the port
links, switch-tools and uam) for this computer, checks each against its SHA-256, and unpacks them into
<dest>/devkitpro, the folder to give as DEVKITPRO. Nothing is installed in the system and nothing outside <dest> is
touched; a devkitPro already on the computer is not used or changed. The packages are kept in <dest>/cache, so a
second run is quick and offline. Every build made with them is the same as the release's.

The same approach as SwitchWakerHD's pinned toolchain (centollOS/SwitchWakerHD, tools/toolchain): the server is
asked the way devkitPro's package manager asks it. Standard library only; the .zst packages need Python 3.14
(compression.zstd), or the zstandard module, or the zstd program.
"""
import hashlib
import io
import json
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
AGENT = 'pacman/6.1.0 (SM3DL-nx pinned toolchain) libalpm/15.0.0'
SKIP = ('.PKGINFO', '.MTREE', '.BUILDINFO', '.INSTALL', '.CHANGELOG')


def this_platform():
    m = platform.machine().lower()
    arm = m in ('arm64', 'aarch64')
    if sys.platform == 'win32':
        return 'win-x64'
    if sys.platform == 'darwin':
        return 'osx-arm64' if arm else 'osx-x64'
    return 'linux-arm64' if arm else 'linux-x64'


def say(msg):
    print(msg, flush=True)


def download(url, tries=5):
    last = None
    for i in range(tries):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': AGENT}), timeout=120) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code == 404:
                sys.exit('fetch: %s is no longer on devkitPro\'s server (404): this release\'s lock is out of date' % url)
            last = e
        except (urllib.error.URLError, TimeoutError, ConnectionError) as e:
            last = e
        time.sleep(5 * (i + 1))
    if isinstance(last, urllib.error.HTTPError) and last.code == 403:
        sys.exit('fetch: devkitPro\'s server refused the download (403): it blocks some connections while fending off '
                 'bots. Try again later or from another network (a phone\'s hotspot); what was downloaded is kept.')
    sys.exit('fetch: %s: %s' % (url, last))


def zstd_decompress(data):
    try:
        from compression import zstd   # Python 3.14
        return zstd.decompress(data)
    except ImportError:
        pass
    try:
        import zstandard
        return zstandard.ZstdDecompressor().decompressobj().decompress(data)
    except ImportError:
        pass
    exe = shutil.which('zstd')
    if exe:
        return subprocess.run([exe, '-dc'], input=data, stdout=subprocess.PIPE, check=True).stdout
    sys.exit('fetch: .zst packages need Python 3.14, or: %s -m pip install zstandard' % sys.executable)


def open_package(name, data):
    if name.endswith('.zst'):
        return tarfile.open(fileobj=io.BytesIO(zstd_decompress(data)), mode='r:')
    return tarfile.open(fileobj=io.BytesIO(data), mode='r:*')


def unpack(name, data, root):
    """the package's opt/devkitpro/... into root (nothing outside it)"""
    links = []
    with open_package(name, data) as t:
        for m in t.getmembers():
            if os.path.basename(m.name) in SKIP and '/' not in m.name.strip('./'):
                continue
            rel = m.name.lstrip('./')
            if not rel.startswith('opt/devkitpro/'):
                continue
            rel = rel[len('opt/devkitpro/'):]
            if not rel or '..' in rel.split('/'):
                continue
            dest = os.path.join(root, *rel.split('/'))
            if m.isdir():
                os.makedirs(dest, exist_ok=True)
            elif m.isfile():
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                with t.extractfile(m) as src, open(dest, 'wb') as out:
                    shutil.copyfileobj(src, out)
                if m.mode & 0o111 and os.name != 'nt':
                    os.chmod(dest, 0o755)
            elif m.issym() or m.islnk():
                links.append((dest, m.linkname, m.issym()))
    for dest, target, sym in links:   # after the files, so a link's target exists
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        if os.path.lexists(dest):
            os.remove(dest)
        src = os.path.join(os.path.dirname(dest), target) if sym else os.path.join(root, target.lstrip('./').replace(
            'opt/devkitpro/', '', 1))
        if sym and os.name != 'nt':
            os.symlink(target, dest)
        elif os.path.isfile(src):
            shutil.copy2(src, dest)   # with the file's mode: hard links are programs too (g++ is c++)


def fetch(dest, plat):
    lock = json.load(open(os.path.join(HERE, 'lock.json')))
    if plat not in lock['hosts']:
        sys.exit('fetch: no pinned tools for %s (there are: %s)' % (plat, ', '.join(lock['hosts'])))
    files = lock['any'] + lock['hosts'][plat]
    lock_id = hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest()
    root = os.path.join(dest, 'devkitpro')
    stamp = os.path.join(dest, 'done.txt')
    if os.path.isfile(stamp) and open(stamp).read().strip() == lock_id and os.path.isdir(root):
        return root
    cache = os.path.join(dest, 'cache')
    os.makedirs(cache, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    total = 0
    for f in files:
        name = f['path'].rsplit('/', 1)[-1]
        cached = os.path.join(cache, name)
        data = open(cached, 'rb').read() if os.path.isfile(cached) else None
        if data is None or hashlib.sha256(data).hexdigest() != f['sha256']:
            say('      downloading %s' % name)
            data = download(lock['server'] + f['path'])
            got = hashlib.sha256(data).hexdigest()
            if got != f['sha256']:
                sys.exit('fetch: %s has SHA-256 %s, the lock says %s (changed on the server?): nothing unpacked'
                         % (name, got, f['sha256']))
            with open(cached + '.part', 'wb') as out:
                out.write(data)
            os.replace(cached + '.part', cached)
        total += len(data)
        unpack(name, data, root)
    open(stamp, 'w').write(lock_id + '\n')
    say('      %d packages, %.0f MB, unpacked in %s' % (len(files), total / 1e6, root))
    return root


def main():
    a = sys.argv[1:]
    plat = this_platform()
    if '--platform' in a:
        i = a.index('--platform')
        plat = a[i + 1]
        a = a[:i] + a[i + 2:]
    if len(a) != 1:
        sys.exit(__doc__)
    print(fetch(os.path.abspath(a[0]), plat))


if __name__ == '__main__':
    main()
