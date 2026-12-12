#!/usr/bin/env python3
"""SM3DL-nx: builds sm3dl.nro with devkitPro's tools, natively or inside the devkitA64 Docker image.

    python3 nxbuild.py --repo <sm3dl-nx> --gen <gen folder> --out <build folder> --romfs <romfs.bin> [--dkp <devkitPro>]
                       [--jobs N] [--libuam FILE] [--pack FILE] [--fsrec FILE] [--icon FILE]

The same commands as tools/switch/nxgen.sh, mkshaders.py and nxbuild.sh, with the paths given here instead
of the container's fixed ones: the generated game units (only changed ones are rebuilt), the renderer's
shaders (uam), the runtime, the link, the homebrew menu's name, author and version, and the NRO.

Paths inside the objects are mapped to the container's (/r for the runtime, /w for the build folder,
gen/ for the game units), so a native build and a Docker build of the same sources give the same NRO.

--libuam   the on-console shader compiler, libuam.a (tools/switch/uam/build.sh, or the release's asset);
           default: <out>/libuam.a. Required.
--pack     shaders.pack to put inside the NRO (made from game data; optional)
--fsrec    the fragment configurations the pack was made from, for the start-up self-test (optional)
--icon     the homebrew menu's icon (256x256 JPEG); default: the repository's runtime/switch/res/icon.jpg,
           or <out>/personal_icon.jpg when it exists

The output, <out>/nxout/sm3dl.nro, holds code translated from the game: it is for your own console only.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from player_picker_art import write_picker_art
from revive_prompt import write_revive_art


ARCH = ['-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-fPIE']
RUNTIME = ['cpu/dispatch.c', 'os/log.c', 'os/mem.c', 'os/svc.c', 'os/kernel.c', 'os/boot.c', 'os/hle_apt.c',
           'os/hle_hid_gsp.c', 'os/hle_fs_cfg.c', 'os/hle_cecd.c', 'os/file_cache.c', 'os/sched.c', 'os/hle_dsp.c',
           'os/dsp_audio.c', 'os/audio_stretch.c', 'gpu/pica_cmd.c', 'gpu/pica_shader.c', 'gpu/sw_raster.c',
           'gpu/sw_light.c', 'gpu/frame_plan.c', 'gpu/capture.c', 'gpu/vsgen.c', 'gpu/eye_reuse.c', 'gpu/interp.c',
           'gpu/texpack.c', 'gpu/dk/dk_pica.c', 'probe/coop_test.c', 'probe/player_picker.c',
           'switch/port_menu.c', 'switch/main_nx.c']
EXE = '.exe' if os.name == 'nt' else ''


def fwd(p):
    """a path with forward slashes (gcc, the assembler's .incbin and the prefix maps take them on Windows too)"""
    return os.path.abspath(p).replace('\\', '/')


class Build:
    def __init__(self, a):
        self.repo = fwd(a.repo)
        self.rt = self.repo + '/runtime'
        self.tools = self.repo + '/tools/switch'
        self.gen = fwd(a.gen)
        self.out = fwd(a.out)
        self.dkp = fwd(a.dkp or os.environ.get('DEVKITPRO') or '/opt/devkitpro')
        self.jobs = a.jobs
        self.bin = self.dkp + '/devkitA64/bin/'
        self.toolbin = self.dkp + '/tools/bin/'
        for t in (self.bin + 'aarch64-none-elf-gcc' + EXE, self.toolbin + 'uam' + EXE, self.toolbin + 'elf2nro' + EXE):
            if not os.path.isfile(t):
                sys.exit('nxbuild: %s is missing (is --dkp, or DEVKITPRO, a devkitPro with devkitA64, libnx, '
                         'deko3d, switch-tools and uam?)' % t)
        # paths as the Docker build sees them, so the objects do not depend on where things are
        self.maps = ['-ffile-prefix-map=%s=/r' % self.rt, '-ffile-prefix-map=%s=gen' % self.gen,
                     '-ffile-prefix-map=%s=/w' % self.out]
        for d in ('nxobj', 'nxrt', 'nxout'):
            os.makedirs(os.path.join(self.out, d), exist_ok=True)

    def run(self, cmd, cwd=None):
        r = subprocess.run(cmd, cwd=cwd or self.out, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           env=dict(os.environ, DEVKITPRO=self.dkp))   # libnx's switch.specs reads it
        if r.returncode:
            sys.stdout.write(r.stdout)
            sys.exit('nxbuild: failed: %s' % ' '.join(cmd))
        return r.stdout

    def parallel(self, cmds):
        with ThreadPoolExecutor(self.jobs) as ex:
            list(ex.map(self.run, cmds))

    def game_units(self):
        """tools/switch/nxgen.sh: the generated C, only units newer than their object"""
        flags = ['-O2'] + ARCH + ['-ffunction-sections', '-fdata-sections', '-w', '-fno-strict-aliasing',
                                  '-ffp-contract=off', '-D__SWITCH__', '-I/r/cpu', '-I/r/os', '-Igen']
        flags = [self.map_inc(f) for f in flags] + self.maps
        units = sorted(f for f in os.listdir(self.gen) if re.fullmatch(r'unit_\d+\.c|table\.c', f))
        if not units:
            sys.exit('nxbuild: no generated units in %s (run tools/gen/generate.py first)' % self.gen)
        cmds = []
        for f in units:
            src, obj = self.gen + '/' + f, self.out + '/nxobj/' + f[:-2] + '.o'
            if os.path.isfile(obj) and os.path.getmtime(obj) > os.path.getmtime(src):
                continue
            cmds.append([self.bin + 'aarch64-none-elf-gcc' + EXE] + flags + ['-c', src, '-o', obj])
        print('[1/3] game units: %d of %d to build' % (len(cmds), len(units)), flush=True)
        t = time.time()
        self.parallel(cmds)
        if cmds:
            print('      %.0f s' % (time.time() - t), flush=True)

    def map_inc(self, f):
        """the container's include folders (/r/..., gen) at their real places"""
        if f.startswith('-I/r/'):
            return '-I' + self.rt + f[4:]
        if f == '-Igen':
            return '-I' + self.gen
        if f == '-Inxout':
            return '-I' + self.out + '/nxout'
        return f

    def shaders(self):
        """tools/switch/mkshaders.py: the renderer's own shaders, compiled by uam into nxout/dk_shaders.h"""
        print('[2/3] shaders', flush=True)
        env = dict(os.environ, MSR_UAM=self.toolbin + 'uam' + EXE)
        r = subprocess.run([sys.executable, self.tools + '/mkshaders.py', self.rt, self.out], env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout)
            sys.exit('nxbuild: the shaders failed')

    def runtime(self, a):
        """tools/switch/nxbuild.sh: the runtime, the intro, the link and the NRO"""
        print('[3/3] runtime and link', flush=True)
        d = self.dkp
        cflags = ['-O2'] + ARCH + ['-ffunction-sections', '-fdata-sections', '-fno-strict-aliasing', '-ffp-contract=off',
                                   '-Wall', '-Wno-unused', '-Wno-format-truncation', '-D__SWITCH__',
                                   '-I' + d + '/libnx/include', '-I/r/cpu', '-I/r/os', '-I/r/gpu', '-Inxout',
                                   '-I' + d + '/portlibs/switch/include', '-I' + d + '/portlibs/switch/include/freetype2']
        cflags = [self.map_inc(f) for f in cflags] + self.maps
        gcc, gxx = self.bin + 'aarch64-none-elf-gcc' + EXE, self.bin + 'aarch64-none-elf-g++' + EXE
        rt = self.out + '/nxrt/'
        cmds = [[gcc] + cflags + ['-c', self.rt + '/' + f, '-o', rt + os.path.basename(f)[:-2] + '.o'] for f in RUNTIME]
        cmds.append([gxx] + cflags + ['-fno-exceptions', '-fno-rtti', '-I' + self.rt + '/gpu/dk', '-c',
                                      self.rt + '/gpu/dk/vram_ref.cpp', '-o', rt + 'vram_ref.o'])
        for f in ('thorhax_intro', 'pl_mpeg_impl'):   # without the runtime's include folders (os/sched.h hides the system's)
            cmds.append([gxx, '-O2'] + ARCH + ['-ffunction-sections', '-fdata-sections', '-Wall', '-D__SWITCH__',
                                               '-I' + d + '/libnx/include', '-std=c++17', '-fno-exceptions', '-fno-rtti',
                                               '-DTHORHAX_INTRO_DIR="%s/switch/thorhax_intro"' % self.rt] + self.maps +
                        ['-c', self.rt + '/switch/thorhax_intro/%s.cpp' % f, '-o', rt + f + '.o'])
        self.parallel(cmds)
        objs = sorted(rt + os.path.basename(c[-1]) for c in cmds)
        objs += sorted(self.out + '/nxobj/' + f for f in os.listdir(self.out + '/nxobj') if f.endswith('.o'))
        extra = []
        for sym, path in (('pack', a.pack), ('fsrec', a.fsrec)):
            if path:
                s = self.out + '/nxout/%s_blob.S' % sym
                align = 256 if sym == 'pack' else 16
                open(s, 'w').write('.section .rodata.msr_%s,"a"\n.global msr_%s_data\n.global msr_%s_end\n.balign %d\n'
                                   'msr_%s_data:\n.incbin "%s"\nmsr_%s_end:\n' % (sym, sym, sym, align, sym, fwd(path), sym))
                self.run([gcc] + ARCH + ['-c', s, '-o', s[:-2] + '.o'])
                extra.append(s[:-2] + '.o')
        uam = fwd(a.libuam or self.out + '/libuam.a')
        if not os.path.isfile(uam):
            sys.exit('nxbuild: %s is missing: the on-console shader compiler (tools/switch/uam/build.sh, or the '
                     'release\'s libuam.a)' % uam)
        elf, nacp, nro = self.out + '/nxout/sm3dl.elf', self.out + '/nxout/sm3dl.nacp', self.out + '/nxout/sm3dl.nro'
        self.run([gcc, '-specs=' + d + '/libnx/switch.specs'] + ARCH + ['-Wl,--gc-sections', '-o', elf] + objs + extra +
                 [uam, '-L' + d + '/portlibs/switch/lib', '-lfreetype', '-lharfbuzz', '-lfreetype', '-lpng', '-lbz2', '-lz',
                  '-L' + d + '/libnx/lib', '-ldeko3d', '-lnx', '-lm', '-lstdc++'])
        m = re.search(r'^#define MSR_VERSION "(.*)"$', open(self.rt + '/switch/main_nx.c').read(), re.M)
        if not m:
            sys.exit('nxbuild: no MSR_VERSION in main_nx.c')
        self.run([self.toolbin + 'nacptool' + EXE, '--create', 'Super Mario 3D Land NX', 'Thorhax', m.group(1), nacp])
        icon = a.icon or (self.out + '/personal_icon.jpg' if os.path.isfile(self.out + '/personal_icon.jpg')
                          else self.rt + '/switch/res/icon.jpg')
        self.run([self.toolbin + 'elf2nro' + EXE, elf, nro, '--nacp=' + nacp, '--icon=' + fwd(icon)])
        print('      %s (%d bytes, version %s)' % (nro, os.path.getsize(nro), m.group(1)), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('--repo', required=True)
    p.add_argument('--gen', required=True)
    p.add_argument('--out', required=True)
    p.add_argument('--romfs', type=Path, required=True, help='Extracted USA Rev 1 romfs.bin')
    p.add_argument('--dkp')
    p.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    p.add_argument('--libuam')
    p.add_argument('--pack')
    p.add_argument('--fsrec')
    p.add_argument('--icon')
    a = p.parse_args()
    b = Build(a)
    write_revive_art(a.romfs, Path(b.out) / 'nxout' / 'revive_prompt_art.h')
    write_picker_art(a.romfs, Path(b.out) / 'nxout' / 'player_picker_art.h')
    b.game_units()
    b.shaders()
    b.runtime(a)


if __name__ == '__main__':
    main()
