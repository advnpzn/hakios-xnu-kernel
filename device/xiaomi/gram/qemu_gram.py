#!/usr/bin/env python3
"""Run an existing private Gram product on QEMU virt. No phone or UFS I/O."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import build
from configure import DARWIN_STAGES, METAL_STAGE, NAME, require
import metal
import volumes

ROOT = build.ROOT
CONTAINERS = ('System', 'OS', 'App')
BUNDLE = 'lib/ArcturusEngine.bundle/'
FAILURE = r'panic\(|firmware preflight stopped|Data initialization stopped|exec /sbin/launchd: error'
FINISHED = 'storage: QEMU Metal probes finished'
SPRINGBOARD = r'SpringBoard\[[0-9]+\]'


def product(path, probe):
    manifest = json.loads((path / 'manifest.json').read_bytes())
    profile = manifest['profile']
    require(profile['product'] == NAME and profile['soc'] == 'sm7125' and profile['stage'] in DARWIN_STAGES and
            manifest['selection'] == build.selection(profile) and manifest['identity'] == 'local',
            'expected a private Gram Darwin product')
    active = profile['stage'] == METAL_STAGE
    require(active or not probe, 'the probes require darwin_metal')
    if active:
        require(profile['metal']['chip'] == '0x06010800' and profile['metal']['principal'] == 'ArcturusDevice',
                'expected the A618 Metal product')
    for name in ('kernel', 'console.apfs'):
        f = path / name
        require(f.is_file() and not f.is_symlink() and 0 < f.stat().st_size < 128 << 20 and
                hashlib.sha256(f.read_bytes()).hexdigest() == manifest['sha256'][name], name + ' changed since build')
    return profile


def disk(path, source, images, reader):
    """Only boot a fresh concatenation of the exact three containers we just checked."""
    files = [images / (name + '.apfs') for name in CONTAINERS]
    blocks = [volumes.superblock(f) for f in files]
    require(len({uid for _, uid in blocks}) == 3, 'duplicate APFS containers')
    volumes.verify_files(source, images, reader)
    for name, f in zip(CONTAINERS[1:], files[1:]):
        info = subprocess.check_output([reader, 'info', f], timeout=60)
        require(re.search(rb'\[0\] ' + name.encode() + rb'\s+role ', info), 'wrong APFS container for ' + name)
    with path.open('xb', buffering=0) as target:
        for f, (count, _) in zip(files, blocks):
            size = count * volumes.BLOCK
            start = target.tell()
            with f.open('rb', buffering=0) as src:
                # Linux can share extents on copy-on-write filesystems. Fall back to a regular copy.
                while hasattr(os, 'copy_file_range') and src.tell() < size:
                    try:
                        if not os.copy_file_range(src.fileno(), target.fileno(), size - src.tell()):
                            break
                    except OSError:
                        break
                shutil.copyfileobj(src, target, volumes.COPY)
            require(target.tell() - start == size, 'container changed while preparing QEMU disk')


def probe_root(env, tmp, root, reader, profile, source):
    """Copy verified files out of the production md0. Never change md0 or a restore file."""
    def read(image, path):
        return subprocess.check_output([reader, 'cat', image, '/' + path], timeout=60)

    for name in ('stock-files', 'stock-apps', 'var.skel'):
        (tmp / name).write_bytes(read(root, 'etc/' + name))
    files = ['fw/' + name for name in build.GPU_FILES] + [BUNDLE + name for name in ('ArcturusEngine', 'Info.plist')]
    (tmp / 'fw').mkdir()
    for name in files:
        data = read(root, name)
        require(hashlib.sha256(data).hexdigest() == profile['metal']['sha256'][name], 'wrong ' + name)
        (tmp / name.removeprefix(BUNDLE)).write_bytes(data)
    metal.check_bundle((tmp / 'ArcturusEngine').read_bytes(), (tmp / 'Info.plist').read_bytes())
    require(hashlib.sha256(metal.preflight(source)).hexdigest() == profile['metal']['quartzcore_sha256'],
            'the product was built with different QuartzCore shaders')
    subprocess.run(['bash', 'darwin/userland/arcturus.sh', '--qemu-a618-probes'], cwd=ROOT,
                   env=dict(env, OBJ=str(tmp)), check=True)
    output = tmp / 'probe.apfs'
    subprocess.run(['tools/qemu-root.sh', output, '--disk-metal-probe', tmp], cwd=ROOT, env=env, check=True)
    for name in ('metal_probe', 'metal_model'):
        require(read(output, 'sbin/' + name) == (tmp / name).read_bytes(), 'missing ' + name)
    require(read(output, BUNDLE + 'ArcturusEngine') == (tmp / 'ArcturusEngine').read_bytes(), 'bundle changed')
    return output


def check_log(text, probe, active):
    require('storage: QEMU, read-only virtio disk and volatile Data' in text, 'Darwin mounts did not finish')
    require(not re.search(FAILURE, text), 'guest stopped during boot, see serial.log')
    if active:
        require('storage: A618 unavailable, leaving Metal discovery off' in text and
                'Metal discovery enabled' not in text, 'unexpected real GPU discovery on virt')
    if probe:
        exits = re.findall(r'fork: child (\d+) ran it and exited with (\d+)', text)
        require(FINISHED in text and len(exits) == 2 and exits[0][0] != exits[1][0] and
                all(code == '0' for _, code in exits) and 'metal-check: PASS' in text and 'metal-model: PASS' in text,
                'Metal tests failed, see serial.log')
    else:
        require("storage: executing the restore volume's /sbin/launchd" in text and
                re.search(SPRINGBOARD, text), 'no SpringBoard process log observed')


def run(args):
    profile = product(args.product, args.probe)
    active = profile['stage'] == METAL_STAGE
    args.out.mkdir(parents=True)
    require(',' not in str(args.out), 'QEMU disk paths cannot contain commas')
    env = dict(os.environ, IDENTITY=str(args.source / 'DeviceTree.bin'), QEMU_MEMORY='5G', QEMU_PAYLOAD_BASE='0x80000000')
    for name in ('HAKIOS_DEVICES', 'LOADER_OUT', 'LOADER_CFLAGS'):
        env.pop(name, None)
    with tempfile.TemporaryDirectory(dir=args.out) as work:
        tmp, serial = Path(work), args.out / 'serial.log'
        drive = tmp / 'virt.img'
        disk(drive, args.source, args.images, args.apfs_tool)
        root = args.product / 'console.apfs'
        if args.probe:
            root = probe_root(env, tmp, root, args.apfs_tool, profile, args.source)
        flags = 'rd=md0 ufs=0 systrace=0 hakios_watchdog=120 hakios_driverkit=1 virtio_input=1 '
        flags += 'gpu=1 metal=1 metal_all=1 metal_strict=1' if active else 'gpu=0 metal=0'
        until = FAILURE + '|' + (FINISHED if args.probe else SPRINGBOARD)
        subprocess.run(['tools/qemu-kernel.sh', '--disk', drive, '--ramdisk', root, '--cpus', '4', '--quiet',
                        '--no-devices', '--boot-args', flags, '--until', until, '--seconds', str(args.seconds),
                        '--qemu', '-nic none -device virtio-keyboard-device -device virtio-tablet-device',
                        '--log', serial, '--screen', args.out / 'screen.png', args.product / 'kernel'],
                       cwd=ROOT, env=env, check=True)
        text = serial.read_text(errors='replace')
        check_log(text, args.probe, active)
        print('Darwin plug-in and A618 packet model passed' if args.probe else 'Observed a SpringBoard process log')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--product', required=True, type=Path, help='private darwin or darwin_metal boot directory')
    parser.add_argument('--source', required=True, type=Path, help='unpacked iPhone12,1 27.2 directory')
    parser.add_argument('--images', required=True, type=Path, help='System, OS and App from volumes.py pack')
    parser.add_argument('--apfs-tool', default='apfs-tool')
    parser.add_argument('--out', required=True, type=Path, help='new private log directory')
    parser.add_argument('--probe', action='store_true', help='run two isolated Metal checks before launchd, then stop')
    parser.add_argument('--seconds', default=400, type=int)
    args = parser.parse_args()
    os.umask(0o077)
    try:
        for name in ('product', 'source', 'images', 'out'):
            setattr(args, name, getattr(args, name).absolute())
        require(args.seconds > 0, 'expected a positive time limit')
        run(args)
    except (KeyError, ValueError, OSError, subprocess.SubprocessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
