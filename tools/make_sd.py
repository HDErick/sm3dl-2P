#!/usr/bin/env python3
"""SM3DL-nx: from your own decrypted cartridge dump to a folder ready for the Switch's SD card, in one command.

    python3 tools/make_sd.py --dump "Super Mario 3D Land (USA).3ds"
                             [--toolchain pinned|docker|devkitpro] [--work DIR] [--out DIR]
                             [--libuam libuam.a] [--shaders shader-template.sealed | --no-shaders]
                             [--hd-textures [sm3dl_textures.pak] | --textures <HD pack: folder, .zip, .7z, .rar>]
                             [--mii <CFL_Res.dat or .romfs>] [--jobs N] [--icon icon.jpg]

Steps (each one is skipped when its result is already there and up to date):
  1. extract   code.bin, exheader.bin, icon.bin and romfs.bin from the dump, checked against the USA cartridge
  2. translate tools/analyze/find_functions.py and tools/gen/generate.py: the game's code as C (needs capstone)
  3. shaders   the release's shader template (the game's fragment configurations, sealed
               with the game's code; tools/shaders/template.py) opened with your code.bin and compiled for the
               Switch (tools/shaders/build_pack.py), built into the NRO: the console starts with them ready.
               With --no-shaders the console compiles each shader the first time it is drawn (the object is
               missing for about half a second, once)
  4. build     sm3dl.nro with devkitPro's tools (tools/switch/nxbuild.py). --toolchain pinned (the default): the
               exact packages the release is built with, downloaded once from devkitPro's server into
               <work>/toolchain (tools/toolchain/fetch.py, about 120 MB; nothing installed in the system), so the NRO
               is the release's. Or devkitPro's Docker image (--toolchain docker), or a devkitPro installed on this
               computer (--toolchain devkitpro: DEVKITPRO set, with devkitA64, libnx, deko3d, switch-freetype,
               switch-tools and uam). The on-console shader compiler libuam.a comes from the release too.
  The release's two files (libuam.a, shader-template.sealed: no game data) are downloaded from this version's
  GitHub release and checked against tools/release_files.json, or given with --libuam and --shaders.
  5. extras    optional: HD textures, the Mii data. --hd-textures: HenrikoMagnifico's "Super Mario 3D Land 4K" pack
               (1080p), already converted for the Switch, from the release (used with the author's permission;
               about 75 MB). --textures: a Citra/Azahar pack you downloaded, converted here with tools/texpack.py
               (needs numpy and Pillow)
  6. lay out   <out>/switch/sm3dl/ : copy the contents of <out> to the root of the SD card

Defaults: --work sm3dl-build (extract/, analysis/, gen/, build/ inside), --out <work>/sd.
Nothing leaves this computer. What it makes contains the game: it is for your own console only.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, 'tools')
CAPSTONE = '5.0.3'   # the version the releases' code was generated with (another may translate differently)
TITLE = '0004000000054000'


def version():
    import re
    m = re.search(r'^#define MSR_VERSION "(.*)"$', open(os.path.join(REPO, 'runtime', 'switch', 'main_nx.c')).read(), re.M)
    return m.group(1)


def release_file(name, given, work):
    """one of the release's files (tools/release_files.json): the one given, or this version's from GitHub, checked"""
    import json
    info = json.load(open(os.path.join(TOOLS, 'release_files.json')))
    want = info['files'][name]
    if given:
        if not os.path.isfile(given):
            sys.exit('make_sd: %s not found' % given)
        if sha256(given) != want['sha256']:
            say('      note: %s is not this release\'s %s (SHA-256 differs)' % (given, name))
        return given
    path = os.path.join(work, 'downloads', name)
    if os.path.isfile(path) and sha256(path) == want['sha256']:
        return path
    tag = os.environ.get('SM3DL_RELEASE') or 'v' + version()   # the installer's release (a pre-release's own tag)
    url = 'https://github.com/%s/releases/download/%s/%s' % (info['repo'], tag, name)
    say('      downloading %s' % url)
    import urllib.request
    os.makedirs(os.path.dirname(path), exist_ok=True)
    option = {'libuam.a': 'libuam', 'shader-template.sealed': 'shaders', 'sm3dl_textures.pak': 'hd-textures'}[name]
    h = hashlib.sha256()
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'SM3DL-nx make_sd'}), timeout=120) as r, \
                open(path + '.part', 'wb') as f:
            for b in iter(lambda: r.read(1 << 20), b''):
                h.update(b)
                f.write(b)
    except Exception as e:
        sys.exit('make_sd: could not download %s (%s): download it from the release page and give it with --%s '
                 '(the installer: put it next to the installer)' % (name, e, option))
    if h.hexdigest() != want['sha256']:
        os.remove(path + '.part')
        sys.exit('make_sd: the downloaded %s is not the one this version expects (SHA-256 differs)' % name)
    os.replace(path + '.part', path)
    return path


def say(msg):
    print(msg, flush=True)


def run(cmd, log=None, cwd=None):
    """runs a step; its output goes to the log file (shown when it fails)"""
    with open(log, 'w') if log else open(os.devnull, 'w') as f:
        r = subprocess.run(cmd, stdout=f if log else None, stderr=subprocess.STDOUT if log else None, cwd=cwd)
    if r.returncode:
        if log:
            sys.stdout.write(''.join(open(log).readlines()[-30:]))
        sys.exit('make_sd: failed: %s%s' % (' '.join(cmd[:3]), ' (log: %s)' % log if log else ''))


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def stamp_of(paths):
    """a hash of files' contents: a step is done again when its inputs or its tools change"""
    h = hashlib.sha256()
    for p in paths:
        h.update(p.encode() + b'\0')
        with open(p, 'rb') as f:
            h.update(f.read())
    return h.hexdigest()


