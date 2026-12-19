#!/usr/bin/env python3
"""Compare the two fixed kernel draws with the open A618 fixture encoder."""
import argparse
from pathlib import Path
import re
import subprocess


def check(program, qemu=None):
    driver = Path(__file__).resolve().parents[3] / 'drivers/board'
    source = (driver / 'adreno_a618.c').read_text()
    table = source.split('static const uint32_t a630_protect[32] = {', 1)[1].split('};', 1)[0]
    rules = [(int(lo, 0), int(length, 0)) for lo, length in
             re.findall(r'A618_PROTECT_\w+\((0x\w+), (0x\w+)\)', table)]
    if len(rules) != 32:
        raise ValueError('unexpected CP register protection table')
    for options, filename in [([], 'a618_draw_data.h'), (['--color'], 'a618_color_data.h')]:
        command = [qemu, '-cpu', 'cortex-a76', program, *options] if qemu else [program, *options]
        if subprocess.check_output(command, timeout=30) != (driver / filename).read_bytes():
            raise ValueError(f'{filename} differs from the encoder output')
        regs = [int(r, 0) for r in subprocess.check_output([*command, '--registers'], timeout=30).split()]
        if len(regs) != 299 or regs != sorted(set(regs)):
            raise ValueError(f'{filename} has unexpected register destinations')
        for reg in regs:
            if not 0 <= reg < rules[-1][0] or any(lo <= reg <= lo + length for lo, length in rules):
                raise ValueError(f'{filename} targets a protected register at {reg:#x}')
    print('Both fixed A618 draws match the encoder and avoid the protected register spans.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', help='path to qemu-aarch64 for a static AArch64 build')
    parser.add_argument('program', type=Path, help='compiled A618 fixture encoder')
    args = parser.parse_args()
    check(args.program.resolve(), args.qemu)
