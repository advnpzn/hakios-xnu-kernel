#!/usr/bin/env python3
"""Select verified XPC caches for a local restore. No Apple files go in the kernel."""
import hashlib
from pathlib import Path
import plistlib
import struct
import sys
import zipfile

# The StaticTrustCache IM4P digest in the iPhone12,1 24B119 BuildManifest.
# Pin it independently of the copy of the manifest supplied to the builder.
PIN = bytes.fromhex('11d652a9198f0535fa741b843c981004b03886e6db470696031c79288b22401c'
                    '5eacef69725a3b908f65e172a72e55a3')
RESTORE = 'iPhone12,1_27.2_24B119_Restore.ipsw'
SIGNED = ('launchd.plist', 'extensions.plist')
ENDPOINTS = 'foreground_user_endpoints.plist'
ENDPOINTS_SHA256 = '5b7dd00ede7d1311a4bf0553ec7e9cf4d0c69d6ab76aa5628809c28f90ab8218'


def check(value, why):
    if not value:
        raise ValueError('restore XPC: ' + why)


def static_cache(source):
    with zipfile.ZipFile(source / RESTORE) as archive:
        manifest = plistlib.loads(archive.read('BuildManifest.plist'))
        entry = manifest['BuildIdentities'][0]['Manifest']['StaticTrustCache']
        check(manifest['ProductBuildVersion'] == '24B119' and
              manifest['SupportedProductTypes'] == ['iPhone12,1'] and entry['Digest'] == PIN,
              'wrong restore or static trust cache')
        info = archive.getinfo(entry['Info']['Path'])
        check(info.file_size == 90505, 'unexpected static trust cache size')
        im4p = archive.read(info)
    check(hashlib.sha384(im4p).digest() == PIN, 'static trust cache digest mismatch')
    # The pinned IM4P above wraps a version 2 trust cache in its OCTET STRING.
    table = im4p[25:]
    version, count = struct.unpack_from('<I16xI', table)
    check(version == 2 and 24 + 24 * count == len(table), 'invalid static trust cache')
    return {cdhash for cdhash, kind, flags in struct.iter_unpack('<20sBB2x', table[24:])
            if kind == 2 and flags == 0}


def verified_hash(data, signature, trusted):
    """Check a detached SHA-256 CodeDirectory against a trust-cache entry and all file pages."""
    check(44 <= len(signature) <= 65536, 'signature size')
    magic, total, count, slot, offset = struct.unpack_from('>5I', signature)
    check(magic == 0xfade0cc0 and total == len(signature) and count == 4 and
          slot == 0 and offset == 12 + 8 * count and offset + 96 <= total, 'signature layout')
    magic, size, version, flags, hashes, ident, special, pages, limit, width, kind, platform, log = \
        struct.unpack_from('>9I4B', signature, offset)
    check(magic == 0xfade0c02 and version == 0x20500 and offset + size <= total and
          (width, kind, log) == (32, 2, 12) and special == 2 and
          96 <= ident < hashes - width * special and hashes + width * pages == size and
          limit == len(data) and pages == (len(data) + 4095) // 4096, 'CodeDirectory layout or file size')
    cd = signature[offset:offset + size]
    cdhash = hashlib.sha256(cd).digest()[:20]
    check(cdhash in trusted, 'CodeDirectory missing from the pinned static trust cache')
    for page in range(pages):
        digest = hashlib.sha256(data[page * 4096:(page + 1) * 4096]).digest()
        check(digest == cd[hashes + page * width:hashes + (page + 1) * width], f'page {page} changed')
    return cdhash


def restore(source):
    trusted = static_cache(source)
    root = source / 'signed-xpc'
    if not root.exists():
        root = source / 'rootfs/System/Library/xpc'
    files = {}
    for name in (*SIGNED, *(s + '.sig' for s in SIGNED), ENDPOINTS):
        path = root / name
        check(path.is_file() and path.resolve() == source.resolve() / path.relative_to(source) and
              0 < path.stat().st_size <= 4 << 20, 'missing or invalid file ' + name)
        files[name] = path.read_bytes()
    check(hashlib.sha256(files[ENDPOINTS]).hexdigest() == ENDPOINTS_SHA256, 'endpoint list changed')
    hashes = tuple(verified_hash(files[s], files[s + '.sig'], trusted) for s in SIGNED)
    check(len(set(hashes)) == len(SIGNED), 'duplicate signed cache')
    check('LaunchDaemons' in plistlib.loads(files['launchd.plist']), 'wrong launchd cache')
    return files, hashes


def header(hashes):
    rows = ['{' + ','.join(f'0x{byte:02x}' for byte in digest) + '}' for digest in hashes]
    return '#define HAKIOS_XPC_CDHASHES {' + ','.join(rows) + '}'


if __name__ == '__main__':
    print(header(restore(Path(sys.argv[1]))[1]))
