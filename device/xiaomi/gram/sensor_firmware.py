#!/usr/bin/env python3
"""Check local Gram ADSP and sensor files. Optionally pack a private /fw in tmpfs.

Read only the owner's offline modem/persist backups and unpacked MIUI vendor
image. There is no transport or boot operation. Structural checks cannot
authenticate the firmware or establish that the DSP, rails or sensors work.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

import build
from configure import HARDWARE, require, select

SOC = 'sys/devices/soc0'
KEYS = ('hw_platform', 'platform_subtype', 'platform_subtype_id', 'platform_version', 'soc_id', 'revision')
REG = 'mnt/vendor/persist/sensors/registry/registry'
VENDOR = 'vendor/etc/sensors'
CONFIG = VENDOR + '/config'
MAX_FILES = 1024
MAX_SENSOR_BYTES = 4 << 20


def read_image(image, path, *, listing=False):
    require(image.is_file() and not image.is_symlink(), 'missing regular offline image')
    if path.startswith('adsp.'):
        cmd = ['mcopy', '-i', image.resolve(), '::/image/' + path, '-']
    else:
        # Paths are fixed or checked before handing them to debugfs.
        cmd = ['debugfs', '-R', ('ls -p /' if listing else 'cat /') + path, image.resolve()]
    return subprocess.run(cmd, check=True, timeout=15, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout


def firmware(image, layout):
    """Mirror adsp.c and mdt.h for the relocatable Gram image. Never rewrite it."""
    data = read_image(image, 'adsp.mdt')
    require(148 <= len(data) <= 16384 and data[:6] == b'\x7fELF\x01\x01', 'bad ADSP header')
    offset, = struct.unpack_from('<I', data, 28)
    entry, count = struct.unpack_from('<HH', data, 42)
    end = offset + entry * count
    require(offset == 52 and entry == 32 and 3 <= count <= 48 and end < len(data), 'bad ADSP table')
    rows = list(struct.iter_unpack('<8I', data[offset:end]))
    meta, block = rows[:2]
    require(meta[0] == meta[1] == meta[5] == 0 and meta[4] == end and meta[6] >> 24 & 7 == 7 and
            block[0] == 0 and block[6] >> 24 & 7 == 2 and 0 < block[4] <= block[5] and
            block[1] in (end, (end + 4095) & ~4095) and block[7] == 4096 and end + block[4] == len(data),
            'unexpected ADSP metadata layout')
    base, size = layout['memory'], layout['memory_size']
    require(base > 0 and size > 0 and (base | size) % 4096 == 0 and base + size <= 1 << 32,
            'bad ADSP reservation')
    spans = []
    parts = {}
    for i, (kind, _, _, addr, file_size, mem, flags, _) in enumerate(rows[2:], 2):
        limit = addr + mem
        require(kind == 1 and flags >> 24 & 7 != 2 and flags & (1 << 27) and
                0 < mem and file_size <= mem and limit <= 1 << 32 and not (addr | mem) & 3 and
                all(limit <= a or b <= addr for a, b in spans), 'unexpected or overlapping ADSP segment')
        spans.append((addr, limit))
        if file_size:
            parts[f'adsp.b{i:02}'] = file_size
    origin = min(spans)[0]
    require(parts and origin % 4096 == 0 and max(spans)[1] - origin == size,
            'ADSP span differs from the Gram reservation')
    files = {'adsp.mdt': data}
    for name, length in parts.items():
        files[name] = read_image(image, name)
        require(len(files[name]) == length, 'ADSP part length mismatch')
    return files


def ls(image, directory):
    """Return regular files with simple names and known sizes from one ext4 directory."""
    listing = read_image(image, directory, listing=True)
    entries = {}
    for row in listing.decode('ascii').splitlines():
        if not row:
            continue
        fields = row.split('/')
        require(len(fields) == 8, 'malformed sensor listing')
        _, inode, mode, _, _, name, size, _ = fields
        if name in ('.', '..') or (directory == 'etc/sensors' and name != 'sns_reg_config'):
            continue
        require(re.fullmatch('100[0-7]{3}', mode) and inode.isdecimal() and int(inode) > 0 and name not in entries and
                re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]*', name) and '..' not in name and
                len(name) <= 100 and size.isdecimal(), 'unexpected entry in sensor directory')
        entries[name] = int(size)
    require(0 < len(entries) <= MAX_FILES and sum(entries.values()) <= MAX_SENSOR_BYTES,
            'missing or oversized sensor directory')
    return entries


def sensor_files(vendor, persist):
    """Read only FastRPC's Android paths. Keep bytes and case intact."""
    props = read_image(vendor, 'build.prop').splitlines()
    for key, expected in ((b'ro.board.platform', b'atoll'), (b'ro.product.vendor.device', b'gram')):
        require([line for line in props if line.startswith(key + b'=')] == [key + b'=' + expected],
                'expected a Gram vendor image')
    files = {}
    total = 0
    for image, prefix, directory in ((vendor, 'vendor/', 'etc/sensors'),
                                     (vendor, 'vendor/', 'etc/sensors/config'),
                                     (persist, 'mnt/vendor/persist/', 'sensors/registry/registry')):
        for name, size in ls(image, directory).items():
            # The empty marker isn't readable by image.c and carries no calibration.
            if directory == 'sensors/registry/registry' and name == 'sensors_registry' and not size:
                continue
            path = directory + '/' + name
            total += size
            require(0 < size and total <= MAX_SENSOR_BYTES and len(files) < MAX_FILES and
                    (prefix + directory != CONFIG or name.endswith('.json')), 'bad sensor payload')
            data = read_image(image, path)
            require(len(data) == size, 'incomplete sensor file')
            files[prefix + path] = data
    require(any(p.startswith(REG + '/') for p in files), 'missing sensor registry')
    lines = files[VENDOR + '/sns_reg_config'].splitlines()
    expected = {f'file={key}=/{SOC}/{key}'.encode() for key in KEYS} | {f'file=output=/{REG}'.encode()}
    actual = [line for line in lines if line.startswith(b'file=')]
    require(set(actual) == expected and len(actual) == len(expected), 'unexpected registry configuration')
    return files


