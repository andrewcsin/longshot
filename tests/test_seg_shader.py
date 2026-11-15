"""Descriptors bound as pieces (Shader::RuntimeInfo::segmented, reports/2026-11-14-full-range-design.md section 4) through the
real back end, without game files or a GPU: tests/seg_shader_ir.cpp emits synthetic IR programs plain and with descriptors in
pieces and checks the segmented modules' structure; every module goes through spirv-val as CI validates the back end's (Vulkan
1.3, uniform buffer standard layout: the renderer's SPIR-V 1.6 on a device with every Vulkan 1.2 feature it has).

python -I -B tests/test_seg_shader.py --headers <SPIRV-Headers/include> --spirv-val spirv-val [--cxx clang++] [--jobs N]
    [--arch x86_64] [--base-tree <an older checkout or git archive>] [--keep <folder>] [--arm-e <folder>]

--base-tree builds the same fixture against that tree's back end (SEG_SHADER_BASE: plain programs only) and asserts every plain
module is byte for byte what this tree emits: with no descriptor in pieces nothing changed. --arch x86_64 compiles for Intel and
runs under Rosetta (macOS). --arm-e writes the GPU probe's arm E module and its bindings (JSON) to a folder.
Every module this tree emits must pass no pointer into a storage (or uniform) buffer descriptor array to a function
(array_pointer_calls): SPIRV-Cross's MSL passes such an element as the address of the pointer the array holds, which Metal refuses
(reports/2026-11-14-msl-arrayptr.md).
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}", "--spirv-val", "{spirv_val}"]
# (spirv-val: SPIRV-Tools comes with the Linux runner's packages, not on Windows)
RUN_ALL_SKIP = {"windows": "needs spirv-val: checked on Linux"}

ROOT = Path(__file__).resolve().parents[1]


# (MslArrayPtr) the ops array_pointer_calls follows: what makes a pointer from a pointer, and a call
OP_NAME, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_POINTER, OP_FUNCTION_CALL, OP_VARIABLE, OP_DECORATE = 5, 28, 29, 32, 57, 59, 71
POINTER_OPS = {65, 66, 67, 70, 83}   # (OpAccessChain, OpInBoundsAccessChain, OpPtrAccessChain, OpInBoundsPtrAccessChain, OpCopyObject)
OP_SELECT, OP_PHI = 169, 245


def array_pointer_calls(code):
    """(MslArrayPtr) Each OpFunctionCall argument that is a pointer into a storage or uniform buffer descriptor array: a variable of
    StorageBuffer or Uniform storage whose type is an array of Block or BufferBlock structs, or a pointer made from one (access
    chains, copies, selects, phis). -> [(callee's name, the array variable's name)]"""
    words = [int.from_bytes(code[i:i + 4], 'little') for i in range(0, len(code), 4)]
    names, pointers, arrays, blocks, root, calls = {}, {}, {}, set(), {}, []
    at = 5
    while at < len(words):
        count, op = words[at] >> 16, words[at] & 0xffff
        w = words[at + 1:at + count]
        if op == OP_NAME:
            names[w[0]] = b''.join(x.to_bytes(4, 'little') for x in w[1:]).split(b'\0')[0].decode()
        elif op == OP_DECORATE and w[1] in (2, 3):   # (Block, BufferBlock)
            blocks.add(w[0])
        elif op in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            arrays[w[0]] = w[1]
        elif op == OP_TYPE_POINTER:
            pointers[w[0]] = w[2]
        elif op == OP_VARIABLE and w[2] in (2, 12) and arrays.get(pointers.get(w[0])) in blocks:   # (Uniform, StorageBuffer)
            root[w[1]] = w[1]
        elif op in POINTER_OPS and w[2] in root:
            root[w[1]] = root[w[2]]
        elif op == OP_SELECT and (w[3] in root or w[4] in root):
            root[w[1]] = root.get(w[3], root.get(w[4]))
        elif op == OP_PHI and any(v in root for v in w[2::2]):
            root[w[1]] = next(root[v] for v in w[2::2] if v in root)
        elif op == OP_FUNCTION_CALL:
            calls += [(names.get(w[2], '%%%d' % w[2]), names.get(root[a], '%%%d' % root[a])) for a in w[3:] if a in root]
        at += max(count, 1)
    return calls


def build_fixture(cxx, flags, sources, exe, jobs):
    """One object a source, jobs at once, then linked (as nx2/test_depth_sample_types.py builds its fixture)"""
    (exe.parent / 'obj').mkdir()
    objs = [exe.parent / 'obj' / ('%03d.o' % i) for i in range(len(sources))]
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        list(pool.map(lambda job: subprocess.run([cxx, *flags, '-c', str(job[0]), '-o', str(job[1])], check=True),
                      zip(sources, objs)))
    subprocess.run([cxx, *flags, *map(str, objs), '-o', str(exe)], check=True)


def build_and_run(args, tree, folder, base):
    vk = tree / 'gpu/vk'
    sources = sorted({p for directory in ('eden/shader_recompiler/backend/spirv',
                      'eden/shader_recompiler/frontend/ir', 'eden/shader_recompiler/ir_opt', 'sirit/src')
                      for p in (vk / directory).rglob('*.cpp')})
    flags = ['-std=c++20', '-include', str(vk / 'compat' / 'longshot_env.h'), '-O1', '-w', '-D_CRT_SECURE_NO_WARNINGS',
             '-DVK_NO_PROTOTYPES', '-DMKWVK_INCLUDES=2']
    if base:
        flags.append('-DSEG_SHADER_BASE=1')
    if args.arch:
        flags += ['-arch', args.arch]
    for header in ('algorithm', 'cstdio', 'cstdlib', 'cstring', 'functional', 'string', 'vector'):
        flags += ['-include', header]
    flags += ['-I' + str(p) for p in (vk / 'compat', tree / 'gpu/compat', vk / 'eden', tree / 'gpu/third_party/suyu',
                                      vk / 'sirit/include', vk / 'sirit/src', args.headers)]
    exe = folder / 'fixture.exe'
    build_fixture(args.cxx, flags, [ROOT / 'tests/seg_shader_ir.cpp', *sources], exe, args.jobs)
    modules = folder / 'modules'
    run = [str(exe), str(modules)]
    if args.arch and sys.platform == 'darwin':
        run = ['arch', '-' + args.arch, *run]
    # (a clean environment for the translator's switches: RX_VK_* and EDEN_* change what it emits)
    env = {k: v for k, v in os.environ.items() if not k.startswith(('RX_', 'EDEN_'))}
    emitted = subprocess.run(run, capture_output=True, text=True, env=env)
    print(emitted.stdout, end='', flush=True)
    print(emitted.stderr, end='', flush=True)
    return emitted, modules


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', default='clang++')
    parser.add_argument('--headers', type=Path, required=True)
    parser.add_argument('--spirv-val', default='spirv-val')
    parser.add_argument('--jobs', type=int, default=os.cpu_count() or 2)
    parser.add_argument('--arch', default=None)
    parser.add_argument('--base-tree', type=Path, default=None)
    parser.add_argument('--keep', type=Path, default=None)
    parser.add_argument('--arm-e', type=Path, default=None)
    args = parser.parse_args()
    failures = []
    with tempfile.TemporaryDirectory(prefix='seg-shader-') as temp:
        folder = Path(temp).resolve()
        (folder / 'tree').mkdir()
        emitted, modules = build_and_run(args, ROOT, folder / 'tree', False)
        if emitted.returncode:
            failures.append('fixture exit %d' % emitted.returncode)
        spvs = sorted(modules.glob('*.spv'))
        for spv in spvs:
            # (the renderer's target: Vulkan 1.3 with every 1.2 feature the GPU has, uniformBufferStandardLayout among them, as
            # .forgejo/workflows/ci.yml validates the back end's modules)
            result = subprocess.run([args.spirv_val, '--target-env', 'vulkan1.3', '--uniform-buffer-standard-layout', str(spv)],
                                    capture_output=True, text=True)
            print(spv.name, 'sha256', hashlib.sha256(spv.read_bytes()).hexdigest(), 'spirv-val', result.returncode, flush=True)
            if result.returncode:
                print(result.stdout, result.stderr, flush=True)
                failures.append(spv.name + ': spirv-val')
        if not any(p.name.startswith('seg-') for p in spvs):
            failures.append('no segmented module')
        # (MslArrayPtr) no module passes a pointer into a storage buffer descriptor array to a function
        passing = {spv.name: array_pointer_calls(spv.read_bytes()) for spv in spvs}
        for name, calls in passing.items():
            if calls:
                print('%s: %d calls pass a pointer into a buffer array: %s' % (
                    name, len(calls), ', '.join(sorted({'%s(%s)' % c for c in calls}))), flush=True)
                failures.append('%s: %d calls pass a pointer into a storage buffer array' % (name, len(calls)))
        print('array pointers: %d of %d modules pass no pointer into a buffer descriptor array to a function' % (
            sum(not c for c in passing.values()), len(passing)), flush=True)
        if args.base_tree:
            (folder / 'base').mkdir()
            base_emitted, base_modules = build_and_run(args, args.base_tree.resolve(), folder / 'base', True)
            if base_emitted.returncode:
                failures.append('base fixture exit %d' % base_emitted.returncode)
            plain = sorted(base_modules.glob('plain-*.spv'))
            if not plain:
                failures.append('the base tree emitted no plain module')
            same = 0
            for spv in plain:
                ours = modules / spv.name
                if not ours.exists() or ours.read_bytes() != spv.read_bytes():
                    failures.append(spv.name + ': not byte for byte the base tree\'s')
                else:
                    same += 1
            print('base tree %s: %d of %d plain modules byte-identical' % (args.base_tree, same, len(plain)), flush=True)
            if args.keep:
                shutil.copytree(base_modules, args.keep / 'base-modules', dirs_exist_ok=True)
        if args.keep:
            shutil.copytree(modules, args.keep / 'modules', dirs_exist_ok=True)
        if args.arm_e and (modules / 'arm-e.spv').exists():
            args.arm_e.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(modules / 'arm-e.spv', args.arm_e / 'arm-e.spv')
            line = next(text for text in emitted.stdout.splitlines() if text.startswith('ARM_E '))
            abi: dict[str, int | str] = {k: int(v) for k, v in (field.split('=') for field in line.split()[1:])}
            abi.update({'module': 'arm-e.spv', 'sha256': hashlib.sha256((modules / 'arm-e.spv').read_bytes()).hexdigest(),
                        'entry_point': 'main', 'descriptor_set': 0, 'push_constant_bytes': 0,
                        'uniform': 'binding uniform_binding: a uniform buffer, uint words at words_offset, uint mode at mode_offset',
                        'segmented': 'binding segmented_binding: an array of pieces storage buffers, each a whole number of 16 bytes '
                                     'but the last; word w is in the piece the pieces\' lengths summed in order reach',
                        'out': 'binding out_binding: one storage buffer',
                        'behaviour': 'w = WorkgroupId.x * local_size_x + LocalInvocationId.x; for w < words: mode 0: out[w] = '
                                     'segmented word w; mode 1: segmented word w = out[w]'})
            (args.arm_e / 'arm-e.json').write_text(json.dumps(abi, indent=2, sort_keys=True) + '\n', encoding='utf-8')
            print('arm E module and bindings in', args.arm_e, flush=True)
    if failures:
        raise SystemExit('FAIL: ' + '; '.join(failures))
    print('PASS: segmented descriptors through the real back end; every module validates')


if __name__ == '__main__':
    main()