def stamp_ok(path, value):
    return os.path.isfile(path) and open(path).read().strip() == value


def extract(a, work):
    sys.path.insert(0, TOOLS)
    import extract_3ds
    ex = os.path.join(work, 'extract')
    names = ('code.bin', 'exheader.bin', 'icon.bin', 'romfs.bin')
    st = os.path.join(ex, 'done.txt')
    key = '%s %d %d' % (os.path.abspath(a.dump), os.path.getsize(a.dump), int(os.path.getmtime(a.dump)))
    if stamp_ok(st, key) and all(os.path.isfile(os.path.join(ex, n)) for n in names):
        say('[1/6] extract: already done')
        return ex
    say('[1/6] extract: %s' % a.dump)
    if os.path.exists(st):
        os.remove(st)
    run([sys.executable, os.path.join(TOOLS, 'extract_3ds.py'), a.dump, ex], log=os.path.join(work, 'extract.log'))
    for n in ('code.bin', 'exheader.bin', 'romfs.bin'):   # extract_3ds.py checks them too; a second look costs seconds
        if sha256(os.path.join(ex, n)) != extract_3ds.EXPECTED[n]:
            sys.exit('make_sd: %s is not the supported USA cartridge\'s' % n)
    open(st, 'w').write(key + '\n')
    return ex


def translate(work, ex):
    try:
        import capstone
    except ImportError:
        sys.exit('make_sd: Python\'s capstone is missing: %s -m pip install capstone==%s' % (sys.executable, CAPSTONE))
    if capstone.__version__ != CAPSTONE:
        say('      note: capstone %s here, the releases use %s (pip install capstone==%s): the NRO may differ from '
            'the release\'s' % (capstone.__version__, CAPSTONE, CAPSTONE))
    an, gen = os.path.join(work, 'analysis'), os.path.join(work, 'gen')
    srcs = sorted(os.path.join(d, f) for d in (os.path.join(TOOLS, 'analyze'), os.path.join(TOOLS, 'gen'))
                  for f in os.listdir(d) if f.endswith('.py'))
    st = os.path.join(gen, 'done.txt')
    key = stamp_of(srcs + [os.path.join(ex, 'code.bin')]) + ' capstone ' + capstone.__version__
    if stamp_ok(st, key):
        say('[2/6] translate: already done')
        return gen
    say('[2/6] translate: finding the functions and writing them as C (a few minutes)')
    os.makedirs(an, exist_ok=True)
    run([sys.executable, os.path.join(TOOLS, 'analyze', 'find_functions.py'), ex, an], log=os.path.join(an, 'find_report.txt'))
    new = gen + '.new'
    shutil.rmtree(new, ignore_errors=True)
    os.makedirs(new)
    run([sys.executable, os.path.join(TOOLS, 'gen', 'generate.py'), ex, os.path.join(an, 'functions.csv'), new],
        log=os.path.join(an, 'gen_report.txt'))
    # only files that changed replace the old ones: the build then compiles only those
    os.makedirs(gen, exist_ok=True)
    changed = 0
    for f in os.listdir(new):
        old = os.path.join(gen, f)
        if os.path.isfile(old) and open(old, 'rb').read() == open(os.path.join(new, f), 'rb').read():
            continue
        shutil.copyfile(os.path.join(new, f), old)
        changed += 1
    for f in os.listdir(gen):
        if f != 'done.txt' and not os.path.exists(os.path.join(new, f)):
            os.remove(os.path.join(gen, f))
    shutil.rmtree(new)
    open(st, 'w').write(key + '\n')
    say('      %d files written' % changed)
    return gen


