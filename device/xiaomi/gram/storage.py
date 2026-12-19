#!/usr/bin/env python3
"""Make a private Gram board overlay from matching primary and backup GPTs.

This command works on local files only. Never put the generated package,
headers or EFI image in a public device tree or product archive.
"""
import argparse
import os
from pathlib import Path
import struct
from uuid import UUID
import zlib

from configure import NAME, require

BLOCK = 4096
DATA_FIRST = 3145728  # /dev/ufs_darwin_var, see drivers/board/ufs.c
MIN_DATA = 262144     # Leave at least 1 GiB to Data.
HEADER = struct.Struct('<8sIIIIQQQQ16sQIII')
ENTRY = struct.Struct('<16s16sQQQ72s')


def _table(raw, backup):
    require(len(raw) == (5 if backup else 6) * BLOCK, 'incomplete GPT snapshot')
    offset = (4 if backup else 1) * BLOCK
    h = bytearray(raw[offset:offset + HEADER.size])
    magic, version, size, check, zero, here, other, lo, hi, disk, at, n, stride, crc = HEADER.unpack(h)
    require((magic, version, size, zero) == (b'EFI PART', 0x10000, HEADER.size, 0), 'invalid GPT header')
    struct.pack_into('<I', h, 16, 0)
    require(zlib.crc32(h) == check, 'bad GPT header CRC')
    last = here if backup else other
    require((here, other) == ((last, 1) if backup else (1, last)) and 11 < last < 2**32 and
            lo == 6 and hi == last - 5 and any(disk), 'unexpected Gram LUN geometry')
    require(at == (last - 4 if backup else 2) and n in (32, 64, 128) and stride == ENTRY.size,
            'unexpected GPT entry geometry')
    start = 0 if backup else 2 * BLOCK
    table = raw[start:start + n * stride]
    require(zlib.crc32(table) == crc, 'bad GPT array CRC')
    return disk, lo, hi, table


def geometry(front, rear):
    require(front[510:512] == b'\x55\xaa' and front[450:451] == b'\xee', 'missing protective MBR')
    primary = _table(front, False)
    require(primary == _table(rear, True), 'primary and backup GPTs disagree')
    _, lo, hi, table = primary
    ranges, ids, names = [], set(), set()
    target = None
    for kind, uid, start, end, attrs, raw_name in ENTRY.iter_unpack(table):
        if not any(kind):
            continue
        name = raw_name.decode('utf-16-le').split('\0')[0]
        require(name and name not in names and any(uid) and uid not in ids, 'empty or duplicate GPT identity')
        require(lo <= start <= end <= hi and all(b < start or end < a for a, b in ranges),
                'overlapping partition or LBA out of range')
        ranges.append((start, end))
        names.add(name)
        ids.add(uid)
        if name == 'userdata':
            require(not (attrs & (1 << 60)), 'read-only userdata partition')
            target = dict(first_lba=start, last_lba=end, write_first=DATA_FIRST,
                          type_guid=str(UUID(bytes_le=kind)), unique_guid=str(UUID(bytes_le=uid)))
    require(target is not None and {'super', 'recovery'} <= names, 'expected the Gram user LUN')
    check_window(target)
    return target


def check_window(own):
    require(own and 0 < own['first_lba'] < own['last_lba'] < 2**32 and
            own['write_first'] == DATA_FIRST and
            own['last_lba'] + 1 - own['first_lba'] >= DATA_FIRST + MIN_DATA and
            all(UUID(own[k]).int for k in ('type_guid', 'unique_guid')),
            'expected a private Gram storage package with a 12 GiB system area')
    return dict(first_lba=own['first_lba'], blocks=own['last_lba'] + 1 - own['first_lba'],
                write_first=DATA_FIRST)


def board_text(source, own):
    check_window(own)
    src = source.rstrip()
    require(src.endswith('};') and 'name = "gram";' in src and 'system-partition = "userdata";' in src and
            'storage {' not in src, 'expected the public Gram board package')
    return src[:-2] + '''
	// Local to this UFS layout. Keep these identifiers private.
	storage {{
		type-guid = "{type_guid}";
		unique-guid = "{unique_guid}";
		first-lba = <{first_lba}>;
		last-lba = <{last_lba}>;
		write-first = <{write_first}>;
	}};
}};
'''.format(**own)


def enroll(source, out, front, rear):
    own = geometry(front, rear)
    board = board_text((source / 'board.dts').read_text(), own)
    soc = (source / 'soc.dtsi').read_bytes()
    dest = out / NAME
    dest.mkdir(mode=0o700, parents=True, exist_ok=False)
    (dest / 'soc.dtsi').write_bytes(soc)
    (dest / 'board.dts').write_text(board)
    return check_window(own)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--package', type=Path, required=True, help='public gram/ directory')
    parser.add_argument('--front', type=Path, required=True, help='first six 4 KiB blocks of LUN 0')
    parser.add_argument('--rear', type=Path, required=True, help='last five 4 KiB blocks of LUN 0')
    parser.add_argument('--out', type=Path, required=True, help='private HAKIOS_DEVICES directory')
    args = parser.parse_args()
    os.umask(0o077)
    try:
        info = enroll(args.package, args.out, args.front.read_bytes(), args.rear.read_bytes())
        print('Generated private gram package, %d data blocks' % (info['blocks'] - DATA_FIRST))
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
