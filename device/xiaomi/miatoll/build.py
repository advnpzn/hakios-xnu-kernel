#!/usr/bin/env python3
"""Build one Xiaomi Miatoll RAM diagnostic or validate all model and panel selections."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BOOT = ROOT / 'arch/arm64/boot'
sys.path[:0] = [str(HERE), str(ROOT / 'tools'), str(BOOT)]

import boards  # noqa: E402
import defconfig  # noqa: E402
import devicetree  # noqa: E402
import image  # noqa: E402
import mkboot  # noqa: E402
from configure import BENCH_CPUS, DATA, PRODUCT, STAGES, package, require, select, verify_mu  # noqa: E402

NAME = DATA['family']
DEFAULT_OUT = ROOT / 'out/target/product' / NAME
FRAGMENTS = 'bringup ' + str(HERE / 'diagnostic.config')
HEADERS = ('board_table.h', 'platforms.h', 'user_boards.h', 'kconfig.h')


def selection(profile):
    return "m{model}_{panel}_{stage}".format(**profile)


def environment(profile, packages):
    env = os.environ.copy()
    # The selected package, identity and memory layout are a unit. Never pick
    # up an earlier loader, a phone identity or an unrelated board directory.
    for key in ('LOADER_IDENTITY', 'LOADER_BUILD_CONFIG', 'LOADER_CFLAGS', 'LOADER_OUT',
                'LOADER_HEADERS', 'BUILD_CONFIG', 'IDENTITY', 'IOS', 'KERNEL', 'MAKEFLAGS', 'MFLAGS'):
        env.pop(key, None)
    tree = Path(env.get('XNU_SRC', ROOT.parent / 'xnu-miatoll')).resolve()
    deps = Path(env.get('XNUDEPS', str(tree) + '-deps')).resolve()
    env.update(HAKIOS_BOARD=profile['family'], HAKIOS_DEVICES=str(packages.resolve()),
               KCONFIG_FRAGMENTS=FRAGMENTS, KERNEL_CONFIG='DEVELOPMENT', TOOLCHAIN='llvm',
               XNU_SRC=str(tree), XNUDEPS=str(deps))
    return env


def run(env, *command, log=None):
    if log is None:
        return subprocess.check_output(command, cwd=ROOT, env=env, text=True)
    with log.open('w') as stream:
        result = subprocess.run(command, cwd=ROOT, env=env, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise ValueError(f'{command[0]} failed ({result.returncode}), see {log}')


def read_package(profile, directory):
    """Verify the actual search path of both imported readers, including shadowing."""
    previous = os.environ.get('HAKIOS_DEVICES')
    os.environ['HAKIOS_DEVICES'] = str(directory.parent)
    try:
        matches = [p for p in boards.board_files() if p.parent.name == NAME]
        require(matches == [directory / 'board.dts'], 'another package shadows this selection')
        _, table = boards.load()
        board = table[NAME]
        require(board['boot']['cpus'] == BENCH_CPUS.get(profile['stage'], 1), 'wrong processor count')
        require(board['soc'] == profile['soc'] and board['description'] == profile['description'] and
                board['features'] == profile['features'] and board['boot']['fastboot_product'] == profile['product']
                and boards.boot_arguments(board) == profile['bootargs'], 'board selection was lost')
        require(mkboot.uefi_board(NAME) == (NAME, board['uefi']), 'UEFI packer selected another board')
        require('storage' not in board, 'diagnostics cannot include a writable partition')
        return board
    finally:
        if previous is None:
            del os.environ['HAKIOS_DEVICES']
        else:
            os.environ['HAKIOS_DEVICES'] = previous


def boot_line(board):
    """Use phone_first with only the board's explicit diagnostic overrides."""
    args = defconfig.arguments(PRODUCT['default_defconfig'])
    for token in boards.boot_arguments(board):
        args[defconfig.key(token)] = token
    for key in ('cpus', 'ufs', 'rtc', 'cpufreq', 'thermal', 'rd', 'loader_return_after'):
        require(key in args, f'missing {key}')
    require({f'cpus={board["boot"]["cpus"]}', 'ufs=0', 'rtc=0', 'cpufreq=0', 'thermal=1', 'rd=md0', 'loader_return_after=14'}
            <= set(args.values()), 'unexpected RAM diagnostic defaults')
    return ' '.join(args.values())


def check_headers(profile, path):
    contents = (path / 'board_table.h').read_text()
    records = [r for r in contents.split('\n\t\t.name = "')[1:] if r.startswith(f'{NAME}",')]
    features = ' | '.join('HAKIOS_HAS_' + name.upper().replace('-', '_') for name in profile['features'])
    require(len(records) == 1 and f'.description = "{profile["description"]}",' in records[0] and
            '.features = ' + (features or '0') + ',' in records[0], 'wrong generated board row')
    require((path / 'platforms.h').read_text().count('&platform_' + NAME + ',') == 1, 'wrong platform count')
    config = (path / 'kconfig.h').read_text()
    for setting in ('QCOM_UFS 0', 'QCOM_THERMAL 1', 'VIRTIO_BLK 1', 'VIRTIO_INPUT 1', 'VIRTIO_SOUND 1'):
        require('#define CONFIG_' + setting + '\n' in config, f'expected CONFIG_{setting}')


