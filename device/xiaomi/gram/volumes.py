#!/usr/bin/env python3
"""Prepare local Android sparse images for Gram. No USB or device operations.

init creates a NEW filesystem and destroys existing data if installed.
update writes only three adjacent APFS containers between the recovery
volume and the protected layout record. It requires an initialized phone.
"""
import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import tempfile

from configure import require
from storage import BLOCK, DATA_FIRST, MIN_DATA, STOCK_FILES, TRAMPOLINES, darwin_inputs

HEADER = struct.Struct('<I4H4I')
CHUNK = struct.Struct('<HHII')
RAW, SKIP = 0xcac1, 0xcac3
MAX_RAW = (64 << 20) // BLOCK
COPY = 4 << 20

# The standalone libraries in 24B119's OS cryptex. Do not import whole
# directories, follow host symlinks, or replace a different System file.
OS_LIBRARIES = (*TRAMPOLINES, 'libLogRedirect.dylib', 'libMTLHud.dylib',
                'libMetalMetricsInterpose.dylib', 'libglInterpose.dylib',
                'libramrod.dylib', 'libstdc++.6.0.9.dylib')
OS_LINKS = {'libstdc++.6.dylib': 'libstdc++.6.0.9.dylib', 'libstdc++.dylib': 'libstdc++.6.dylib'}
SYSTEM_ROLE = 1
OS_CRYPTEX = '/System/Cryptexes/OS'
VOLUME_LINKS = {'Preboot': b'../../private/preboot', 'Data': b'../../private/var'}
CRYPTEX_LINKS = {'OS': b'../../private/preboot/Cryptexes/OS', 'App': b'../../private/preboot/Cryptexes/App'}
ZONEINFO = b'/var/db/timezone/zoneinfo'


def child_dir(parent, name):
    node = parent.children.get(name)
    require(node and stat.S_ISDIR(node.mode), 'missing directory ' + name)
    return node


def system_link(parent, name, target, mkapfs):
    old = parent.children.get(name)
    if old:
        require(stat.S_ISLNK(old.mode) and old.target == target, 'conflicting System link ' + name)
    else:
        parent.children[name] = mkapfs.Node(name, stat.S_IFLNK | 0o755, target=target)


def restore_system_links(source, root):
    """Undo the unpacker's rootfs prefix without following any link on the host."""
    # As in darwin/tools/mkimage26.py:device_target. Targets may live on a
    # cryptex mounted later, so the host's realpath is not a device path.
    path = source / 'rootfs'
    prefixes = {os.fsencode(path.absolute()), os.fsencode(path.resolve())}

    def visit(directory):
        for node in directory.children.values():
            if stat.S_ISDIR(node.mode):
                visit(node)
            elif stat.S_ISLNK(node.mode) and node.target.startswith(b'/'):
                for prefix in prefixes:
                    if node.target == prefix or node.target.startswith(prefix + b'/'):
                        target = node.target[len(prefix):] or b'/'
                        require(b'..' not in target.split(b'/'), 'System link escapes restore root')
                        node.target = target
                        break
                else:
                    require(b'/rootfs/' not in node.target, 'System link names a different restore root')

    visit(root)
    # A missing leading slash otherwise resolves below /usr/share/var.
    share = child_dir(child_dir(root, 'usr'), 'share')
    child_dir(share, 'zoneinfo.default')
    zone = share.children.get('zoneinfo')
    require(zone and stat.S_ISLNK(zone.mode) and zone.target in (ZONEINFO, ZONEINFO[1:], b'../..' + ZONEINFO),
            'unexpected System zoneinfo link')
    zone.target = ZONEINFO


