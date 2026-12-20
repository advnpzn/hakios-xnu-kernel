#!/usr/bin/env python3
"""Build a diagnostic or private UFS boot image for a POCO M2 Pro with its gram package."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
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
import metal  # noqa: E402
import storage  # noqa: E402
import thermal_profile  # noqa: E402
import xpc_trust  # noqa: E402
from configure import (BENCH_CPUS, DARWIN_STAGES, DISK_STAGES, GPU_STAGES, LOCAL_STAGES, LOC_STAGES, METAL_STAGE,  # noqa: E402
                       NAME, PRODUCT, RADIO_STAGES, STAGES, STORAGE_STAGES, TOUCH_STAGES, require, select, verify_mu)

DEFAULT_OUT = ROOT / 'out/target/product' / NAME
FRAGMENTS = 'bringup ' + str(HERE / 'diagnostic.config')
HEADERS = ('board_table.h', 'platforms.h', 'user_boards.h', 'kconfig.h')
SETUP_TRACE = 'SpringBoard,backboardd,Setup'


def selection(profile):
    return "{product}_{panel}_{stage}".format(**profile)


def kernel_config(stage):
    value = os.environ.get('GRAM_KERNEL_CONFIG', 'DEVELOPMENT')
    require(value == 'DEVELOPMENT' or (stage == METAL_STAGE and value == 'RELEASE'),
            'expected DEVELOPMENT or, for darwin_metal, RELEASE')
    return value


def environment(profile, packages):
    env = os.environ.copy()
    # The selected package, identity and memory layout are a unit. Never pick
    # up an earlier loader, a phone identity or an unrelated board directory.
    for key in ('LOADER_IDENTITY', 'LOADER_BUILD_CONFIG', 'LOADER_CFLAGS', 'LOADER_OUT',
                'LOADER_HEADERS', 'BUILD_CONFIG', 'IDENTITY', 'IOS', 'KERNEL', 'MAKEFLAGS', 'MFLAGS',
                'HAKIOS_XPC_RESTORE'):
        env.pop(key, None)
    tree = Path(env.get('XNU_SRC', ROOT.parent / 'xnu-gram')).resolve()
    deps = Path(env.get('XNUDEPS', str(tree) + '-deps')).resolve()
    env.update(HAKIOS_BOARD=NAME, HAKIOS_DEVICES=str(packages.resolve()),
               KCONFIG_FRAGMENTS=FRAGMENTS, KERNEL_CONFIG=kernel_config(profile['stage']), TOOLCHAIN='llvm',
               XNU_SRC=str(tree), XNUDEPS=str(deps))
    if profile['stage'] == METAL_STAGE:
        env['KCONFIG_FRAGMENTS'] += ' ' + str(HERE / 'metal.config')
    return env


def run(env, *command, log=None):
    if log is None:
        return subprocess.check_output(command, cwd=ROOT, env=env, text=True)
    with log.open('w') as stream:
        result = subprocess.run(command, cwd=ROOT, env=env, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise ValueError(f'{command[0]} failed ({result.returncode}), see {log}')


def package_dir():
    """Refuse shadowed packages even if the normal lookup would select one."""
    paths = [boards.DEVICES, boards.ROOT / boards.OLD_DEVICES, *boards.MORE_DEVICES, *boards.environment_devices()]
    found = {(Path(d) / NAME).resolve() for d in paths if (Path(d) / NAME / 'board.dts').is_file()}
    require(found, f'missing {NAME} package. Run make device DEVICE={NAME} or set HAKIOS_DEVICES')
    require(len(found) == 1, f'another package shadows {NAME}. Use one source at a time')
    directory = found.pop()
    require(directory.name == NAME and (directory / 'soc.dtsi').is_file(), 'incomplete board package')
    return directory


def read_package(profile, directory):
    """Use the same kernel and loader readers as the other products."""
    require(directory == package_dir(), 'wrong board directory')
    socs, table = boards.load()
    board = table[NAME]
    require(board['soc'] == profile['soc'] and board['description'] == profile['description'] and
            board['boot']['fastboot_product'] == NAME and board['boot']['cpus'] == 1, 'wrong board identity')
    require(mkboot.uefi_board(NAME) == (NAME, board['uefi']), 'UEFI packer selected another board')
    require(board['loader']['fb_base'] == int(PRODUCT['framebuffer'], 0) and
            board['uefi']['header_version'] == PRODUCT['boot']['header_version'], 'wrong firmware layout')
    if profile['stage'] in DISK_STAGES:
        profile['storage'] = storage.check_window(board.get('storage'))
    else:
        require('storage' not in board, 'only a disk build uses a private storage package')
    require({'buttons-pmic', 'backlight-wled5', 'battery-pm6150', 'touch-ft8756'} <= set(board['features']) and
            board['backlight']['type'] == 'pm6150l-wled' and 'qcom_pon_gen2_channel' in board['loader']
            and 'qcom_restart_reason' in board['loader'], 'install the matching devices revision')
    if profile['stage'] in STORAGE_STAGES:
        label = board['boot'].get('system_partition')
        require(label and label == 'userdata', 'expected the Gram system partition from the devices branch')
        profile['system_partition'] = label
    if profile['stage'] in RADIO_STAGES:
        level, _ = RADIO_STAGES[profile['stage']]
        require('modem-sm7125' in board['features'] and
                (profile['stage'] not in LOC_STAGES or 'gnss-qmi-loc' in board['features']) and
                (level < 4 or 'wifi-wcn3990' in board['features']), 'install a matching SM7125 radio package')
        profile['modem'] = board['mpss_pas']
    if profile['stage'] in GPU_STAGES or profile['stage'] == METAL_STAGE:
        require('gpu-a618' in board['features'], 'install a matching A618 package')
        require('gpu-a660' not in board['features'], 'conflicting GPU profiles')
    if profile['stage'] == METAL_STAGE:
        profile['kernel_config'] = kernel_config(profile['stage'])
        # The GPU uses SMMU-translated pages, not the low DMA pool. The one
        # fixed reservation (signed ZAP) must stay outside the extra VM banks.
        pas = board['gpu_pas']
        require(pas['memory_size'] == 8192 and
                pas['memory'] + pas['memory_size'] <= int(PRODUCT['boot']['extra_ram_start'], 0),
                'unsafe A618 PAS reservation')
    profile['features'] = board['features']
    if profile['stage'] == METAL_STAGE:
        cpu = socs[NAME].get('cpufreq', {})
        require(board.get('thermal', {}).get('thermistors') and 'battery-pm6150' in board['features'],
                'refresh the Gram package and private storage overlay with the board cooling profile')
        require('cpufreq-epss' in board['features'] and cpu.get('block') == 'osm' and
                cpu.get('domain_cores') == [6, 2] and cpu.get('domains') == [0x18323000, 0x18325800],
                'install the Gram OSM board package')
    profile['package'] = {name: image.sha256((directory / name).read_bytes()) for name in ('board.dts', 'soc.dtsi')}
    return board


def first_boot(stage):
    choice = os.environ.get('GRAM_FIRST_BOOT', '0')
    require(choice in ('0', '1') and (choice == '0' or stage == METAL_STAGE),
            'GRAM_FIRST_BOOT=1 requires the timed Gram Metal image')
    return choice == '1'


def manual_boot(stage):
    choice = os.environ.get('GRAM_MANUAL_BOOT', '0')
    require(choice in ('0', '1') and (choice == '0' or
            (stage == METAL_STAGE and not first_boot(stage))),
            'GRAM_MANUAL_BOOT=1 requires darwin_metal without GRAM_FIRST_BOOT')
    return choice == '1'


def boot_line(board, stage='first'):
    """Keep a single device description. Enable each trial only in its boot arguments."""
    require(stage in STAGES, 'unknown diagnostic stage')
    poll = os.environ.get('GRAM_UFS_POLL_US', '0')
    require(poll == '0' or (poll in ('2500', '3000') and stage == METAL_STAGE and os.environ.get('GRAM_IO_CHECK') == '1'),
            'GRAM_UFS_POLL_US must be 0 or, for darwin_metal with GRAM_IO_CHECK=1, 2500 or 3000')
    args = defconfig.arguments(PRODUCT['default_defconfig'])
    required = {'rd=md0', 'vtimer_intid=19', 'fbwidth=0', 'fbheight=0', 'bootcpu=7',
                'ufs=0', 'rtc=0', 'cpufreq=0', 'thermal=1', 'loader_return_after=14'}
    require(set(boards.boot_arguments(board)) == required, 'unexpected RAM diagnostic defaults')
    for token in boards.boot_arguments(board, STAGES[stage]):
        args[defconfig.key(token)] = token
    # phone_first includes debug. Keep the timed console on diagnostic boots,
    # but avoid tracing failed syscalls or scrolling the panel during iOS startup.
    args['systrace'] = 'systrace=0'
    trace = os.environ.get('GRAM_WATCHDOG_TRACE', '0')
    require(trace in ('0', '1') and (trace == '0' or manual_boot(stage)),
            'GRAM_WATCHDOG_TRACE=1 requires supervised darwin_metal')
    if trace == '1':
        args['hakios_watchdog_trace'] = 'hakios_watchdog_trace=1'
    observe = os.environ.get('GRAM_WATCHDOG_OBSERVE', '0')
    require(observe in ('0', '1') and (observe == '0' or trace == '1'),
            'GRAM_WATCHDOG_OBSERVE=1 requires supervised watchdog tracing')
    if observe == '1':
        args['hakios_watchdog_observe'] = 'hakios_watchdog_observe=1'
    target = os.environ.get('GRAM_SYSTRACE', '')
    if target:
        require(trace == '1' and target in ('SpringBoard', 'backboardd', 'chronod'),
                'GRAM_SYSTRACE requires supervised watchdog tracing and one supported UI service')
        args.update(systrace='systrace=1', systrace_name='systrace_name=' + target, live='systrace_live=1')
    if manual_boot(stage):
        args['loader_return_after'] = 'loader_return_after=0'
        args['touch_exit'] = 'touch_exit=0'
    elif first_boot(stage):
        args['loader_return_after'] = 'loader_return_after=900'
    ipc = os.environ.get('GRAM_SB_IPC', '0')
    if ipc != '0':
        targets = os.environ.get('GRAM_USTACKS')
        require(ipc in ('1', '2', '3') and trace == '1' and manual_boot(stage) and
                (targets == SETUP_TRACE or (ipc == '1' and targets == 'SpringBoard')),
                'GRAM_SB_IPC requires supervised SpringBoard tracing, modes 2 and 3 require the Setup group')
        args['sb_ipc'] = 'sb_ipc=' + ipc
    profile_ui = os.environ.get('GRAM_UI_PROFILE', '0')
    require(profile_ui in ('0', '1', 'backboardd') and (profile_ui == '0' or trace == '1'),
            'GRAM_UI_PROFILE requires supervised watchdog tracing and a supported UI target')
    if profile_ui == '1':
        require(os.environ.get('GRAM_USTACKS') == 'SpringBoard',
                'GRAM_UI_PROFILE=1 requires SpringBoard main-thread samples')
        args.update(prof='hakios_prof=SpringBoard', prof_main='hakios_prof_main=1',
                    prof_secs='hakios_prof_secs=10')
    elif profile_ui == 'backboardd':
        # The compositor runs on worker threads. Leave the independent stack
        # and slow IPC samples on SpringBoard if they were requested.
        args.update(prof='hakios_prof=backboardd', prof_secs='hakios_prof_secs=10')
    if stage in DARWIN_STAGES:
        args.pop('-v', None)
        unit_file = os.environ.get('GRAM_UNIT_FILE')
        if unit_file:
            unit = Path(unit_file).read_text(encoding='ascii').strip()
            require(len(unit) == 16 and all(c in '0123456789abcdefABCDEF' for c in unit),
                    'expected a 16-digit hexadecimal seed from tools/identity.py')
            args['identity'] = 'identity=' + unit.lower()
        if os.environ.get('GRAM_LS_TRACE') == '1':
            args.update(trace_open='trace_open=lsd', trace_open_path='trace_open_path=LaunchServices')
        epoch = os.environ.get('GRAM_EPOCH', '')
        if epoch:
            require(len(epoch) == 10 and epoch.isascii() and epoch.isdecimal() and epoch[0] != '0',
                    'GRAM_EPOCH must be a ten-digit Unix timestamp in seconds')
            args['epoch'] = 'epoch=' + epoch
        # Serialized UEFI Block I/O benefits from merging adjacent reads even
        # when the benchmark and per-writer diagnostics are turned off.
        if stage == METAL_STAGE:
            args['apfs_cheap'] = 'apfs_cheap=0'
        if stage == METAL_STAGE and os.environ.get('GRAM_IO_CHECK') == '1':
            args['ufs_bench'] = 'ufs_bench=2'
            if poll != '0':
                args['gram_ufs_poll_us'] = 'gram_ufs_poll_us=' + poll
            args['membench'] = 'membench=2'
            args['cpuload'] = 'cpuload=5000'
            args['apfs_bundles'] = 'apfs_bundles=1'
            args['apfs_writers'] = 'apfs_writers=1'
        if stage == METAL_STAGE and os.environ.get('GRAM_METAL_CHECK') == '1':
            args['cpufreq_table'] = 'cpufreq_table=1'
            args['a618_clock'] = 'a618_clock=1'
            args['metal_fps'] = 'metal_fps=draws,mainpass'
            args['bl_trace'] = 'bl_trace=1'
        sample = os.environ.get('GRAM_USTACKS', '')
        if sample:
            names = sample.split(',')
            allowed = {'backboardd', 'SpringBoard', 'lsd', 'thermalmonitord', 'datamigrator', 'chronod'}
            require(len(sample) < 32 and len(names) == len(set(names)) and
                    (sample == SETUP_TRACE or set(names) <= allowed),
                    'unsupported Gram stack sample target')
            args.update(ustacks='ustacks=' + sample, at='ustacks_at=124', interval='ustacks_ms=13000',
                        snapshots='ustacks_count=5', threads='ustacks_tname=*')
            if sample == SETUP_TRACE:
                require(trace == '1', 'Setup samples require supervised watchdog tracing')
                args.update(at='ustacks_at=25', interval='ustacks_ms=2000', snapshots='ustacks_count=0',
                            limit='ustacks_threads=1', cpu='cputop=20')
            elif len(names) > 1:
                args.update(at='ustacks_at=75', interval='ustacks_ms=30000', snapshots='ustacks_count=10',
                            cpu='cputop=20')
                if manual_boot(stage):
                    args.update(interval='ustacks_ms=60000', snapshots='ustacks_count=0')
                    if trace == '1' and set(names) == {'SpringBoard', 'thermalmonitord'}:
                        args.update(at='ustacks_at=30', interval='ustacks_ms=10000')
                    if trace == '1' and 'SpringBoard' in names and 'chronod' in names:
                        args.update(at='ustacks_at=45', interval='ustacks_ms=10000')
                elif first_boot(stage):
                    args.update(interval='ustacks_ms=60000', snapshots='ustacks_count=14')
            elif manual_boot(stage):
                # A single UI process can restart between minute samples.
                args.update(at='ustacks_at=40', interval='ustacks_ms=5000', snapshots='ustacks_count=0',
                            cpu='cputop=20')
                if trace == '1' and sample == 'SpringBoard':
                    args.update(at='ustacks_at=25', interval='ustacks_ms=2000',
                                limit='ustacks_threads=1')
    cpus = 7 if stage in (*GPU_STAGES, *RADIO_STAGES, *DISK_STAGES, 'storage') else BENCH_CPUS.get(stage, 1)
    require(f'cpus={cpus}' in args.values(), 'unexpected CPU count')
    return ' '.join(args.values())


def check_headers(profile, path):
    contents = (path / 'board_table.h').read_text()
    records = [r for r in contents.split('\n\t\t.name = "')[1:] if r.startswith(f'{NAME}",')]
    features = ' | '.join('HAKIOS_HAS_' + name.upper().replace('-', '_') for name in profile['features'])
    require(len(records) == 1 and f'.description = "{profile["description"]}",' in records[0] and
            '.features = ' + (features or '0') + ',' in records[0], 'wrong generated board row')
    require((path / 'platforms.h').read_text().count('&platform_' + NAME + ',') == 1, 'wrong platform count')
    if profile['stage'] in DISK_STAGES:
        layout = profile['storage']
        require(all(f'.{key} = {value}ULL' in records[0] for key, value in layout.items()),
                'wrong UFS window in kernel header')
    config = (path / 'kconfig.h').read_text()
    enabled = int(profile['stage'] == METAL_STAGE)
    for setting in ('ADRENO_A618_SYSTEM', 'IOKIT_GPU'):
        require(f'#define CONFIG_{setting} {enabled}\n' in config, f'unexpected CONFIG_{setting}')
    for setting in ('QCOM_UFS 1', 'APFS_CHECK 1', 'QCOM_THERMAL 1', 'BATTERY_PM6150 1', 'TOUCH_FT8756 1',
                    'ADRENO_A618 1', 'MODEM_SM7125 1', 'VIRTIO_BLK 1', 'VIRTIO_INPUT 1', 'VIRTIO_SOUND 1'):
        require('#define CONFIG_' + setting + '\n' in config, f'expected CONFIG_{setting}')


def loader_flags(profile):
    boot, display = PRODUCT['boot'], PRODUCT['display']
    extra = ()
    if profile['stage'] in STORAGE_STAGES:
        label = profile.get('system_partition')
        require(label == 'userdata', 'missing Gram system partition selection')
        extra = ('-DRAM_STORAGE_PARTITION=' + label,
                 f'-DRAM_EXTRA_START={boot["extra_ram_start"]}ULL',
                 f'-DRAM_EXTRA_END={boot["extra_ram_end"]}ULL')
        if profile['stage'] in DISK_STAGES:
            extra += (f'-DRAM_STORAGE_DATA={storage.DATA_FIRST}',)
        if profile['stage'] == METAL_STAGE:
            extra += ('-DRAM_STORAGE_METAL=1',)
            if os.environ.get('GRAM_IO_CHECK') == '1':
                extra += ('-DRAM_STORAGE_CLOCKS=1',)
            if manual_boot(profile['stage']):
                extra += ('-DRAM_STORAGE_MANUAL=1',)
            elif first_boot(profile['stage']):
                extra += ('-DRAM_STORAGE_FIRST_BOOT=1',)
    if profile['stage'] in RADIO_STAGES:
        stage, seconds = RADIO_STAGES[profile['stage']]
        extra = (f'-DRAM_RADIO_STAGE={stage}', f'-DRAM_RADIO_SECONDS={seconds}')
    return ' '.join((*extra, '-Werror', '-DLOADER_RAM_ONLY=1', f'-DRAM_PLATFORM=platform_{NAME}',
                     f'-DRAM_SELECTION={selection(profile)}', f'-DRAM_WIDTH={display["width"]}',
                     f'-DRAM_HEIGHT={display["height"]}', f'-DRAM_STRIDE={display["stride"]}',
                     f'-DUSB_KEEP_BELOW={boot["usb_keep_below"]}ULL',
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
    config = env['KERNEL_CONFIG']
    kernel = tree / 'BUILD/obj' / f'mach.{config.lower()}.bcm2837'
    data = kernel.read_bytes()
    require(struct.unpack_from('<II', data) == (0xfeedfacf, 0x0100000c) and
            profile['description'].encode() + b'\0' in data, 'wrong ARM64 XNU kernel')
    require(f'/{config}_ARM64_BCM2837'.encode() in data, 'wrong XNU kernel configuration')
    shutil.copyfile(kernel, dest / 'kernel')
    return data


def check_uefi(profile, path, env):
    files = [path / name for name in mkboot.UEFI_FILES]
    for item in files:
        require(item.is_file(), f'missing {item}, see Documentation/porting.md step 2')
    # The DTB confirms the SoC and overlay. Check the installed display separately.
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
                    identity='local' if profile['stage'] in DARWIN_STAGES else 'placeholder', sha256=hashes)
    (dest / 'manifest.json').write_text(json.dumps(manifest, sort_keys=True, indent=2) + '\n')
    files = [*files, 'manifest.json']
    (dest / 'SHA256SUMS').write_text(''.join(f'{image.sha256((dest / f).read_bytes())}  {f}\n' for f in files))
    if archive:
        require('boot.img' not in files, 'UEFI is local and must stay outside product archives')
        with zipfile.ZipFile(dest / f'hakios-{NAME}-{selection(profile)}.zip', 'w', zipfile.ZIP_DEFLATED) as bundle:
            for name in [*files, 'SHA256SUMS']:
                bundle.write(dest / name, name)


def touch_firmware(data):
    """Check the vendor image's two lengths and complements before packing it."""
    require(0x120 <= len(data) <= 0x40000, 'bad FT8756 firmware size')
    code, check, constants, other = struct.unpack_from('>HH4xHH', data, 0x100)
    require(code + check == constants + other == 0xffff and 0x120 <= 2 * code and
            2 * (code + constants) <= len(data), 'invalid FT8756 firmware lengths')