def toolchain(a):
    return a.toolchain or 'pinned'


def docker_check():
    if not shutil.which('docker'):
        sys.exit('make_sd: docker was not found (install Docker, or use --toolchain devkitpro)')


def dkp_check(a, work):
    """the devkitPro folder: the pinned packages (downloaded once) or the one installed on this computer"""
    if toolchain(a) == 'pinned':
        if not getattr(a, 'pinned_root', None):
            sys.path.insert(0, os.path.join(TOOLS, 'toolchain'))
            import fetch
            say('      the pinned Switch tools (from devkitPro\'s server, checked; once)')
            a.pinned_root = fetch.fetch(os.path.join(work, 'toolchain'), fetch.this_platform())
        return a.pinned_root
    dkp = os.environ.get('DEVKITPRO')
    if not dkp:
        sys.exit('make_sd: DEVKITPRO is not set (install devkitPro, or use --toolchain pinned or docker)')
    return dkp


def shaders(a, work, ex):
    """the shader pack from the release's template, in the build folder (nxbuild.py --pack); None without one"""
    out = os.path.join(work, 'build')
    os.makedirs(out, exist_ok=True)
    pack = os.path.join(out, 'shaders.pack')
    if a.no_shaders:
        say('[3/6] shaders: left out (the console compiles them as they are first drawn)')
        if os.path.exists(pack):
            os.remove(pack)
        return None
    st = os.path.join(out, 'shaders.done.txt')
    a.shaders = release_file('shader-template.sealed', a.shaders, work)
    key = stamp_of([a.shaders, os.path.join(REPO, 'runtime', 'gpu', 'dk', 'pica_fsh.glsl'),
                    os.path.join(TOOLS, 'shaders', 'fsgen.py'), os.path.join(TOOLS, 'shaders', 'build_pack.py')])
    if stamp_ok(st, key) and os.path.isfile(pack):
        say('[3/6] shaders: already done')
        return pack
    say('[3/6] shaders: opening the template with your game and compiling it for the Switch (a few minutes)')
    records = os.path.join(out, 'fs_records.bin')
    run([sys.executable, os.path.join(TOOLS, 'shaders', 'template.py'), 'open', a.shaders, '--extract', ex, records],
        log=os.path.join(work, 'shaders.log'))
    if toolchain(a) == 'docker':
        docker_check()
        cmd = ['docker', 'run', '--rm', '-v', REPO + ':/s:ro', '-v', out + ':/w', a.image, 'python3',
               '/s/tools/shaders/build_pack.py', '/w/fs_records.bin', '/w/shaders.pack', '--jobs', str(a.jobs),
               '--uam', '/opt/devkitpro/tools/bin/uam']
    else:
        dkp = dkp_check(a, work)
        cmd = [sys.executable, os.path.join(TOOLS, 'shaders', 'build_pack.py'), records, pack, '--jobs', str(a.jobs),
               '--uam', os.path.join(dkp, 'tools', 'bin', 'uam' + ('.exe' if os.name == 'nt' else ''))]
    run(cmd, log=os.path.join(work, 'shaders.log'))
    os.remove(records)
    open(st, 'w').write(key + '\n')
    return pack


