#!/usr/bin/env python3
"""SM3DL-nx: shaders.pack from fragment configuration records (an opened shader template, or MSR_FS_DUMP files).

    build_pack.py <records.bin> <out shaders.pack> [--uam <uam>] [--jobs N] [--work <dir>]

Each configuration becomes runtime/gpu/dk/pica_fsh.glsl with its settings as constants (fsgen.py, also the
early-depth variant of a z-buffer one), compiled for the Switch by devkitPro's uam, and the results are packed
(mkpack.py) for nxbuild.py --pack. The pack is made from the game's configurations: for your own NRO only.
"""
import argparse
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import fsgen   # noqa: E402


def main():
    p = argparse.ArgumentParser()
    p.add_argument('records')
    p.add_argument('out')
    p.add_argument('--uam', default=os.path.join(os.environ.get('DEVKITPRO', '/opt/devkitpro'), 'tools', 'bin',
                                                 'uam' + ('.exe' if os.name == 'nt' else '')))
    p.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    p.add_argument('--work')
    a = p.parse_args()
    if not os.path.isfile(a.uam):
        sys.exit('build_pack: uam not found at %s' % a.uam)
    work = a.work or a.out + '.work'
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(os.path.join(work, 'glsl'))
    os.makedirs(os.path.join(work, 'dksh'))
    src = open(os.path.join(REPO, 'runtime', 'gpu', 'dk', 'pica_fsh.glsl'), 'rb').read().replace(b'\r\n', b'\n').decode()
    jobs = []
    for key, (pairs, wbuf) in sorted(fsgen.read_dump(a.records).items()):
        variants = [(key, False)] + ([(key ^ fsgen.EZ_BIT, True)] if not wbuf else [])
        for k, ez in variants:
            g = os.path.join(work, 'glsl', 'fs_%016X.glsl' % k)
            open(g, 'w', newline='\n').write(fsgen.specialize(src, pairs, wbuf, ez))
            jobs.append((g, os.path.join(work, 'dksh', 'fs_%016X.dksh' % k)))

    def compile_one(job):
        r = subprocess.run([a.uam, '-s', 'frag', '-o', job[1], job[0]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return None if r.returncode == 0 else os.path.basename(job[0])

    with ThreadPoolExecutor(a.jobs) as ex:
        failed = [f for f in ex.map(compile_one, jobs) if f]
    if failed:
        sys.exit('build_pack: uam failed on %d shaders (%s)' % (len(failed), ' '.join(failed[:5])))
    r = subprocess.run([sys.executable, os.path.join(HERE, 'mkpack.py'), os.path.join(work, 'dksh'), a.out])
    if r.returncode:
        sys.exit('build_pack: mkpack.py failed')
    shutil.rmtree(work, ignore_errors=True)
    print('%s: %d fragment shaders' % (a.out, len(jobs)))


if __name__ == '__main__':
    main()