def system_libraries(source, root, mkapfs):
    """Supply the restore's /usr/lib view in memory, before System is packed."""
    lib = source / 'cryptex/os/usr/lib'
    require(lib.resolve() == source.resolve() / 'cryptex/os/usr/lib', 'unexpected OS library path')
    dest = child_dir(child_dir(root, 'usr'), 'lib')
    system = child_dir(root, 'System')
    cryptexes = child_dir(system, 'Cryptexes')
    for name, target in CRYPTEX_LINKS.items():
        old = cryptexes.children.get(name)
        require(old and stat.S_ISLNK(old.mode) and old.target == target, 'unexpected cryptex link ' + name)
    if 'Volumes' not in system.children:
        system.children['Volumes'] = mkapfs.Node('Volumes', stat.S_IFDIR | 0o755)
    for name, target in VOLUME_LINKS.items():
        system_link(child_dir(system, 'Volumes'), name, target, mkapfs)
    for name in (*OS_LIBRARIES, *OS_LINKS):
        path = lib / name
        if name in OS_LINKS:
            require(path.is_symlink() and os.readlink(path) == OS_LINKS[name], 'unexpected link ' + name)
        else:
            require(path.is_file() and not path.is_symlink() and 0 < path.stat().st_size <= 32 << 20,
                    'missing or invalid OS library ' + name)
        system_link(dest, name, (OS_CRYPTEX + '/usr/lib/' + name).encode(), mkapfs)


def verify_files(source, images, reader):
    """Check the actual packed paths, including decompression, before transfer."""
    darwin_inputs(source)

    def read(action, name, *path):
        return subprocess.check_output([reader, action, images / (name + '.apfs'), *path], timeout=60)

    def match(name, path, expected, link=False):
        mode = re.search(rb'(?m)^mode\s+([0-7]+)\s', read('stat', name, path))
        kind = stat.S_ISLNK if link else stat.S_ISREG
        require(mode and kind(int(mode[1], 8)), name + ' wrong file type at ' + path)
        data = read('cat', name, path)
        require(data == expected, name + ' differs from restore at ' + path)
        print(name, path, len(data), 'link matched' if link else 'bytes matched')

    role = re.search(rb'\[0\] System\s+role 0x([0-9a-fA-F]+)\s', read('info', 'System'))
    require(role and int(role[1], 16) == SYSTEM_ROLE, 'expected an APFS System-role volume with cryptex links')
    for name, target in CRYPTEX_LINKS.items():
        match('System', '/System/Cryptexes/' + name, target, True)
    for name, target in VOLUME_LINKS.items():
        match('System', '/System/Volumes/' + name, target, True)
    match('System', '/usr/share/zoneinfo', ZONEINFO, True)
    match('System', '/System/Library/LocationBundles/MercuryPosterExtension.appex',
          b'/System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex', True)
    for rel in (*STOCK_FILES, *('cryptex/os/usr/lib/' + name for name in OS_LIBRARIES if name not in TRAMPOLINES)):
        cryptex = rel.startswith('cryptex/os/')
        path = '/' + rel.removeprefix('rootfs/').removeprefix('cryptex/os/')
        data = (source / rel).read_bytes()
        match('OS' if cryptex else 'System', path, data)
        if cryptex and path.startswith('/usr/lib/'):
            match('System', path, (OS_CRYPTEX + path).encode(), True)
    for name, target in OS_LINKS.items():
        path = '/usr/lib/' + name
        match('OS', path, target.encode(), True)
        match('System', path, (OS_CRYPTEX + path).encode(), True)