def build(a, work, gen, pack, ex):
    out = os.path.join(work, 'build')
    os.makedirs(out, exist_ok=True)
    libuam = release_file('libuam.a', a.libuam, work)
    tc = toolchain(a)
    say('[4/6] build: sm3dl.nro with devkitPro (%s; the first time takes long: 10 to 60 minutes)' % tc)
    args = ['--jobs', str(a.jobs)]
    if tc == 'docker':
        docker_check()
        if pack:
            args += ['--pack', '/w/shaders.pack']
        inside = os.path.join(out, 'libuam.a')   # the container sees only the build folder
        if os.path.abspath(libuam) != os.path.abspath(inside):
            shutil.copyfile(libuam, inside)
        mounts = ['-v', REPO + ':/s:ro', '-v', os.path.abspath(gen) + ':/g:ro',
                  '-v', os.path.abspath(ex) + ':/ex:ro', '-v', os.path.abspath(out) + ':/w']
        args += ['--romfs', '/ex/romfs.bin']
        args += ['--libuam', '/w/libuam.a']
        if a.icon:
            shutil.copyfile(a.icon, os.path.join(out, 'icon.in.jpg'))
            args += ['--icon', '/w/icon.in.jpg']
        cmd = ['docker', 'run', '--rm'] + mounts + [a.image, 'python3', '/s/tools/switch/nxbuild.py', '--repo', '/s',
                                                     '--gen', '/g', '--out', '/w'] + args
    else:
        dkp = dkp_check(a, work)
        if pack:
            args += ['--pack', pack]
        args += ['--romfs', os.path.join(ex, 'romfs.bin'), '--libuam', libuam] + (['--icon', a.icon] if a.icon else [])
        cmd = [sys.executable, os.path.join(TOOLS, 'switch', 'nxbuild.py'), '--repo', REPO, '--gen', gen, '--out', out,
               '--dkp', dkp] + args
    run(cmd, log=os.path.join(work, 'build.log'))
    nro = os.path.join(out, 'nxout', 'sm3dl.nro')
    if not os.path.isfile(nro):
        sys.exit('make_sd: the build made no sm3dl.nro (log: %s)' % os.path.join(work, 'build.log'))
    return nro


def find_pack(path, work):
    """the folder of the HD pack's images for this game: given directly, or anywhere inside a folder or a .zip"""
    if os.path.isfile(path):
        # unpacked once into the work folder; again when another archive (or a changed one) is given
        dest = os.path.join(work, 'textures_unpacked')
        st = os.path.join(work, 'textures_unpacked.txt')
        key = '%s %d %d' % (os.path.abspath(path), os.path.getsize(path), int(os.path.getmtime(path)))
        if not (os.path.isdir(dest) and stamp_ok(st, key)):
            say('      unpacking %s' % path)
            for old in (dest, os.path.join(work, 'textures_unzipped')):
                shutil.rmtree(old, ignore_errors=True)
            if os.path.exists(st):
                os.remove(st)
            os.makedirs(dest)
            if zipfile.is_zipfile(path):
                with zipfile.ZipFile(path) as z:
                    for m in z.infolist():   # nothing outside the folder
                        if m.is_dir() or '..' in m.filename.replace('\\', '/').split('/') or os.path.isabs(m.filename):
                            continue
                        z.extract(m, dest)
            else:   # .7z, .rar, ...: bsdtar (Windows 10 and later, macOS: tar) or 7-Zip
                tools = [[t, '-xf', path, '-C', dest] for t in ('bsdtar', 'tar') if shutil.which(t)]
                tools += [[t, 'x', '-y', '-o' + dest, path] for t in ('7z', '7za', '7zz') if shutil.which(t)]
                for cmd in tools:
                    if subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
                        break
                    shutil.rmtree(dest, ignore_errors=True)
                    os.makedirs(dest)
                else:
                    shutil.rmtree(dest, ignore_errors=True)
                    sys.exit('make_sd: could not unpack %s (no bsdtar or 7-Zip here): unpack it yourself and give the '
                             'folder' % path)
            open(st, 'w').write(key + '\n')
        path = dest
    # the game's folder (load/textures/0004000000054000, images in subfolders below it), else the folder that
    # holds every image
    dirs = []
    for d, sub, files in os.walk(path):
        if os.path.basename(d).upper() == TITLE:
            return d
        if any(f.startswith('tex1_') and f.endswith('.png') for f in files):
            dirs.append(d)
    if not dirs:
        sys.exit('make_sd: no texture images (tex1_*.png) in %s: give the pack made for Citra/Azahar' % path)
    return os.path.commonpath(dirs)


