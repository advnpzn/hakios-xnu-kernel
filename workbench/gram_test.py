#!/usr/bin/env python3
"""The gram product works with the standard board readers. No private package is needed."""
import os
from pathlib import Path
import struct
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
import radio  # noqa: E402


class Gram(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name).resolve()
        self.phone = configure.select()
        self.phone['system_partition'] = 'userdata'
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
                if stage in configure.STORAGE_STAGES:
                    profile['system_partition'] = 'userdata'
                name = build.selection(profile)
                self.assertNotIn(name, selected)
                selected.add(name)
                self.assertIn('-DRAM_SELECTION=' + name, build.loader_flags(profile))
                args = build.boot_line(self.board, stage).split()
                self.assertEqual(len(args), len({word.split('=')[0] for word in args}))
                count = {'bench2': 2, 'bench7': 7, 'storage': 7}.get(stage, 1)
                if stage in (*configure.GPU_STAGES, *configure.RADIO_STAGES, *configure.DISK_STAGES):
                    count = 7
                seconds = 50 if stage == 'touch_live' or stage in configure.GPU_STAGES else 14
                flags = build.loader_flags(profile)
                if stage == 'storage':
                    seconds = 30
                if stage in configure.DISK_STAGES:
                    seconds = 240 if stage == 'darwin' else 45
                    self.assertIn('-DRAM_STORAGE_DATA=3145728', flags)
                    self.assertTrue({'ufs_write=1', 'root_apfs=ufs_darwin', 'var_apfs=1'} <= set(args))
                else:
                    self.assertNotIn('RAM_STORAGE_DATA', flags)
                    self.assertFalse(any(a.startswith(('ufs_write=', 'root_apfs=', 'var_apfs=')) for a in args))
                access = stage in configure.STORAGE_STAGES
                self.assertEqual('-DRAM_STORAGE_PARTITION=userdata' in flags, access)
                if stage in configure.RADIO_STAGES:
                    level, seconds = configure.RADIO_STAGES[stage]
                    self.assertIn(f'sm7125_radio={level}', args)
                    self.assertIn(f'-DRAM_RADIO_STAGE={level}', flags)
                    self.assertIn(f'-DRAM_RADIO_SECONDS={seconds}', flags)
                else:
                    self.assertNotIn('-DRAM_RADIO', flags)
                    self.assertFalse(any(a.startswith('sm7125_radio=') for a in args))
                if stage in configure.GPU_STAGES:
                    self.assertIn(f'a618_draw={configure.GPU_STAGES[stage]}', args)
                else:
                    self.assertFalse(any(a.startswith('a618_draw=') for a in args))
                self.assertTrue({f'cpus={count}', 'vtimer_intid=19', 'bootcpu=7', 'rd=md0', 'thermal=1',
                                 ('ufs=2' if access else 'ufs=0'), 'cpufreq=0', 'wifi=0', 'gpu=0',
                                 f'loader_return_after={seconds}'} <= set(args))
                self.assertIn('touchscreen=1' if stage in ('touch', 'touch_live') else 'touchscreen=0', args)
                if stage in configure.LOCAL_STAGES or stage == 'therm':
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
        for stage in configure.LOCAL_STAGES:
            with self.assertRaisesRegex(ValueError, 'local firmware'):
                build.build(configure.select(stage), SimpleNamespace(headers_only=False, uefi=False, zip=True))

    def test_radio_metadata_must_fit_the_selected_reservation(self):
        meta = bytearray(148)
        meta[:6] = b'\x7fELF\x01\x01'
        struct.pack_into('<I', meta, 28, 52)
        struct.pack_into('<HH', meta, 42, 32, 3)
        layout = dict(memory=0x84000000, memory_size=8192, segments=2)
        for i in range(2):
            struct.pack_into('<8I', meta, 52 + 32 * i, 1, 0, 0, layout['memory'] + 4096 * i, 4, 4096, 0, 0)
            (self.out / f'modem.b{i:02}').write_bytes(bytes(4))
        (self.out / 'modem.mdt').write_bytes(meta)
        radio.validate_modem(self.out, layout)
        with self.assertRaises(ValueError):
            radio.validate_modem(self.out, dict(layout, segments=3))
        (self.out / 'modem.b01').write_bytes(bytes(3))
        with self.assertRaises(ValueError):
            radio.validate_modem(self.out, layout)
        (self.out / 'modem.b01').write_bytes(bytes(4))
        struct.pack_into('<I', meta, 52 + 32 + 12, layout['memory'])
        (self.out / 'modem.mdt').write_bytes(meta)
        with self.assertRaises(ValueError):
            radio.validate_modem(self.out, layout)

    def test_only_valid_temporary_inputs(self):
        for ssid in ('', 'a' * 33, 'a\nb', 'a\0b'):
            with self.assertRaises(ValueError):
                radio.network_profile(ssid, 'example passphrase')
        self.assertEqual(len(radio.network_profile('a' * 32, 'example passphrase')), 98)
        for area in ('nan,1', '90,181', '0,0,0'):
            with self.assertRaises(ValueError):
                radio.area_hint(area)
        self.assertEqual(radio.area_hint('1.234,-2.346'), struct.pack('<dd', 1.23, -2.35))

    def test_a618_private_inputs(self):
        for name in build.GPU_FILES:
            (self.out / name).write_bytes(bytes(8))
        meta = bytearray(148)
        meta[:6] = b'\x7fELF\x01\x01'
        struct.pack_into('<I', meta, 28, 52)
        struct.pack_into('<HH', meta, 42, 32, 3)
        struct.pack_into('<8I', meta, 116, 1, 0, 0, 0, 8, 4096, 0, 0)
        (self.out / 'a615_zap.mdt').write_bytes(meta)
        (self.out / 'a615_zap.b00').write_bytes(meta[:100])
        (self.out / 'a615_zap.b01').write_bytes(meta[100:])
        (self.out / 'a618_gmu.bin').write_bytes(bytes(32768))
        (self.out / 'unrelated.img').write_bytes(bytes(8))
        self.assertEqual(set(build.gpu_firmware(self.out, 8192)), set(build.GPU_FILES))
        with self.assertRaises(ValueError):
            build.gpu_firmware(self.out, 512)
        (self.out / 'a615_zap.b01').write_bytes(bytes(4))
        with self.assertRaises(ValueError):
            build.gpu_firmware(self.out, 8192)

    def test_firmware_size_and_complement(self):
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