def socinfo(source):
    """Reproduce Gram's socinfo.c sysfs output for an observed IDP platform.

    MiCode/Xiaomi_Kernel_OpenSource gram-q-oss drivers/soc/qcom/socinfo.c
    SMEM item 137, little-endian u32 at offsets 0, 4, 8, 52, 56 and 64.
    Accept only the six fields, never an item dump.
    """
    keys = ('format', 'soc_id', 'version', 'hw_platform', 'platform_version', 'platform_subtype_id')
    require(source.is_file() and not source.is_symlink() and source.stat().st_size <= 1024,
            'expected a small socinfo JSON file')

    def checked(pairs):
        require(len(pairs) == len(keys) and {k for k, _ in pairs} == set(keys) and
                all(type(v) is int and 0 <= v < 1 << 32 for _, v in pairs), 'invalid socinfo fields')
        return dict(pairs)

    try:
        raw = json.loads(source.read_bytes(), object_pairs_hook=checked)
    except (ValueError, RecursionError):
        raise ValueError('expected only six unsigned socinfo fields') from None
    require(isinstance(raw, dict) and 6 <= raw['format'] <= 0xffff and raw['hw_platform'] == 34 and
            raw['soc_id'] == HARDWARE['msm_id'][0], 'unsupported socinfo format, platform or SoC')
    version = raw['version']
    sub = raw['platform_subtype_id']
    labels = ('Unknown', 'charm', 'strange', 'strange_2a', 'Invalid')
    values = dict(hw_platform='IDP', platform_subtype=labels[min(sub, 4)], platform_subtype_id=sub,
                  platform_version=raw['platform_version'], soc_id=raw['soc_id'],
                  revision=f'{version >> 16}.{version & 65535}')
    return {SOC + '/' + key: f'{values[key]}\n'.encode() for key in KEYS}


