#!/usr/bin/env python3
"""Stage a Gram radio root and matching kernel in an already running RAM loader.

This command never starts the kernel, flashes a partition or reads a phone backup
over USB. Use the owner's offline images on a Linux machine with tmpfs and mtools.
"""
import argparse
import getpass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import warnings

from build import DEFAULT_OUT, ROOT, image, selection
from configure import HARDWARE, LOC_STAGES, NAME, RADIO_STAGES, require

LIMIT = 128 << 20
BACKUPS = ('modemst1.img', 'modemst2.img', 'fsg.img', 'fsc.img')
FIRMWARE = ('modem.mdt', 'modem.b??', 'modem_pr', 'wlanmdsp.mbn', 'bdwlan.*', 'qdsp6m.qdb', '*.jsn')


def validate_modem(directory, layout):
    """Match ELF headers, reserved physical span, segment count and file lengths before staging."""
    metadata = directory / 'modem.mdt'
    require(116 <= metadata.stat().st_size <= 32768, 'unexpected modem metadata size')
    raw = metadata.read_bytes()
    start, = struct.unpack_from('<I', raw, 28)
    entry, count = struct.unpack_from('<HH', raw, 42)
    require(raw[:6] == b'\x7fELF\x01\x01' and start == 52 and entry == 32 and
            2 <= count <= 64 and start + entry * count <= len(raw), 'unexpected modem program headers')
    lo = layout['memory']
    hi = lo + layout['memory_size']
    spans = []
    for i in range(count):
        kind, _, _, base, size, mem, flags, _ = struct.unpack_from('<8I', raw, start + i * entry)
        if kind != 1 or not mem or flags & 0x7000000 == 0x2000000:
            continue
        end = base + mem
        require(lo <= base < end <= hi and size <= mem and all(b <= base or a >= end for a, b in spans),
                'overlapping or misplaced modem segment')
        spans.append((base, end))
        if size:
            segment = directory / f'modem.b{i:02}'
            require(segment.is_file() and segment.stat().st_size == size, 'missing or truncated modem segment')
    require(spans and len(spans) == layout['segments'] and min(spans)[0] == lo and max(spans)[1] == hi,
            'the firmware does not match this board reservation')


def network_profile(ssid, password):
    name = ssid.encode('utf-8')
    secret = password.encode('utf-8')
    require(1 <= len(name) <= 32 and not any(b in name for b in (0, 10, 13)), 'invalid SSID')
    require(8 <= len(secret) <= 63 and all(32 <= b <= 126 for b in secret), 'expected a WPA2-Personal passphrase')
    pmk = hashlib.pbkdf2_hmac('sha1', secret, name, 4096, 32)
    return name + b'\n' + pmk.hex().encode('ascii') + b'\n'


def area_hint(text):
    try:
        lat, lon = map(float, text.split(','))
    except ValueError:
        raise ValueError('expected latitude,longitude in decimal degrees') from None
    require(-90 <= lat <= 90 and -180 <= lon <= 180, 'invalid area')
    return struct.pack('<dd', round(lat, 2), round(lon, 2))


def prompt(label):
    # getpass normally falls back to echoing on stdin if no terminal is available.
    with warnings.catch_warnings():
        warnings.simplefilter('error', getpass.GetPassWarning)
        return getpass.getpass(label)


def product(directory):
    manifest = json.loads((directory / 'manifest.json').read_text())
    profile = manifest['profile']
    stage = profile['stage']
    require(stage in RADIO_STAGES and profile['product'] == NAME and
            all(profile.get(k) == v for k, v in HARDWARE.items()) and manifest['selection'] == selection(profile),
            'expected a Gram radio product')
    data = {}
    for name in ('launchd', 'run.bin', 'kernel', 'boot.img'):
        content = (directory / name).read_bytes()
        require(image.sha256(content) == manifest['sha256'][name], f'product mismatch for {name}')
        if name != 'boot.img':
            data[name] = content
    level, seconds = RADIO_STAGES[stage]
    cmdline = manifest['cmdline']
    require({f'sm7125_radio={level}', f'loader_return_after={seconds}', 'rd=md0', 'ufs=0', 'thermal=1', 'battery=2', 'cpus=7'}
            <= set(cmdline.split()), 'wrong radio command line')
    if stage == 'wifi_gnss':
        require({'cpufreq=2', 'th_board=1', 'th_period_ms=100'} <= set(cmdline.split()),
                'combined station and location run needs the board cooling policy')
    require(image.payload_entries(data['run.bin']) == [('kernel', data['kernel']), ('cmdline', cmdline.encode() + b'\0')],
            'unexpected kernel payload')
    return profile, data, cmdline


