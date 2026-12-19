#!/usr/bin/env python3
"""The Miatoll product, its selected external package and the normal HakiOS readers."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / 'device/xiaomi/miatoll'
sys.path.insert(0, str(HERE))

import build  # noqa: E402
import configure  # noqa: E402


class Miatoll(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name).resolve()
        self.phone = configure.select('M2003J6CI', 'huaxing')

    def test_require_both_a_unique_product_and_the_active_panel(self):
        self.assertEqual(configure.select('gram', 'huaxing'), self.phone)
        self.assertEqual(configure.select('5', 'huaxing'), self.phone)
        self.assertEqual(configure.select('M2003J6A1I', 'tianma')['model'], 1)
        for model, panel in [('curtana', 'tianma'), ('6', 'tianma'), ('gram', 'unknown'), ('gram', None), ('', '')]:
            with self.subTest(model=model, panel=panel), self.assertRaises(ValueError):
                configure.select(model, panel)
        with self.assertRaises(ValueError):
            configure.select('gram', 'huaxing', 'full')

    def test_each_model_and_display_uses_one_family_row(self):
        self.assertEqual([r['model'] for r in configure.DATA['models']], list(range(6)))
        self.assertEqual(set(configure.DATA['panels']), {'huaxing', 'tianma', 'nt36672c'})
        self.assertEqual(set(configure.DATA['boards']), {'curtana', 'joyeuse', 'excalibur', 'gram'})
        self.assertEqual(len({r['sku'] for r in configure.DATA['models']}), 6)
        checked = set()
        for row in configure.DATA['models']:
            for key in configure.DATA['panels']:
                for stage in configure.STAGES:
                    if stage in ('bench2', 'bench7') and row['model'] != 5:
                        with self.assertRaisesRegex(ValueError, 'unverified secondary cores'):
                            configure.select(row['model'], key, stage)
                        continue
                    if stage == 'light' and (row['model'], key) != (5, 'huaxing'):
                        with self.assertRaisesRegex(ValueError, 'no measured WLED route'):
                            configure.select(row['model'], key, stage)
                        continue
                    profile = configure.select(row['model'], key, stage)
                    name = build.selection(profile)
                    self.assertNotIn(name, checked)
                    checked.add(name)
                    with self.subTest(selection=name):
                        directory = configure.package(profile, self.out / name)
                        self.assertEqual(directory.name, 'miatoll')
                        self.assertEqual(len(list(directory.parent.glob('*/board.dts'))), 1)
                        self.assertEqual(json.loads((directory / 'selection.json').read_text()), profile)
                        board = build.read_package(profile, directory)
                        self.assertEqual(board['boot']['fastboot_product'], row['product'])
                        count = {'bench2': 2, 'bench7': 7}.get(stage, 1)
                        self.assertEqual(board['boot']['cpus'], count)
                        self.assertEqual(board['soc'], 'sm7125')
                        self.assertEqual(board['thermal']['floor_mhz'], [300, 652])
                        self.assertEqual(board['loader']['fb_base'], int(build.PRODUCT['framebuffer'], 0))
                        self.assertEqual(board['loader'].get('qcom_restart_reason'),
                                         0x146aa65c if row['product'] == 'gram' else None)
                        self.assertEqual(board['loader'].get('qcom_pon_gen2_channel'),
                                         154 if row['product'] == 'gram' else None)
                        self.assertEqual(board['uefi']['header_version'], 1)
                        self.assertNotIn('storage', board)
                        words = build.boot_line(board).split()
                        self.assertEqual(len(words), len({word.split('=')[0] for word in words}))
                        self.assertTrue({f'cpus={count}', 'vtimer_intid=19', 'bootcpu=7', 'rd=md0', 'thermal=1',
                                         'ufs=0', 'cpufreq=0', 'touchscreen=0', 'wifi=0', 'gpu=0',
                                         'loader_return_after=14'} <= set(words))
                        wled = row['product'] == 'gram' and key == 'huaxing'
                        self.assertEqual(board['backlight']['type'], 'pm6150l-wled' if wled else 'soft')
                        if wled:
                            self.assertEqual(board['backlight']['wled_channel'], 213)
                        else:
                            self.assertIsNone(profile['wled'])
                        if stage in ('first', 'bench1', 'bench2', 'bench7'):
                            self.assertEqual(board['features'], [])
                            self.assertTrue({'buttons=0', 'backlight=0'} <= set(words))
                        elif stage == 'light':
                            self.assertEqual(board['features'], ['backlight-wled5'])
                            self.assertTrue({'buttons=0', 'backlight=2', 'bl_level=600'} <= set(words))
                            self.assertIn('requests restoration', (directory / 'README.md').read_text())
                        else:
                            self.assertEqual('backlight-wled5' in board['features'], wled)
                            self.assertIn('backlight=1' if wled else 'backlight=0', words)
                            self.assertIn('buttons=1', words)
                        self.assertIn('-DRAM_SELECTION=' + name, build.loader_flags(profile))
        self.assertEqual(len(checked), 18 * 3 + 1 + 2 * 3)

    def test_no_replacement_and_no_silent_shadowing(self):
        directory = configure.package(self.phone, self.out / 'selected')
        self.assertEqual(configure.package(self.phone, directory.parent), directory)
        with self.assertRaises(ValueError):
            configure.package(configure.select(4, 'huaxing'), directory.parent)
        (directory / 'README.md').write_text('local notes\n')
        with self.assertRaises(ValueError):
            configure.package(self.phone, directory.parent)
        self.assertEqual((directory / 'README.md').read_text(), 'local notes\n')
        configure.package(self.phone, self.out / 'internal')
        with patch.object(build.boards, 'DEVICES', self.out / 'internal'), \
                patch.dict(os.environ, HAKIOS_DEVICES='previous'):
            with self.assertRaisesRegex(ValueError, 'shadows'):
                build.read_package(self.phone, directory)
            self.assertEqual(os.environ['HAKIOS_DEVICES'], 'previous')

    def test_hardware_match_cannot_be_inferred_from_the_framebuffer(self):
        evidence = dict(msm_id=[443, 0], board_id=[0x60022, 1], product='gram',
                        panel='dsi_ft8756_huaxing_vid_display')
        configure.verify_identity(self.phone, **evidence)
        for key, bad in [('msm_id', [443, 1]), ('board_id', [0x60022, 2]), ('board_id', [0x40022, 1]),
                         ('panel', 'dsi_nt36675_tianma_vid_display'), ('sku', 'M2002F4LG'), ('product', 'joyeuse')]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                configure.verify_identity(self.phone, **dict(evidence, **{key: bad}))
        shared = configure.select('0', 'huaxing')
        evidence.update(board_id=[0x20022, 1], product='curtana')
        with self.assertRaisesRegex(ValueError, 'SKU'):
            configure.verify_identity(shared, **evidence)
        configure.verify_identity(shared, **evidence, sku='M2003J6A1G')

    def test_uefi_must_be_for_the_selected_overlay(self):
        for name in build.mkboot.UEFI_FILES:
            (self.out / name).write_bytes(b'test data')
        sample = '/ { qcom,msm-id = <443 0>; qcom,board-id = <0x60022 1>; };'
        with patch.object(build, 'run', return_value=sample):
            self.assertEqual(build.check_uefi(self.phone, self.out, {}), (b'test data',) * 3)
            with self.assertRaisesRegex(ValueError, 'board ID'):
                build.check_uefi(configure.select('4', 'huaxing'), self.out, {})

    def test_the_product_never_falls_through_to_opencore(self):
        command = [sys.executable, ROOT / 'tools/package.py']
        products = subprocess.check_output(command + ['--list-devices'], text=True)
        self.assertIn('hakios_miatoll', products)
        self.assertIn('hakios_redwood', products)
        env = dict(os.environ, MODEL='', PANEL='')
        for args, expected in [([], 'MODEL and PANEL'), (['--mode', 'full'], 'RAM diagnostics'),
                               (['--soc', 'sm7325'], 'without SoC')]:
            result = subprocess.run(command + ['--device', 'miatoll', '--out', self.out] + args,
                                    env=env, text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(expected, result.stderr)
            self.assertFalse((self.out / 'EFI').exists())


if __name__ == '__main__':
    unittest.main()