def pack(source, out, checker):
    """Lossless filesystem compression only. Leave the restore tree intact."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/apfs'))
    import mkapfs
    darwin_inputs(source)
    require(not out.resolve().is_relative_to(source.resolve()), 'put images outside the restore tree')
    out.mkdir(mode=0o700)
    for name, rel in [('System', 'rootfs'), ('OS', 'cryptex/os'), ('App', 'cryptex/app')]:
        path = source / rel
        require(path.is_dir() and not path.is_symlink(), 'missing ' + rel)
        print('Building ' + name, flush=True)
        root = mkapfs.read_tree(str(path))
        root.children.pop('.done', None)  # marker made on the host during unpack
        if name == 'System':
            restore_system_links(source, root)
            system_libraries(source, root, mkapfs)
        with tempfile.TemporaryDirectory(dir=out) as tmp, tempfile.TemporaryFile(dir=out) as spool:
            file = Path(tmp) / (name + '.apfs')
            volume = mkapfs.Volume(0, name, root, True, 1792740000 * 10**9, spool,
                                   workers=3 if name == 'OS' else 7,
                                   role=SYSTEM_ROLE if name == 'System' else 0)
            container = mkapfs.Container([volume], 512, '27.2-24B119-' + name)
            container.layout()
            container.write(str(file))
            spool.truncate(0)
            count, _ = superblock(file)
            subprocess.run([checker, '-cw', file], check=True)
            file.rename(out / file.name)
            print(f'{name} verified, {count} blocks', flush=True)
            del container, volume, root


def superblock(path):
    require(path.is_file() and not path.is_symlink(), 'expected a regular APFS file')
    with path.open('rb') as f:
        header = f.read(BLOCK)
    require(len(header) == BLOCK, 'missing container header')
    magic, unit, count = struct.unpack_from('<4sIQ', header, 32)
    uid = header[72:88]
    require(magic == b'NXSB' and unit == BLOCK and count and count * BLOCK == path.stat().st_size and
            any(uid), 'incorrect APFS size, UUID or block size')
    a = b = 0
    for (word,) in struct.iter_unpack('<I', header[8:]):
        a += word
        b += a
    mod = 0xffffffff
    lo = mod - (a + b) % mod
    require(header[:8] == struct.pack('<II', lo, mod - (a + lo) % mod), 'bad APFS header checksum')
    return count, uid


def product(directory):
    manifest = json.loads((directory / 'manifest.json').read_text())
    profile = manifest['profile']
    require(profile['product'] == 'gram' and profile['stage'] == 'disk' and
            profile['system_partition'] == 'userdata', 'need the private disk product')
    geometry = profile['storage']
    require(geometry['write_first'] == DATA_FIRST and geometry['blocks'] >= DATA_FIRST + MIN_DATA and
            0 < geometry['first_lba'] < 2**32 - geometry['blocks'], 'unexpected partition window')
    recovery = directory / 'system.apfs'
    count, uid = superblock(recovery)
    require(count < DATA_FIRST and hashlib.sha256(recovery.read_bytes()).hexdigest() ==
            manifest['sha256']['system.apfs'], 'recovery image or build changed')
    return recovery, count, uid, geometry


def allocated(path):
    """Only the data filesystem is sparse. Inspect every extent of the new blank volume."""
    size = path.stat().st_size
    with path.open('rb') as src:
        pos = 0
        while pos < size:
            try:
                start = os.lseek(src.fileno(), pos, os.SEEK_DATA)
            except OSError as problem:
                if problem.errno != errno.ENXIO:
                    raise
                break
            end = os.lseek(src.fileno(), start, os.SEEK_HOLE)
            require(pos <= start < end <= size and start % BLOCK == 0 and end % BLOCK == 0,
                    'unusable host filesystem extents')
            yield start // BLOCK, (end - start) // BLOCK
            pos = end


def fresh(directory, work, mkapfs, checker):
    recovery, count, uid, window = product(directory)
    size = window['blocks'] - DATA_FIRST
    data = work / 'Data.apfs'
    with data.open('xb') as f:
        f.truncate(size * BLOCK)
    subprocess.run([mkapfs, '-s', '-L', 'Data', data], check=True)
    for path in (recovery, data):
        subprocess.run([checker, '-cw', path], check=True)
    blocks, data_uid = superblock(data)
    require(blocks == size and data_uid != uid, 'unexpected Data container')
    stamp = work / 'layout'
    stamp.write_bytes(struct.pack('<8s4Q16s16s', b'HKSPLIT1', window['first_lba'], DATA_FIRST,
                                  count, size, uid, data_uid).ljust(BLOCK, b'\0'))
    runs = list(allocated(data))
    require(runs and runs[0][0] == 0, 'no data superblock')
    return window['blocks'], [(0, recovery, 0, count), (DATA_FIRST - 1, stamp, 0, 1),
                              *((DATA_FIRST + at, data, at, n) for at, n in runs)]


def update(directory, images):
    _, at, uid, window = product(directory)
    require(len(images) == 3, 'need System, OS and App containers, in order')
    ids, spans = {uid}, []
    for path in images:
        count, cid = superblock(path)
        require(cid not in ids and at + count < DATA_FIRST, 'duplicate container or firmware does not fit')
        ids.add(cid)
        spans.append((at, path, 0, count))
        at += count
    return window['blocks'], spans


def chunks(total, spans):
    pos = 0
    for start, path, source, count in spans:
        require(pos <= start and 0 < count <= total - start and source >= 0 and
                (source + count) * BLOCK <= path.stat().st_size, 'invalid or overlapping image span')
        if pos < start:
            yield SKIP, start - pos, None, 0
        pos = start + count
        while count:
            n = min(count, MAX_RAW)
            yield RAW, n, path, source
            count -= n
            source += n
    if pos < total:
        yield SKIP, total - pos, None, 0


def sparse(file, total, spans, verify=False):
    """Write/compare every chunk, including skips over the untouched volumes."""
    plan = list(chunks(total, spans))
    with file.open('rb' if verify else 'xb') as stream:
        def emit(data):
            if verify:
                require(stream.read(len(data)) == data, 'sparse stream mismatch')
            else:
                stream.write(data)

        emit(HEADER.pack(0xed26ff3a, 1, 0, HEADER.size, CHUNK.size, BLOCK, total, len(plan), 0))
        for kind, count, path, at in plan:
            length = count * BLOCK if kind == RAW else 0
            emit(CHUNK.pack(kind, 0, count, CHUNK.size + length))
            if length:
                with path.open('rb') as src:
                    src.seek(at * BLOCK)
                    while length:
                        data = src.read(min(COPY, length))
                        require(data, 'short source image')
                        emit(data)
                        length -= len(data)
        if verify:
            require(not stream.read(1), 'unexpected bytes at end of image')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--product', type=Path, help='private disk/boot directory for init or update')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--apfsck', default='apfsck')
    actions = parser.add_subparsers(dest='action', required=True)
    files = actions.add_parser('pack', help='create three local APFS files from an unpacked 27.2 directory')
    files.add_argument('--source', type=Path, required=True)
    check = actions.add_parser('verify', help='compare the packed System and OS files in --out with the restore')
    check.add_argument('--source', type=Path, required=True)
    check.add_argument('--apfs-tool', default='apfs-tool')
    init = actions.add_parser('init', help='prepare a destructive first install')
    init.add_argument('--mkapfs', default='mkapfs', help='apfsprogs mkapfs')
    fw = actions.add_parser('update', help='preserve the disk recovery image, layout block and Data')
    for label in ('system', 'os', 'app'):
        fw.add_argument('--' + label, type=Path, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    try:
        if args.action == 'verify':
            verify_files(args.source, args.out, args.apfs_tool)
            return
        require(not args.out.exists(), 'choose a new output path')
        if args.action == 'pack':
            pack(args.source, args.out, args.apfsck)
            return
        require(args.product, 'init and update require --product')
        with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
            work = Path(tmp)
            if args.action == 'init':
                total, spans = fresh(args.product, work, args.mkapfs, args.apfsck)
            else:
                paths = [args.system, args.os, args.app]
                total, spans = update(args.product, paths)
                for path in paths:
                    subprocess.run([args.apfsck, '-cw', path], check=True)
            image = work / 'image.sparse'
            sparse(image, total, spans)
            sparse(image, total, spans, verify=True)
            os.link(image, args.out)
            print(f'{args.action} verified, {total} blocks, {args.out.stat().st_size} transfer bytes')
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