def loader_flags(profile):
    boot, display = PRODUCT['boot'], PRODUCT['display']
    return ' '.join(('-Werror', '-DLOADER_RAM_ONLY=1', f'-DRAM_PLATFORM=platform_{NAME}',
                     f'-DRAM_SELECTION={selection(profile)}', f'-DRAM_WIDTH={display["width"]}',
                     f'-DRAM_HEIGHT={display["height"]}', f'-DRAM_STRIDE={display["stride"]}',
                     f'-DPAYLOAD_BASE={boot["payload_base"]}ULL', f'-DPAYLOAD_MAX_SIZE={boot["payload_size"]}ULL'))


def build_loader(profile, dest, env):
    identity = dest / 'placeholder.h'
    identity.write_text(run(env, sys.executable, BOOT / 'mkidentity.py', '--placeholder'))
    headers = dest / 'headers'
    loader_env = dict(env, LOADER_OUT=str(dest), LOADER_HEADERS=str(headers),
                      LOADER_CFLAGS=loader_flags(profile), LOADER_IDENTITY=str(identity))
    run(loader_env, BOOT / 'build.sh', log=dest / 'loader.log')
    check_headers(profile, headers)
    data = (dest / 'loader.efi').read_bytes()
    pe = struct.unpack_from('<I', data, 60)[0]
    require(data[:2] == b'MZ' and data[pe:pe + 6] == b'PE\0\0\x64\xaa' and
            struct.unpack_from('<H', data, pe + 24 + 68)[0] == 10 and
            image.loader_identity(data) == 'placeholder' and selection(profile).encode() + b'\0' in data and
            b'RAM diagnostics only' in data, 'expected a selected, placeholder ARM64 EFI application')
    return data


def build_kernel(profile, dest, env):
    tree, deps = Path(env['XNU_SRC']), Path(env['XNUDEPS'])
    # Keep this product separate from any tree containing non-source firmware.
    fw = tree / 'bsd/dev/board/focaltech_fw.h'
    if fw.exists():
        stub = run(env, 'bash', '-ec', 'source kernel/lib.sh; focaltech_stub')
        require(fw.read_text() == stub, 'use a separate XNU_SRC without touch firmware')
    require(not (deps / 'build/ath11k/out/ath11k.o').exists(), 'use a separate XNUDEPS without a Wi-Fi object')
    run(env, 'make', 'kernel-check', log=dest / 'kernel.log')
    require((deps / 'warnings-ours.txt').read_bytes() == b'', 'see warnings-ours.txt in XNUDEPS')
    for header in HEADERS:
        expected = (dest / 'headers' / header).read_bytes()
        require((deps / 'boards' / header).read_bytes() == expected, f'builds disagree on {header}')
        if header in ('board_table.h', 'kconfig.h'):
            require((tree / 'bsd/dev/board' / header).read_bytes() == expected, f'kernel did not use {header}')
    kernel = tree / 'BUILD/obj/mach.development.bcm2837'
    data = kernel.read_bytes()
    require(struct.unpack_from('<II', data) == (0xfeedfacf, 0x0100000c) and
            profile['description'].encode() + b'\0' in data, 'wrong ARM64 XNU kernel')
    shutil.copyfile(kernel, dest / 'kernel')
    return data


def check_uefi(profile, path, env):
    files = [path / name for name in mkboot.UEFI_FILES]
    for item in files:
        require(item.is_file(), f'missing {item}, see Documentation/porting.md step 2')
    # A DTB can confirm the SoC and overlay. It cannot confirm the installed LCD
    # or distinguish the three curtana retail models. Never publish its contents.
    source = run(env, 'dtc', '-q', '-I', 'dtb', '-O', 'dts', files[2])
    roots = [node.props for node in devicetree.parse_dts(source).children if node.name == '/']
    require(len(roots) == 1, 'ambiguous firmware device tree')
    require(devicetree.cells(roots[0].get('qcom,msm-id')) == profile['msm_id'] and
            devicetree.cells(roots[0].get('qcom,board-id')) ==
            [int(profile['board_id'], 0), profile['revision']], 'wrong UEFI SoC or board ID')
    return tuple(item.read_bytes() for item in files)


def payload(dest, name, entries):
    data = image.payload_pack(entries)
    room = int(PRODUCT['boot']['payload_size'], 0)
    if name == 'run.bin':
        room -= 0x100000  # src/download.c reserves the last MiB
    require(len(data) <= room and image.payload_entries(data) == entries, f'invalid or oversized {name}')
    (dest / name).write_bytes(data)
    return data