def extras(a, work, sd):
    pak = os.path.join(sd, 'sm3dl_textures.pak')
    if not a.textures and not a.hd_textures and os.path.exists(pak):
        os.remove(pak)   # from an earlier run: not asked for this time
    if not a.textures and not a.hd_textures and not a.mii:
        say('[5/6] extras: none asked for')
        return
    say('[5/6] extras')
    if a.hd_textures:
        src = release_file('sm3dl_textures.pak', None if a.hd_textures == 'download' else a.hd_textures, work)
        say('      HD textures: Super Mario 3D Land 4K by HenrikoMagnifico (used with permission)')
        os.makedirs(sd, exist_ok=True)
        shutil.copyfile(src, pak)
    elif a.textures:
        folder = find_pack(a.textures, work)
        try:
            import numpy, PIL   # noqa: F401
        except ImportError:
            sys.exit('make_sd: the HD textures need numpy and Pillow: %s -m pip install numpy pillow' % sys.executable)
        say('      HD textures from %s (a few minutes)' % folder)
        run([sys.executable, os.path.join(TOOLS, 'texpack.py'), folder, pak], log=os.path.join(work, 'textures.log'))
    if a.mii:
        out = os.path.join(sd, 'sys_0004009B00010202.romfs')
        if a.mii.lower().endswith('.romfs'):
            shutil.copyfile(a.mii, out)
        else:
            run([sys.executable, os.path.join(TOOLS, 'mii_romfs.py'), a.mii, out], log=os.path.join(work, 'mii.log'))
        say('      Mii data')


def main():
    p = argparse.ArgumentParser(description='SM3DL-nx: your own dump to an SD card folder (see the top of this file)')
    p.add_argument('--dump', required=True, help='your decrypted cartridge dump (.3ds), USA')
    p.add_argument('--work', default='sm3dl-build')
    p.add_argument('--out')
    p.add_argument('--toolchain', choices=('pinned', 'docker', 'devkitpro'))
    p.add_argument('--image', default='devkitpro/devkita64', help=argparse.SUPPRESS)
    p.add_argument('--libuam')
    p.add_argument('--shaders', help='the release\'s shader-template.sealed (downloaded when not given)')
    p.add_argument('--no-shaders', action='store_true')
    p.add_argument('--hd-textures', nargs='?', const='download',
                   help='HenrikoMagnifico\'s HD pack converted, from the release (or the release\'s sm3dl_textures.pak)')
    p.add_argument('--textures', help='an HD pack you downloaded (Citra/Azahar format), converted here')
    p.add_argument('--mii')
    p.add_argument('--icon')
    p.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    a = p.parse_args()
    if not os.path.isfile(a.dump):
        sys.exit('make_sd: %s not found' % a.dump)
    work = os.path.abspath(a.work)
    out = os.path.abspath(a.out or os.path.join(work, 'sd'))
    os.makedirs(work, exist_ok=True)
    ex = extract(a, work)
    gen = translate(work, ex)
    pack = shaders(a, work, ex)
    nro = build(a, work, gen, pack, ex)
    sd = os.path.join(out, 'switch', 'sm3dl')
    os.makedirs(sd, exist_ok=True)
    extras(a, work, sd)
    say('[6/6] lay out: %s' % sd)
    for n in ('code.bin', 'exheader.bin', 'icon.bin', 'romfs.bin'):
        dst = os.path.join(sd, n)
        src = os.path.join(ex, n)
        if not (os.path.isfile(dst) and os.path.getsize(dst) == os.path.getsize(src) and sha256(dst) == sha256(src)):
            shutil.copyfile(src, dst)
    shutil.copyfile(nro, os.path.join(sd, 'sm3dl.nro'))
    say('')
    say('Done. sm3dl.nro: %d bytes, SHA-256 %s' % (os.path.getsize(nro), sha256(nro)))
    say('Copy the contents of %s to the root of the SD card (the game ends up in sdmc:/switch/sm3dl/).' % out)
    say('Start it from the homebrew menu opened by holding R while starting a game. It is for your own console only.')


if __name__ == '__main__':
    main()