GPU_FILES = ('a618_gmu.bin', 'a630_sqe.fw', 'a615_zap.mdt', 'a615_zap.b00', 'a615_zap.b01', 'a615_zap.b02')


def gpu_firmware(directory, size):
    """Read only the six local GPU inputs. The device authenticates the ZAP through PAS."""
    files = {}
    for name in GPU_FILES:
        path = directory / name
        require(not path.is_symlink() and path.is_file() and 0 < path.stat().st_size <= 65536,
                f'missing, linked or oversized {name}')
        files[name] = path.read_bytes()
    header = files['a615_zap.mdt']
    require(header == files['a615_zap.b00'] + files['a615_zap.b01'] and
            148 <= len(header) <= 16384 and header[:6] == b'\x7fELF\x01\x01' and
            struct.unpack_from('<I', header, 28) == (52,) and
            struct.unpack_from('<HH', header, 42) == (32, 3), 'invalid signed GPU metadata')
    kind, _, _, _, length, memory, flags, _ = struct.unpack_from('<8I', header, 52 + 2 * 32)
    require(kind == 1 and flags & 0x7000000 != 0x2000000 and
            0 < length == len(files['a615_zap.b02']) <= memory <= size, 'invalid GPU segment')
    require(len(files['a618_gmu.bin']) == 32768 and 4 < len(files['a630_sqe.fw']) <= 32768 and
            len(files['a630_sqe.fw']) % 4 == 0, 'unexpected GMU or SQE size')
    return files