def assemble(tmp, backup, layout, launchd, *, join, area):
    root = tmp / 'root'
    for name in ('dev', 'etc', 'sbin', 'mnt', 'tmp', 'hakios/fw/modem', 'hakios/fw/rmtfs', 'hakios/fw/tftp'):
        (root / name).mkdir(parents=True, exist_ok=True)
    pid1 = root / 'sbin/launchd'
    pid1.write_bytes(launchd)
    pid1.chmod(0o755)
    parts = tmp / 'parts'
    parts.mkdir()
    require(all((backup / f).is_file() and (backup / f).stat().st_size for f in ('modem.img', *BACKUPS)),
            'the local modem and four calibration images are required')
    subprocess.run(['mcopy', '-s', '-i', backup / 'modem.img', *['::/image/' + f for f in FIRMWARE], parts],
                   check=True, timeout=90)
    validate_modem(parts, layout)
    require((parts / 'bdwlan.bin').is_file() and (parts / 'wlanmdsp.mbn').is_file(), 'missing Wi-Fi board data or DSP')
    for src in parts.iterdir():
        group = 'modem' if re.fullmatch(r'modem\.(?:b\d\d|mdt)', src.name) else 'tftp'
        src.rename(root / 'hakios/fw' / group / src.name)
    for name in BACKUPS:
        shutil.copyfile(backup / name, root / 'hakios/fw/rmtfs' / name)
    if join:
        wlan = root / 'hakios/fw/wlan'
        wlan.mkdir()
        (wlan / 'net.conf').write_bytes(network_profile(prompt('SSID: '), prompt('WPA2 passphrase: ')))
    if area:
        (root / 'hakios/area.bin').write_bytes(area_hint(prompt('Approximate latitude,longitude: ')))
    apfs = tmp / 'radio.apfs'
    subprocess.run([sys.executable, ROOT / 'tools/apfs/mkapfs.py', '-o', apfs, 'Root=' + str(root)],
                   stdout=subprocess.DEVNULL, check=True, timeout=90)
    require(0 < apfs.stat().st_size <= LIMIT, 'radio APFS root exceeds the RAM stage limit')
    return apfs


def fastboot(*args):
    result = subprocess.run(['fastboot', '-s', 'xnuloader', *args], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    require(result.returncode == 0, 'loader did not accept ' + args[0])
    return result.stdout


def variable(name):
    match = re.search(r'^(?:\(bootloader\)\s*)?' + re.escape(name) + r':\s*([^\r\n]+)', fastboot('getvar', name), re.M)
    require(match, 'missing loader variable ' + name)
    return match.group(1).strip()


def stage_radio(directory, backup, area):
    profile, data, cmdline = product(directory)
    require(profile['stage'] == directory.parent.name, 'selected radio stage does not match the product')
    level, _ = RADIO_STAGES[profile['stage']]
    location = profile['stage'] in LOC_STAGES
    require(not area or location, 'the optional area requires a GNSS stage')
    require(variable('board') == NAME and variable('selection') == selection(profile) and
            variable('screen') == '1080 2400 4320' and variable('result').split()[0] in ('not-started', 'idle'),
            'start the matching loader from a fresh OEM boot')
    require(any(p[1:3] == ['/dev/shm', 'tmpfs'] for p in (line.split() for line in Path('/proc/mounts').read_text().splitlines())),
            'a Linux tmpfs at /dev/shm is required')
    with tempfile.TemporaryDirectory(dir='/dev/shm', prefix='gram-') as d:
        tmp = Path(d)
        apfs = assemble(tmp, backup, profile['modem'], data['launchd'], join=level >= 7, area=area)
        fastboot('oem', 'ramdisk', 'none')
        try:
            fastboot('oem', 'ramdisk')
            require(apfs.stat().st_size <= int(variable('max-download-size'), 0), 'not enough resident RAM')
            fastboot('stage', apfs)
            if location:
                cmdline += f' gnss_epoch={int(time.time())}'
            payload = image.payload_pack([('kernel', data['kernel']), ('cmdline', cmdline.encode() + b'\0')])
            require(len(payload) <= int(variable('max-download-size'), 0), 'kernel payload too large')
            (tmp / 'kernel.bin').write_bytes(payload)
            fastboot('stage', tmp / 'kernel.bin')
        except BaseException:
            fastboot('oem', 'ramdisk', 'none')
            raise
    print('RAM root and kernel staged. Use fastboot -s xnuloader oem run to start the selected stage.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stage', choices=RADIO_STAGES)
    parser.add_argument('--backup', type=Path, required=True, help='directory of original images from this handset')
    parser.add_argument('--out', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--area', action='store_true', help='prompt for a rough GNSS starting area')
    args = parser.parse_args()
    os.umask(0o077)
    try:
        stage_radio(args.out / args.stage / 'boot', args.backup, args.area)
    except (ValueError, KeyError, OSError, EOFError, subprocess.SubprocessError, getpass.GetPassWarning) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
