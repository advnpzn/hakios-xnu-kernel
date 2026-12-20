#!/usr/bin/env python3
"""Warm the A618 stage cache from a private on-device QuartzCore profile."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

import metal
from configure import require

ROOT = Path(__file__).resolve().parents[3]
TOOL = ROOT / 'graphics/arcturus/out/host-mesa-a618/stage-seed'
LIBRARY = 'rootfs/System/Library/Frameworks/QuartzCore.framework/default.metallib'
LINK = re.compile(r'ArcturusEngine\[backboardd (\d+)\]: link (\d+) (.*)')
REQUEST = re.compile(r'request target \d+ samples ([124]) linked 0 bytes [1-9]\d*/[1-9]\d*')
STAGE = re.compile(r'([vf]s) ([A-Za-z_]\w{0,255}) \([^()\s]*\) (\d{1,2})((?: \d{1,5}=[a-f0-9]{1,16})*)', re.ASCII)


def jobs(lines):
    """Pair stages by process and request. Drop incomplete, linked or vector specializations."""
    pending = {}
    for line in lines:
        record = LINK.fullmatch(line.rstrip('\r\n'))
        if not record:
            continue
        pid, job, payload = record.groups()
        key = pid, job
        if payload.startswith('request '):
            pending.pop(key, None)
            req = REQUEST.fullmatch(payload)
            if req and len(pending) < 512:
                pending[key] = {'samples': req[1]}
            continue
        if key not in pending:
            continue
        match = STAGE.fullmatch(payload)
        if not match:
            del pending[key]
            continue
        kind, name, count, constants = match.groups()
        values = constants.split()
        indices = [int(v.split('=')[0]) for v in values]
        if (len(values) != int(count) or len(values) > 64 or indices != sorted(set(indices)) or
                any(i > 65535 for i in indices) or kind in pending[key]):
            del pending[key]
            continue
        entry = pending[key]
        entry[kind] = (name, ','.join(values) or '-')
        if 'vs' in entry and 'fs' in entry:
            del pending[key]
            yield (*entry['vs'], *entry['fs'], entry['samples'])


def read_jobs(logs):
    result = set()
    for path in logs:
        with path.open(encoding='utf-8', errors='replace') as stream:
            for pair in jobs(stream):
                result.add(pair)
                require(len(result) <= 256, 'too many shader pairs')
    require(result, 'no complete, scalar, unlinked backboardd shader pairs')
    return sorted(result)


def prepare(source, output, logs, previous=None, setup_text=False):
    """Publish only complete stages and a manifest matching this compiler and restore."""
    require(TOOL.is_file(), 'build the A618 host stage compiler first')
    require(not output.exists() and not output.is_symlink(), 'use a new output directory')
    digest = hashlib.sha256(metal.preflight(source)).hexdigest()
    pairs = [(LIBRARY, pair) for pair in read_jobs(logs)]
    compiler = TOOL.read_bytes()
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        work = Path(temp) / 'work'
        if previous:
            info = metal.stage_seed(previous, work, compiler, digest, source)
        else:
            work.mkdir()
            info = {'files': {}, 'quartzcore_sha256': digest}
        if setup_text:
            # 24B119 SetupAssistantSupportUI, regular one-sample target.
            # Function constant zero enables antialiasing inside the fragment.
            info['setup_sha256'] = hashlib.sha256(metal.shader_library(source / metal.SETUP_LIBRARY)).hexdigest()
            pairs.append((metal.SETUP_LIBRARY, ('textVertex', '-', 'textFragment', '0=1', '1')))
        env = dict(os.environ, ARCTURUS_ENGINE_CACHE=str(work.resolve()))
        for library, pair in pairs:
            cmd = [TOOL, source / library, *pair]
            result = subprocess.run(cmd, env=env, check=True, text=True, stdout=subprocess.PIPE, timeout=240)
            build, generation, vertex, fragment = result.stdout.strip().split()
            require(info.setdefault('compiler', build) == build and
                    info.setdefault('generation', generation) == generation, 'inconsistent stage compiler')
            for name in (vertex, fragment):
                require(re.fullmatch(r'[0-9a-f]{8}-[0-9a-f]{32}\.stage', name), 'invalid output filename')
                info['files'][name] = hashlib.sha256((work / name).read_bytes()).hexdigest()
        manifest = json.dumps(info, sort_keys=True) + '\n'
        (work / 'seed.json').write_text(manifest)
        ready = Path(temp) / 'ready'
        metal.stage_seed(work, ready, compiler, digest, source)
        (ready / 'seed.json').write_text(manifest)
        ready.rename(output)
    return len(info['files'])


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--restore', type=Path, required=True, help='unpacked restore directory containing rootfs/')
    parser.add_argument('--output', type=Path, required=True, help='new private cache directory')
    parser.add_argument('--previous', type=Path, help='retain matching results from an earlier profile')
    parser.add_argument('--setup-text', action='store_true', help='include the 24B119 welcome text specialization')
    parser.add_argument('logs', type=Path, nargs='+', help='private GRAM_METAL_CHECK=1 logs')
    args = parser.parse_args()
    try:
        count = prepare(args.restore, args.output, args.logs, args.previous, args.setup_text)
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    print(f'Packaged {count} A618 shader stages for GRAM_METAL_SEED')


if __name__ == '__main__':
    main()