def finish(dest, profile, files, cmdline, variant, archive):
    revision = image.git_says('rev-parse', 'HEAD')
    hashes = {name: image.sha256((dest / name).read_bytes()) for name in files}
    manifest = dict(source=revision or None, dirty=bool(image.git_says('status', '--porcelain')),
                    profile=profile, selection=selection(profile), variant=variant, cmdline=cmdline,
                    identity='placeholder', sha256=hashes)
    (dest / 'manifest.json').write_text(json.dumps(manifest, sort_keys=True, indent=2) + '\n')
    files = [*files, 'manifest.json']
    (dest / 'SHA256SUMS').write_text(''.join(f'{image.sha256((dest / f).read_bytes())}  {f}\n' for f in files))
    if archive:
        require('boot.img' not in files, 'UEFI is local and must stay outside product archives')
        with zipfile.ZipFile(dest / f'hakios-{NAME}-{selection(profile)}.zip', 'w', zipfile.ZIP_DEFLATED) as bundle:
            for name in [*files, 'SHA256SUMS']:
                bundle.write(dest / name, name)


def build(profile, options):
    base = options.out.resolve() / '{model}-{panel}'.format(**profile) / profile['stage']
    pkg = package(profile, base / 'packages')
    env = environment(profile, pkg.parent)
    board = read_package(profile, pkg)
    run(env, 'tools/boards.py', 'check')
    cmdline = boot_line(board)
    kind = 'headers' if options.headers_only else 'efi' if options.loader_only else 'boot' if options.uefi else 'ram'
    dest = base / kind
    dest.mkdir(parents=True, exist_ok=True)
    print(f'{selection(profile)}  {profile["sku"]}  {dest}', flush=True)
    if options.headers_only:
        run(env, 'tools/gen_headers.py', '--out', dest)
        check_headers(profile, dest)
        return
    firmware = check_uefi(profile, options.uefi.resolve(), env) if options.uefi else None
    # A failed build must not leave a marked complete result containing a mixture
    # of old and new files. Publish the checksum list last.
    (dest / 'SHA256SUMS').unlink(missing_ok=True)
    loader = build_loader(profile, dest, env)
    usb = payload(dest, 'usb.bin', [('loader.efi', loader), ('usb', b'1\0')])
    files = ['loader.efi', 'usb.bin']
    if not options.loader_only:
        kernel = build_kernel(profile, dest, env)
        extra = ['--bench'] if profile['stage'] in BENCH_CPUS else []
        run(env, 'tools/qemu-root.sh', dest / 'console.apfs', *extra, log=dest / 'root.log')
        payload(dest, 'run.bin', [('kernel', kernel), ('ramdisk', (dest / 'console.apfs').read_bytes()),
                                  ('cmdline', cmdline.encode() + b'\0')])
        files += ['kernel', 'console.apfs', 'run.bin']
    if firmware:
        fd, shim, dtb = firmware
        data = mkboot.pack(shim, fd, dtb, usb, board['uefi'])
        require(image.boot_image_payload(data) == (shim + fd, usb, dtb), 'boot.img round trip failed')
        (dest / 'boot.img').write_bytes(data)
        files.append('boot.img')
    finish(dest, profile, files, cmdline, options.variant, options.zip)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--model', default=os.environ.get('MODEL'), help='Mu model, SKU or unambiguous product')
    parser.add_argument('--panel', default=os.environ.get('PANEL'), choices=DATA['panels'])
    parser.add_argument('--stage', choices=STAGES, default=os.environ.get('MIATOLL_STAGE', 'first'))
    parser.add_argument('--variant', choices=['user', 'userdebug', 'eng'], default='userdebug')
    parser.add_argument('--out', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--mu-dsc', type=Path, help='check model and SKU mapping against miatoll.dsc')
    parser.add_argument('--uefi', type=Path, help='build a local boot.img with this Mu port')
    parser.add_argument('--zip', action='store_true', help='archive the open RAM diagnostic artifacts')
    parser.add_argument('--matrix', action='store_true', help='all model and panel pairs, no UEFI')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--headers-only', action='store_true')
    mode.add_argument('--loader-only', action='store_true')
    args = parser.parse_args()
    if args.uefi and (args.matrix or args.headers_only or args.loader_only or args.zip):
        parser.error('--uefi needs one complete local build without --zip')
    if args.zip and (args.loader_only or args.headers_only):
        parser.error('--zip needs a full diagnostic build')
    try:
        if args.mu_dsc:
            verify_mu(args.mu_dsc)
        if args.matrix:
            require(not args.model and not args.panel, '--matrix cannot also choose a single model or panel')
            require(args.stage in ('first', 'probe'), 'choose one model and panel for light and benchmarks')
            pairs = [(row['model'], panel) for row in DATA['models'] for panel in DATA['panels']]
        else:
            require(args.model and args.panel, 'select MODEL and PANEL. Run device/xiaomi/miatoll/configure.py --list')
            pairs = [(args.model, args.panel)]
        profiles = [select(model, panel, args.stage) for model, panel in pairs]
        args.out.mkdir(parents=True, exist_ok=True)
        with (args.out / '.build.lock').open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            for profile in profiles:
                build(profile, args)
        print(f'Validated {len(profiles)} Miatoll selection(s).')
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
