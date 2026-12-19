#!/usr/bin/env python3
"""Locate sampled LaunchServices opens in a matching local Gram System image."""
import argparse
from functools import lru_cache
from pathlib import Path
import re
import subprocess


SAMPLE = re.compile(r'apfs: lsd device (\d+) opens (\d+) distinct_min (\d+) parent (\d+)')
STAGED = '/private/var/staged_system_apps'
DIRECTORIES = {
    '/Applications': ('system app', '.app'),
    STAGED: ('staged app', '.app'),
    '/System/Library/AppPlaceholders': ('placeholder', '.app'),
    '/System/Library/ExtensionKit/Extensions': ('ExtensionKit', '.appex'),
    '/System/Library/CoreServices': ('core app', '.app'),
    '/System/Library/Frameworks': ('framework', '.framework'),
    '/System/Library/PrivateFrameworks': ('private framework', '.framework'),
}


def listing(reader, image, directory):
    raw = subprocess.check_output([reader, 'ls', image, directory or '/'],
                                  stderr=subprocess.DEVNULL, timeout=30)
    result = []
    for row in raw.decode('utf-8', errors='replace').splitlines():
        fields = row.split(None, 5)
        if len(fields) == 6 and fields[4].isdecimal():
            result.append((int(fields[4]), fields[0], fields[5]))
    return result


def describe(entries, oid):
    """mkapfs numbers nodes in preorder. Sibling ID ranges bound each subtree,
    while apfs-tool ls preserves directory order. Require an exact parent ID
    and an Info.plist. Never echo app names or container paths."""
    path = ''
    parts = []
    for _ in range(32):
        rows = entries(path)
        match = max((row for row in rows if row[0] <= oid), default=None)
        if not match or match[1] != 'd':
            break
        parent, _, name = match
        group = DIRECTORIES.get(path)
        if path.rsplit('/', 1)[-1] in ('PlugIns', 'Extensions') and not group:
            group = ('plug-in', '.appex')
        if group:
            label, suffix = group
            names = [n for _, kind, n in rows if kind == 'd' and n.endswith(suffix)]
            if path == STAGED:
                # storage.py writes stock-apps in sorted order, excluding
                # existing names. The bootstrap appends aliases in that order.
                existing = {n for _, _, n in entries('/Applications')}
                names = sorted(n for n in names if n not in existing)
            if name in names:
                parts.append(f'{label} {names.index(name) + 1}/{len(names)}')
        path += '/' + name
        if parent == oid:
            if any(n == 'Info.plist' for _, _, n in entries(path)):
                return ', '.join(parts) or 'other bundle'
            break
    return 'unmapped'


def samples(lines, entries):
    """A log can contain both the live sample and a replay on return."""
    seen = set()
    for line in lines:
        match = SAMPLE.search(line)
        if not match or match.groups() in seen:
            continue
        seen.add(match.groups())
        device, count, lower, parent = match.groups()
        label = describe(entries, int(parent)) if device == '0' else 'other volume'
        yield f'{count} opens, at least {lower} distinct files, {label}'


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('log', type=Path)
    cli.add_argument('system', type=Path)
    cli.add_argument('--apfs-tool', default='apfs-tool')
    args = cli.parse_args()

    @lru_cache(maxsize=512)
    def entries(path):
        return listing(args.apfs_tool, args.system, path)

    try:
        with args.log.open(errors='replace') as source:
            rows = list(samples(source, entries))
    except (OSError, subprocess.SubprocessError):
        cli.error('check the log, System image and apfs-tool')
    if not rows:
        cli.error('no bundle samples found, use GRAM_IO_CHECK=1 and wait for lsd')
    print(*rows, sep='\n')


if __name__ == '__main__':
    main()
