#!/usr/bin/env python3
"""The gram product works with the standard board readers. No private package is needed."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / 'device/xiaomi/gram'
sys.path.insert(0, str(HERE))

import build  # noqa: E402
import configure  # noqa: E402


class Gram(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name).resolve()
        self.phone = configure.select()
        self.board = dict(boot=dict(bootargs='rd=md0 vtimer_intid=19 fbwidth=0 fbheight=0 bootcpu=7 '
                                    'ufs=0 rtc=0 cpufreq=0 thermal=1 loader_return_after=14'.split()))

    def test_only_one_hardware_target(self):
        self.assertEqual(self.phone['model'], 5)
        self.assertEqual(self.phone['sku'], 'M2003J6CI')
        self.assertEqual(self.phone['product'], 'gram')
        self.assertEqual(self.phone['panel'], 'huaxing')
        with self.assertRaises(ValueError):
            configure.select('full')
        with self.assertRaises(ValueError):
            build.boot_line(self.board, 'other')
        self.assertEqual(build.selection(self.phone), 'gram_huaxing_first')
        self.assertIn('-DRAM_PLATFORM=platform_gram', build.loader_flags(self.phone))
        env = build.environment(self.phone, self.out)
        self.assertEqual(env['HAKIOS_BOARD'], 'gram')
        self.assertEqual(env['HAKIOS_DEVICES'], str(self.out))

    def test_stages_are_explicit_and_isolated(self):
        selected = set()
        for stage in configure.STAGES:
            with self.subTest(stage=stage):
                profile = configure.select(stage)
                name = build.selection(profile)
                self.assertNotIn(name, selected)
                selected.add(name)
                self.assertIn('-DRAM_SELECTION=' + name, build.loader_flags(profile))
                args = build.boot_line(self.board, stage).split()
                self.assertEqual(len(args), len({word.split('=')[0] for word in args}))
                count = {'bench2': 2, 'bench7': 7}.get(stage, 1)
                self.assertTrue({f'cpus={count}', 'vtimer_intid=19', 'bootcpu=7', 'rd=md0', 'thermal=1',
                                 'ufs=0', 'cpufreq=0', 'wifi=0', 'gpu=0',
                                 'loader_return_after=50' if stage == 'touch_live' else 'loader_return_after=14'} <= set(args))
                self.assertIn('touchscreen=1' if stage in ('touch', 'touch_live') else 'touchscreen=0', args)
                if stage in ('touch', 'touch_live', 'therm'):
                    self.assertIn('battery=2', args)
                if stage == 'light':
                    self.assertTrue({'buttons=0', 'backlight=2', 'bl_level=600'} <= set(args))
                elif stage == 'probe':
                    self.assertTrue({'buttons=1', 'backlight=1'} <= set(args))
                else:
                    self.assertTrue({'buttons=0', 'backlight=0'} <= set(args))
        self.board['boot']['bootargs'].append('ufs=1')
        with self.assertRaisesRegex(ValueError, 'defaults'):
            build.boot_line(self.board)
        self.board['boot']['bootargs'][-1] = 'wifi=1'
        with self.assertRaisesRegex(ValueError, 'defaults'):
            build.boot_line(self.board)

    def test_local_firmware_is_excluded_from_shipping_artifacts(self):
        from types import SimpleNamespace
        for stage in configure.TOUCH_STAGES:
            with self.assertRaisesRegex(ValueError, 'local firmware'):
                build.build(configure.select(stage), SimpleNamespace(headers_only=False, uefi=False, zip=True))

    def test_firmware_size_and_complement(self):
        import struct
        data = bytearray(400)
        struct.pack_into('>HH4xHH', data, 0x100, 160, 0xffff - 160, 40, 0xffff - 40)
        build.touch_firmware(data)
        for bad in (b'', data[:0x11f], data[:-1], data + bytes(0x40000)):
            with self.assertRaises(ValueError):
                build.touch_firmware(bad)
        data[0x10b] ^= 1
        with self.assertRaises(ValueError):
            build.touch_firmware(data)

    def test_package_search_and_shadowing(self):
        local = self.out / 'internal'
        external = self.out / 'external'
        with patch.object(build.boards, 'DEVICES', local), patch.object(build.boards, 'ROOT', self.out), \
                patch.dict(os.environ, HAKIOS_DEVICES=str(external)):
            with self.assertRaisesRegex(ValueError, 'make device'):
                build.package_dir()
            for parent in [external, local]:
                package = parent / 'gram'
                package.mkdir(parents=True)
                (package / 'board.dts').touch()
                if parent == external:
                    with self.assertRaisesRegex(ValueError, 'incomplete'):
                        build.package_dir()
                (package / 'soc.dtsi').touch()
                if parent == external:
                    self.assertEqual(build.package_dir(), package)
            with self.assertRaisesRegex(ValueError, 'shadows'):
                build.package_dir()
            os.environ.pop('HAKIOS_DEVICES')
            self.assertEqual(build.package_dir(), local / 'gram')

    def test_hardware_match_cannot_be_inferred_from_the_framebuffer(self):
        evidence = dict(msm_id=[443, 0], board_id=[0x60022, 1], product='gram',
                        panel='dsi_ft8756_huaxing_vid_display', sku='M2003J6CI')
        configure.verify_identity(self.phone, **evidence)
        for key, bad in [('msm_id', [443, 1]), ('board_id', [0x60022, 2]), ('board_id', [0x40022, 1]),
                         ('panel', 'unknown'), ('sku', 'other'), ('product', 'other')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                configure.verify_identity(self.phone, **dict(evidence, **{key: bad}))

    def test_uefi_must_be_for_the_selected_overlay(self):
        for name in build.mkboot.UEFI_FILES:
            (self.out / name).write_bytes(b'test data')
        sample = '/ { qcom,msm-id = <443 0>; qcom,board-id = <0x60022 1>; };'
        with patch.object(build, 'run', return_value=sample):
            self.assertEqual(build.check_uefi(self.phone, self.out, {}), (b'test data',) * 3)
        for bad in (sample.replace('443', '1'), sample.replace('0x60022', '0x40022'), sample * 2):
            with patch.object(build, 'run', return_value=bad), self.assertRaises(ValueError):
                build.check_uefi(self.phone, self.out, {})

    def test_the_product_never_falls_through_to_opencore(self):
        command = [sys.executable, ROOT / 'tools/package.py']
        products = subprocess.check_output(command + ['--list-devices'], text=True)
        self.assertIn('hakios_gram', products)
        self.assertIn('hakios_redwood', products)
        env = dict(os.environ, MODEL='other', PANEL='')
        for args, expected in [([], 'without MODEL or PANEL'), (['--mode', 'full'], 'RAM diagnostics'),
                               (['--soc', 'sm7325'], 'without SoC')]:
            result = subprocess.run(command + ['--device', 'gram', '--out', self.out] + args,
                                    env=env, text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(expected, result.stderr)
            self.assertFalse((self.out / 'EFI').exists())


if __name__ == '__main__':
    unittest.main()