def metal_firmware(directory, board):
    """The private system image carries both GPU and Huaxing panel firmware."""
    files = gpu_firmware(directory / 'adreno', board['gpu_pas']['memory_size'])
    name = board['touch_spi']['firmware']
    require(name == 'ft8756.bin', 'expected the Huaxing FT8756 touch controller')
    data = (directory / name).read_bytes()
    touch_firmware(data)
    files[name] = data
    return files


def console_root(env, dest, profile, board):
    args = ['--bench'] if profile['stage'] in BENCH_CPUS else []
    if profile['stage'] == 'disk':
        args += ['--disk-boot']
    elif profile['stage'] in STORAGE_STAGES and profile['stage'] not in DARWIN_STAGES:
        args += ['--storage', profile['system_partition']]
    with tempfile.TemporaryDirectory() as tmp:
        if profile['stage'] in DARWIN_STAGES:
            source = Path(env['DARWIN_FW'])
            caches, hashes = xpc_trust.restore(source)
            (Path(tmp) / 'xpc').mkdir()
            for name, data in caches.items():
                (Path(tmp) / 'xpc' / name).write_bytes(data)
            kernel = (dest / 'kernel').read_bytes()
            require(all(digest in kernel for digest in hashes), 'missing restore trust hashes in kernel')
            for name, data in storage.darwin_inputs(source).items():
                (Path(tmp) / name).write_bytes(data)
            if profile['stage'] == METAL_STAGE:
                directory = Path(env.get('GRAM_FIRMWARE', ROOT / 'firmware' / NAME))
                files = metal_firmware(directory, board)
                shaders = metal.preflight(source)
                run(dict(env, CHIP='618', OBJ=tmp), 'bash', 'darwin/userland/arcturus.sh',
                    '--native-arm64e', log=dest / 'arcturus.log')
                plist = ROOT / 'graphics/arcturus/runtime/ArcturusEngine.plist'
                profile['metal'] = metal.stage(Path(tmp), files, plist, shaders, env.get('GRAM_METAL_SEED'), source)
                profile['metal']['sha256'].update(metal.build_display(Path(tmp), env))
                if env.get('GRAM_THERMAL_BRIDGE') == '1':
                    data = thermal_profile.generate(source)
                    (Path(tmp) / thermal_profile.PROFILE).write_bytes(data)
                    profile['metal']['sha256']['ThermalMonitor/' + thermal_profile.PROFILE] = image.sha256(data)
                if env.get('GRAM_METAL_CHECK') == '1':
                    probe = (Path(tmp) / 'metal_hardware').read_bytes()
                    profile['metal']['hardware_check'] = metal.hardware_check(probe)
                args += ['--disk-metal', tmp]
            else:
                args += ['--disk-darwin', tmp]
        if profile['stage'] in GPU_STAGES:
            directory = Path(env.get('GRAM_FIRMWARE', ROOT / 'firmware' / NAME)) / 'adreno'
            for name, data in gpu_firmware(directory, board['gpu_pas']['memory_size']).items():
                (Path(tmp) / name).write_bytes(data)
            args += ['--a618', '--local-fw', tmp]
        if profile['stage'] in TOUCH_STAGES:
            name = board['touch_spi']['firmware']
            path = Path(env.get('GRAM_FIRMWARE', ROOT / 'firmware' / NAME)) / name
            data = path.read_bytes()
            touch_firmware(data)
            (Path(tmp) / name).write_bytes(data)
            args += ['--input', '--local-fw', tmp]
        run(env, 'tools/qemu-root.sh', dest / 'console.apfs', *args, log=dest / 'root.log')


