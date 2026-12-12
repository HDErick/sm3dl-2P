"""Build a native Windows x64 executable from extracted USA Rev 1 game files."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

from extract_3ds import EXPECTED, get_layout
from make_sd import sha256, translate
from player_picker_art import write_picker_art
from revive_prompt import write_revive_art


ROOT = Path(__file__).resolve().parent.parent
RUNTIME = ROOT / 'runtime'
FLAGS = ['-std=gnu17', '-g1', '-fno-strict-aliasing', '-ffp-contract=off']
# Each profile: (flags for all sources, extra flags for generated game code, for runtime code).
# The fast profile is for play testing. The debug profile keeps the function-entry trace ring
# that crash reports print, and compiles game code at -O1 the way the earlier builds did.
PROFILES = {
    'fast': (['-march=x86-64-v2', '-mtune=generic'], ['-O2'], ['-O2']),
    'debug': (['-DMSR_TRACE'], ['-O1'], ['-O2']),
}


def prepare_game(data, work):
    for name, digest in EXPECTED.items():
        source = data / name
        if not source.is_file() or sha256(str(source)) != digest:
            raise SystemExit(f'{source} must be extracted from the supported USA Rev 1 game.')

    # The Switch install folder has the inputs the game reads but no layout.json for the analyzer.
    # Stage only the small files needed for translation. The executable reads RomFS from data.
    staged = work / 'extract'
    staged.mkdir(parents=True, exist_ok=True)
    code = staged / 'code.bin'
    if not code.is_file() or sha256(str(code)) != EXPECTED['code.bin']:
        shutil.copyfile(data / 'code.bin', code)
    layout = get_layout((data / 'exheader.bin').read_bytes())
    (staged / 'layout.json').write_text(json.dumps(layout), encoding='ascii')
    return Path(translate(str(work), str(staged)))


def compile_shaders(sdk, work):
    vertex = RUNTIME / 'gpu' / 'vk' / 'desktop.vert'
    original = RUNTIME / 'gpu' / 'dk' / 'pica_fsh.glsl'
    original_vertex = original.with_name('pica_vsh.glsl')
    original_geometry = original.with_name('pica_gsh.glsl')
    header = work / 'win_vk_shaders.h'
    compiler = sdk / 'Bin' / 'glslc.exe'
    inputs = max(p.stat().st_mtime_ns for p in (vertex, original, original_vertex, original_geometry, compiler, Path(__file__)))
    if header.is_file() and header.stat().st_mtime_ns >= inputs:
        return header
    source = original.read_text(encoding='utf-8')
    source = source.replace('std140, binding = 1', 'std140, binding = 4')
    # Tiled texture rows are top-down in guest memory and in Vulkan images.
    for sampler, uv in (('tex0', 'uv'), ('tex1', 'v_uv01.zw'), ('tex2', '((tc >> 13) & 1u) != 0u ? v_uv01.zw : v_uv2w.xy')):
        source = source.replace(f'texture({sampler}, {uv})', f'texture({sampler}, pica_uv({uv}))')
    source = source.replace('void main() {', 'vec2 pica_uv(vec2 uv) { return vec2(uv.x, 1.0 - uv.y); }\nvoid main() {')
    fragment = work / 'desktop.frag'
    fragment.write_text(source, encoding='utf-8')
    early_fragment = work / 'early.frag'
    early_fragment.write_text(source[:source.index('    // MSR-DEPTH-BEGIN')] + '}\n', encoding='utf-8')
    depth_fragment = work / 'depth.frag'
    depth_fragment.write_text('''#version 450
layout(std140, binding = 4) uniform FragmentState { uvec4 regs[88]; vec4 depth; };
void main() {
    float z = -gl_FragCoord.z * depth.x + depth.y;
    gl_FragDepth = clamp(depth.z == 0.0 ? z : z / gl_FragCoord.w, 0.0, 1.0);
}
''', encoding='utf-8')
    early_depth_fragment = work / 'early_depth.frag'
    early_depth_fragment.write_text('#version 450\nvoid main() {}\n', encoding='utf-8')
    guest_vertex = work / 'pica.vert'
    guest_source = original_vertex.read_text(encoding='utf-8').replace('gl_VertexID', 'gl_VertexIndex')
    guest_source = guest_source.replace('std430, binding = 0', 'std430, binding = 5')
    guest_source = guest_source.replace('std430, binding = 1', 'std430, binding = 6')
    guest_source = guest_source.replace('std140, binding = 0', 'std140, binding = 7')
    guest_vertex.write_text(guest_source, encoding='utf-8')
    code = ['// Desktop shaders generated from the PICA renderer.\n']
    shaders = ((vertex, 'desktop_vert'), (fragment, 'desktop_frag'), (early_fragment, 'early_frag'),
               (depth_fragment, 'depth_frag'), (early_depth_fragment, 'early_depth_frag'),
               (guest_vertex, 'pica_vert'), (original_geometry, 'pica_geom'))
    for shader, name in shaders:
        binary = work / (name + '.spv')
        extra = ['-fshader-stage=geom'] if shader == original_geometry else []
        subprocess.run([str(compiler), '--target-env=vulkan1.3', '-O', *extra, str(shader), '-o', str(binary)], check=True)
        raw = binary.read_bytes()
        words = struct.unpack(f'<{len(raw) // 4}I', raw)
        code.append(f'static const uint32_t {name}[] = {{\n')
        for i in range(0, len(words), 8):
            code.append('    ' + ', '.join(f'0x{word:08x}' for word in words[i:i + 8]) + ',\n')
        code.append('};\n')
    temporary = header.with_suffix('.tmp')
    temporary.write_text(''.join(code), encoding='ascii')
    temporary.replace(header)
    return header


def compile_game(cc, generated, work, jobs, sdk, profile):
    common, game_flags, runtime_flags = PROFILES[profile]
    objects_dir = work / ('obj' if profile == 'debug' else 'obj-' + profile)
    objects_dir.mkdir(exist_ok=True)
    # Rebuild every object when the flags of the profile change.
    stamp = objects_dir / 'flags.txt'
    flags_key = ' '.join(FLAGS + common + ['game'] + game_flags + ['runtime'] + runtime_flags)
    if not stamp.is_file() or stamp.read_text(encoding='ascii') != flags_key:
        for old in objects_dir.glob('*.o'):
            old.unlink()
        stamp.write_text(flags_key, encoding='ascii')
    includes = ['-I' + str(RUNTIME / folder) for folder in ('cpu', 'os', 'gpu')]
    runtime = (ROOT / 'tools' / 'probe_sources.txt').read_text().split()
    runtime += ['os/audio_stretch.c', 'probe/win_frontend.c', 'probe/coop_test.c', 'probe/player_picker.c',
                'gpu/vsgen.c', 'gpu/vk/win_vulkan.c', 'gpu/vk/specialize.c']
    shader_header = compile_shaders(sdk, work)
    includes += ['-I' + str(sdk / 'Include'), '-I' + str(work)]
    inputs = [(src, 'gen_' + src.stem, [*common, *game_flags, '-w']) for src in sorted(generated.glob('*.c'))]
    inputs += [(RUNTIME / name, 'rt_' + name.replace('/', '_')[:-2],
                [*common, *runtime_flags, '-DMSR_WINDOWS_FRONTEND']) for name in runtime]
    # Compile the large game units first so they do not finish last on a single worker.
    inputs.sort(key=lambda item: -item[0].stat().st_size)
    headers_time = max(header.stat().st_mtime_ns for header in RUNTIME.glob('*/*.h'))
    build_time = max(headers_time, Path(cc).stat().st_mtime_ns)
    picker_art_time = (work / 'player_picker_art.h').stat().st_mtime_ns
    revive_art_time = (work / 'revive_prompt_art.h').stat().st_mtime_ns
    vk_time = max([shader_header.stat().st_mtime_ns] +
                  [header.stat().st_mtime_ns for header in (RUNTIME / 'gpu/vk').glob('*.h')])

    def compile_one(item):
        src, name, extra = item
        obj = objects_dir / (name + '.o')
        newer_than = max(build_time, src.stat().st_mtime_ns, vk_time if src.parent.name == 'vk' else 0)
        if name == 'rt_probe_coop_test':
            newer_than = max(newer_than, revive_art_time)
        if name == "rt_probe_player_picker":
            newer_than = max(newer_than, picker_art_time)
        if not obj.is_file() or obj.stat().st_mtime_ns < newer_than:
            temp = obj.with_suffix('.tmp')
            print(f'  {src.name}', flush=True)
            subprocess.run([cc, *FLAGS, *extra, *includes, '-c', str(src), '-o', str(temp)], check=True)
            temp.replace(obj)
        return str(obj)

    with ThreadPoolExecutor(max_workers=jobs) as jobs_pool:
        objects = list(jobs_pool.map(compile_one, inputs))
    exe = work / 'sm3dl.exe'
    temporary_exe = work / 'sm3dl-new.exe'
    subprocess.run([cc, '-static', '-Wl,--stack,33554432', '-o', str(temporary_exe), *objects,
                    str(sdk / 'Lib' / 'vulkan-1.lib'), str(sdk / 'Lib' / 'shaderc_shared.lib'),
                    '-pthread', '-lgdi32', '-lwinmm', '-lxinput9_1_0'], check=True)
    compiler_dll = sdk / 'Bin' / 'shaderc_shared.dll'
    target_dll = work / compiler_dll.name
    if not target_dll.is_file() or target_dll.stat().st_mtime_ns != compiler_dll.stat().st_mtime_ns:
        shutil.copy2(compiler_dll, target_dll)
    temporary_exe.replace(exe)
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data', type=Path, required=True, help='Folder with code.bin, exheader.bin and romfs.bin')
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build' / 'windows')
    parser.add_argument('--cc', default='gcc', help='Path to x64 MinGW-w64 gcc.exe')
    parser.add_argument('--jobs', type=int, default=min(5, os.cpu_count() or 1))
    parser.add_argument('--vulkan-sdk', type=Path, default=os.getenv('VULKAN_SDK'), help='Vulkan SDK directory')
    parser.add_argument('--debug', action='store_true',
                        help='Build with the crash trace ring and -O1 game code instead of the faster default')
    args = parser.parse_args()
    if sys.platform != 'win32':
        parser.error('Run this script with native Windows Python.')
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f'Compiler {args.cc} not found. Use MSYS2 UCRT64 GCC or pass --cc.')
    cc = os.path.abspath(cc)
    os.environ['PATH'] = os.path.dirname(cc) + os.pathsep + os.environ['PATH']
    if subprocess.check_output([cc, '-dumpmachine'], text=True).strip() != 'x86_64-w64-mingw32':
        parser.error(f'{cc} does not target native Windows x64')
    sdk_files = ('Bin/glslc.exe', 'Bin/shaderc_shared.dll', 'Lib/shaderc_shared.lib')
    if not args.vulkan_sdk or not all((args.vulkan_sdk / item).is_file() for item in sdk_files):
        parser.error('Install the Vulkan SDK with shaderc or point --vulkan-sdk to it.')
    data, work = args.data.resolve(), args.build_dir.resolve()
    try:
        generated = prepare_game(data, work)
        write_revive_art(data / 'romfs.bin', work / 'revive_prompt_art.h')
        write_picker_art(data / 'romfs.bin', work / 'player_picker_art.h')
        exe = compile_game(cc, generated, work, args.jobs, args.vulkan_sdk.resolve(),
                           'debug' if args.debug else 'fast')
    except subprocess.CalledProcessError as error:
        raise SystemExit(f'Windows build failed with exit code {error.returncode}.') from error
    print(f'Built {exe}\nRun: "{exe}" "{data}" "{work / "play"}"')


if __name__ == '__main__':
    main()