def board_files(directory):
    require(directory is not None and directory.is_dir() and not directory.is_symlink(),
            'full sensor packaging needs six saved soc0 files or a socinfo JSON capture')
    values = {}
    for key in KEYS:
        source = directory / key
        require(source.is_file() and not source.is_symlink() and 0 < source.stat().st_size <= 64,
                'missing or invalid soc0 file')
        data = source.read_bytes()
        pattern = (rb'[0-9]+\.[0-9]+' if key == 'revision' else
                   rb'[a-zA-Z0-9_]+' if key in ('hw_platform', 'platform_subtype') else rb'[0-9]+')
        require(re.fullmatch(pattern + rb'\n', data), 'expected a single soc0 line')
        values[SOC + '/' + key] = data
    require(int(values[SOC + '/soc_id']) == HARDWARE['msm_id'][0] and values[SOC + '/hw_platform'] == b'IDP\n',
            'wrong sensor SoC or platform')
    return values


def combine(adsp, sensors, soc):
    entries = {**sensors, **soc}
    require(all(0 < len(path) < 159 and not path.startswith('/') and '..' not in path and '\n' not in path
                for path in entries), 'bad FastRPC path')
    paths = ''.join(path + '\n' for path in sorted(entries)).encode('ascii')
    return {**adsp, **{'sensors/' + path: data for path, data in entries.items()}, 'sensors/manifest': paths}


def pack(files):
    mounts = Path('/proc/mounts').read_text().splitlines()
    require(any(s.split()[1:3] == ['/dev/shm', 'tmpfs'] for s in mounts),
            'a Linux tmpfs at /dev/shm is required')
    dest = Path(tempfile.mkdtemp(dir='/dev/shm', prefix='gram-sensors-'))
    try:
        for name, data in files.items():
            require(not Path(name).is_absolute() and '..' not in name, 'bad firmware path')
            target = dest / 'fw' / name
            target.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
            with target.open('xb') as stream:
                stream.write(data)
            target.chmod(0o600)
            require(target.read_bytes() == data, 'private firmware readback mismatch')
    except BaseException:
        shutil.rmtree(dest)
        raise
    return dest / 'fw'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--backup', required=True, type=Path, help='owner backup with modem.img and persist.img')
    parser.add_argument('--vendor', type=Path, help='unpacked MIUI vendor.img (ext4)')
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--soc0', type=Path, help='directory containing saved Gram /sys/devices/soc0 files')
    source.add_argument('--socinfo', type=Path, help='six-field JSON capture of Gram socinfo (IDP only)')
    parser.add_argument('--adsp-only', action='store_true', help='check only DSP firmware without sensor files')
    parser.add_argument('--pack', action='store_true', help='also create a fresh private fw tree in /dev/shm')
    args = parser.parse_args()
    try:
        board = build.read_package(select('radio_preflight'), build.package_dir())
        layout = board.get('adsp')
        require(layout and layout['memory'] + layout['memory_size'] <= board['wcn3990']['msa'],
                'missing or overlapping Gram ADSP reservation')
        files = firmware(args.backup / 'modem.img', layout)
        print(f'ADSP metadata and {len(files) - 1} payload files checked. Firmware authentication requires PAS.')
        if args.adsp_only:
            require(not args.vendor and not args.soc0 and not args.socinfo, 'omit sensor inputs in ADSP-only mode')
            print('ADSP only. Sensor files were excluded.')
        else:
            require(args.vendor is not None, 'provide --vendor for a complete sensor check')
            sensors = sensor_files(args.vendor, args.backup / 'persist.img')
            print(f'{len(sensors)} nonempty vendor and registry files checked.')
            soc = socinfo(args.socinfo) if args.socinfo else board_files(args.soc0)
            files = combine(files, sensors, soc)
            print('Sensor inputs checked. This does not test hardware or enable the driver.')
        if args.pack:
            print('Private files in', pack(files))
    except (OSError, subprocess.SubprocessError):
        parser.error('cannot read offline files or write private output. Check paths, mtools, debugfs and tmpfs')
    except UnicodeError:
        parser.error('unexpected file name encoding')
    except ValueError as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