def build(profile, options):
    if profile['stage'] in LOCAL_STAGES and not options.headers_only:
        require(options.uefi and not options.zip, 'local firmware or storage requires make bootimage DEVICE=gram without --zip')
    base = options.out.resolve() / profile['stage']
    pkg = package_dir()
    env = environment(profile, pkg.parent)
    board = read_package(profile, pkg)
    if profile['stage'] in DARWIN_STAGES and not options.headers_only:
        require(env.get('DARWIN_FW'), 'set DARWIN_FW to the unpacked local 27.2 directory')
        env['HAKIOS_XPC_RESTORE'] = str(Path(env['DARWIN_FW']).resolve())
    run(env, 'tools/boards.py', 'check')
    cmdline = boot_line(board, profile['stage'])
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
        entries = [('kernel', kernel)]
        if profile['stage'] in RADIO_STAGES:
            # Build the open program here. Assemble the owner's radio root in tmpfs
            # immediately before USB staging, outside the product output directory.
            run(env, 'tools/qemu-root.sh', dest / 'launchd', '--program-only',
                '--radio', str(RADIO_STAGES[profile['stage']][0]), log=dest / 'root.log')
            files.append('launchd')
        else:
            console_root(env, dest, profile, board)
            entries.append(('ramdisk', (dest / 'console.apfs').read_bytes()))
            files.append('console.apfs')
            if profile['stage'] == 'disk':
                # Separate executable. Only the bootstrap goes into the RAM payload.
                run(env, 'tools/qemu-root.sh', dest / 'system.apfs', '--disk-system', log=dest / 'system.log')
                files.append('system.apfs')
            elif profile['stage'] in DARWIN_STAGES:
                blob = image.identity_blob(Path(env['DARWIN_FW']) / 'DeviceTree.bin')
                require(blob.startswith(b'IDNT') and b'iPhone12,1\0' in blob, 'unexpected IPSW device tree')
                entries.append(('identity', blob))
        payload(dest, 'run.bin', [*entries, ('cmdline', cmdline.encode() + b'\0')])
        files += ['kernel', 'run.bin']
    if firmware:
        fd, shim, dtb = firmware
        data = mkboot.pack(shim, fd, dtb, usb, board['uefi'])
        require(image.boot_image_payload(data) == (shim + fd, usb, dtb), 'boot.img round trip failed')
        (dest / 'boot.img').write_bytes(data)
        files.append('boot.img')
        if profile['stage'] in DISK_STAGES:
            local = [('loader.efi', loader), *entries, ('cmdline', cmdline.encode() + b'\0'), ('usb', b'1\0')]
            payload_bytes = image.payload_pack(local)
            require(len(payload_bytes) <= int(PRODUCT['boot']['payload_size'], 0) and
                    image.payload_entries(payload_bytes) == local, 'invalid local boot payload')
            data = mkboot.pack(shim, fd, dtb, payload_bytes, board['uefi'])
            require(len(data) < 128 << 20 and image.boot_image_payload(data) == (shim + fd, payload_bytes, dtb),
                    'storage.img round trip failed')
            (dest / 'storage.img').write_bytes(data)
            files.append('storage.img')
    finish(dest, profile, files, cmdline, options.variant, options.zip)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage', choices=STAGES, default=os.environ.get('GRAM_STAGE', 'first'))
    parser.add_argument('--variant', choices=['user', 'userdebug', 'eng'], default='userdebug')
    parser.add_argument('--out', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--mu-dsc', type=Path, help='check the retail SKU in the Mu DSC')
    parser.add_argument('--uefi', type=Path, help='build a local boot.img with this Mu port')
    parser.add_argument('--zip', action='store_true', help='archive the open RAM diagnostic artifacts')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--headers-only', action='store_true')
    mode.add_argument('--loader-only', action='store_true')
    args = parser.parse_args()
    if args.uefi and (args.headers_only or args.loader_only or args.zip):
        parser.error('--uefi needs one complete local build without --zip')
    if args.zip and (args.loader_only or args.headers_only):
        parser.error('--zip needs a full diagnostic build')
    try:
        if args.mu_dsc:
            verify_mu(args.mu_dsc)
        require(not any(os.environ.get(k) for k in ('MODEL', 'PANEL')), 'select gram without MODEL or PANEL')
        profile = select(args.stage)
        if args.stage in LOCAL_STAGES:
            os.umask(0o077)
        args.out.mkdir(parents=True, exist_ok=True)
        with (args.out / '.build.lock').open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            build(profile, args)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
