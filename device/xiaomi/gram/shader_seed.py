#!/usr/bin/env python3
"""Warm the A618 stage cache from a private on-device profile."""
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


# Only the observed, unlinked SpringBoard and Setup pairs. The same function name
# can appear in more than one library. Aliases aren't stage keys.
SB_LINK = re.compile(r'ArcturusEngine\[(SpringBoard|Setup|iconservicesagent) (\d+)\]: link (\d+) (.*)', re.ASCII)
SB_REQUEST = re.compile(r'request target (\d+) samples ([124]) linked 0 bytes [1-9]\d*/[1-9]\d*', re.ASCII)
SB_STAGE = re.compile(r'([vf]s) ([A-Za-z_]\w{0,255}) \([^()\s]+\) '
                      r'(?:0|1 0=([a-f0-9]{1,16})(?:\+1=([a-f0-9]{1,16}))?)', re.ASCII)
SB_OK = re.compile(r'ok target (\d+) samples ([124]) linked 0 in \d+\.\d+ ms', re.ASCII)
# Name pairs and presence of a required uint4 at index zero in each stage.
RENDERBOX_PAIRS = {
    ('uber_vertex', 'uber_fragment'): (False, True),
    ('plane__vertex', 'plane_color_fragment'): (False, True),
    ('plane__vertex', 'accumulator_color_fragment'): (False, True),
    ('plane__vertex', 'filter_distance_fragment'): (False, True),
    ('plane__vertex', 'filter_blur_fragment'): (False, True),
    ('path_distance_vertex', 'path_distance_fragment'): (True, False),
    ('path_interior_vertex', 'path_interior_fragment'): (True, False),
    ('primitive_image_vertex', 'primitive_image_fragment'): (True, True),
}
SIRI_PAIRS = {('siriChipVert', 'siriChipFrag'), ('shadowGenVert', 'shadowFrag'),
              ('compSphereVert', 'compositeSphere'), ('quadGen', 'blitNearest'), ('sphereVert', 'sphereFrag')}


def springboard_jobs(lines):
    """Replay only complete successful requests, including explicit zeroes."""
    pending = {}
    for line in lines:
        record = SB_LINK.fullmatch(line.rstrip('\r\n'))
        if not record:
            continue
        process, pid, job, payload = record.groups()
        key = process, pid, job
        entry = pending.pop(key, None)
        if req := SB_REQUEST.fullmatch(payload):
            if len(pending) < 512:
                pending[key] = {'request': req.groups()}
        elif entry:
            stage = SB_STAGE.fullmatch(payload)
            if stage and stage[1] not in entry:
                kind, name, low, high = stage.groups()
                value = '-' if low is None else '0=' + low
                if high is not None:
                    value += ':' + high
                entry[kind] = (name, value)
                pending[key] = entry
                continue
            ok = SB_OK.fullmatch(payload)
            if not ok or ok.groups() != entry['request'] or 'vs' not in entry or 'fs' not in entry:
                continue
            vs, vc = entry['vs']
            fs, fc = entry['fs']
            pair = (vs, vc, fs, fc, ok[2])
            if RENDERBOX_PAIRS.get((vs, fs)) == (vc != '-', fc != '-'):
                yield 'renderbox_sha256', pair
            allowed = ('0=0', '0=1') if vs == 'siriChipVert' else ('-',)
            if process == 'SpringBoard' and (vs, fs) in SIRI_PAIRS and fc == '-' and vc in allowed:
                yield 'siri_sha256', pair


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


def read_jobs(logs, select=jobs):
    result = set()
    for path in logs:
        with path.open(encoding='utf-8', errors='replace') as stream:
            for pair in select(stream):
                result.add(pair)
                require(len(result) <= 256, 'too many shader pairs')
    require(result, f'no complete unlinked shader pairs for {select.__name__}')
    return sorted(result)


def prepare(source, output, logs, previous=None, setup_text=False, springboard=False):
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
        if springboard:
            for key, pair in read_jobs(logs, springboard_jobs):
                library = metal.OPTIONAL_LIBRARIES[key]
                if key not in info:
                    info[key] = hashlib.sha256(metal.shader_library(source / library)).hexdigest()
                pairs.append((library, pair))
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
    parser.add_argument('--springboard', action='store_true', help='include profiled RenderBox and SiriUICore pairs')
    parser.add_argument('logs', type=Path, nargs='+', help='private GRAM_METAL_CHECK=1 logs')
    args = parser.parse_args()
    try:
        count = prepare(args.restore, args.output, args.logs, args.previous, args.setup_text, args.springboard)
    except (ValueError, OSError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    print(f'Packaged {count} A618 shader stages for GRAM_METAL_SEED')


if __name__ == '__main__':
    main()
