#!/usr/bin/env python3
"""The gram product works with the standard board readers. No private package is needed."""
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / 'device/xiaomi/gram'
sys.path.insert(0, str(HERE))

import build  # noqa: E402
import configure  # noqa: E402
import radio  # noqa: E402
import storage  # noqa: E402
import volumes  # noqa: E402

sys.path.insert(0, str(ROOT / 'tools/apfs'))
import mkapfs  # noqa: E402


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
                self.assertIn('systrace=0', args)
                self.assertEqual('-v' in args, stage != 'darwin')
                services = {a for a in args if a.startswith(('hakios_watchdog=', 'hakios_driverkit='))}
                self.assertEqual(services, {'hakios_watchdog=120', 'hakios_driverkit=1'} if stage == 'darwin' else set())
                count = {'bench2': 2, 'bench7': 7, 'storage': 7}.get(stage, 1)
                if stage in (*configure.GPU_STAGES, *configure.RADIO_STAGES, *configure.DISK_STAGES):
                    count = 7
                seconds = 50 if stage == 'touch_live' or stage in configure.GPU_STAGES else 14
                flags = build.loader_flags(profile)
                self.assertIn('-DUSB_KEEP_BELOW=0xc0000000ULL', flags.split())
                boot = build.PRODUCT['boot']
                self.assertLessEqual(int(boot['payload_base'], 0) + int(boot['payload_size'], 0),
                                     int(boot['usb_keep_below'], 0))
                if stage == 'storage':
                    seconds = 30
                if stage in configure.DISK_STAGES:
                    seconds = 360 if stage == 'darwin' else 45
                    self.assertIn('-DRAM_STORAGE_DATA=3145728', flags)
                    self.assertTrue({'ufs_write=1', 'root_apfs=ufs_darwin', 'var_apfs=1'} <= set(args))
                else:
                    self.assertNotIn('RAM_STORAGE_DATA', flags)
                    self.assertFalse(any(a.startswith(('ufs_write=', 'root_apfs=', 'var_apfs=')) for a in args))
                access = stage in configure.STORAGE_STAGES
                self.assertEqual('-DRAM_STORAGE_PARTITION=userdata' in flags, access)
                self.assertEqual('-DRAM_EXTRA_START=0xa1800000ULL' in flags, access)
                self.assertEqual('-DRAM_EXTRA_END=0xbcc00000ULL' in flags, access)
                if access:
                    self.assertTrue({'wifi=0', 'adsp=0', 'sound=0', 'gpu=0'} <= set(args))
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


class Storage(unittest.TestCase):
    """Synthetic GPT and APFS records. No phone IDs, UEFI or IPSW required."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name).resolve()

    @staticmethod
    def gpt(entries=None):
        entries = entries or [('recovery', 100, 199), ('super', 200, 399), ('userdata', 400, 5000000)]
        last = 5000005
        table = bytearray(4 * storage.BLOCK)
        for i, (name, start, end) in enumerate(entries):
            storage.ENTRY.pack_into(table, i * 128, b't' * 16, bytes([1 + i]) * 16,
                                    start, end, 0, name.encode('utf-16-le'))

        def header(backup):
            data = bytearray(storage.HEADER.pack(
                b'EFI PART', 0x10000, storage.HEADER.size, 0, 0, last if backup else 1, 1 if backup else last,
                6, last - 5, b'u' * 16, last - 4 if backup else 2, 128, 128, zlib.crc32(table)))
            struct.pack_into('<I', data, 16, zlib.crc32(data))
            return data.ljust(storage.BLOCK, b'\0')

        mbr = bytearray(storage.BLOCK)
        mbr[450], mbr[510:512] = 0xee, b'\x55\xaa'
        return mbr + header(False) + table, table + header(True)

    def test_private_gpt(self):
        front, rear = self.gpt()
        own = storage.geometry(front, rear)
        self.assertEqual(storage.check_window(own), dict(first_lba=400, blocks=4999601, write_first=3145728))
        for sector in (0, 1, 2):
            damaged = front.copy()
            damaged[4096 * sector + (450 if not sector else 62)] ^= 1
            with self.assertRaises(ValueError):
                storage.geometry(damaged, rear)
        names = [('recovery', 100, 199), ('super', 200, 399)]
        for bad in ([('userdata', 399, 4500000)], [('userdata', 400, 5000)],
                    [('userdata', 400, 4000000), ('userdata', 4000010, 4800000)],
                    [('unknown', 400, 4500000)], [('userdata', 400, 5000010)]):
            with self.assertRaises(ValueError):
                storage.geometry(*self.gpt(names + bad))
        other = self.gpt(names + [('userdata', 400, 4800000)])
        with self.assertRaisesRegex(ValueError, 'disagree'):
            storage.geometry(front, other[1])
        with self.assertRaises(ValueError):
            storage.check_window(dict(own, write_first=1024))

    @staticmethod
    def container(seed):
        block = bytearray(4096)
        struct.pack_into('<4sIQ', block, 32, b'NXSB', 4096, 1)
        block[72:88] = bytes([seed]) * 16
        a = b = 0
        for word, in struct.iter_unpack('<I', block[8:]):
            a = (a + word) % 0xffffffff
            b = (b + a) % 0xffffffff
        c = 0xffffffff - (a + b) % 0xffffffff
        struct.pack_into('<II', block, 0, c, 0xffffffff - (a + c) % 0xffffffff)
        return block

    def test_system_libraries_are_staged_without_modifying_restore(self):
        lib = self.out / 'cryptex/os/usr/lib'
        dest = self.out / 'rootfs/usr/lib'
        for d in (dest, lib):
            d.mkdir(parents=True)
        for name in volumes.OS_LIBRARIES:
            (lib / name).write_bytes(name.encode())
        for name, target in volumes.OS_LINKS.items():
            (lib / name).symlink_to(target)
        (lib / 'unexpected.dylib').write_bytes(b'extra')
        root = mkapfs.read_tree(str(self.out / 'rootfs'))
        volumes.system_libraries(self.out, root, mkapfs)
        entries = root.children['usr'].children['lib'].children
        self.assertEqual(set(entries), set(volumes.OS_LIBRARIES) | set(volumes.OS_LINKS))
        self.assertFalse(list(dest.iterdir()))
        for name in volumes.OS_LIBRARIES:
            self.assertEqual(Path(entries[name].source).read_bytes(), name.encode())
        for name, target in volumes.OS_LINKS.items():
            self.assertEqual(entries[name].target, target.encode())
        existing = dest / storage.TRAMPOLINES[0]
        existing.write_bytes(existing.name.encode())
        root = mkapfs.read_tree(str(self.out / 'rootfs'))
        volumes.system_libraries(self.out, root, mkapfs)
        existing.write_bytes(b'conflict')
        with self.assertRaisesRegex(ValueError, 'conflicting System file'):
            volumes.system_libraries(self.out, root, mkapfs)
        self.assertEqual(existing.read_bytes(), b'conflict')
        existing.unlink()
        root = mkapfs.read_tree(str(self.out / 'rootfs'))
        bad_link = lib / 'libstdc++.6.dylib'
        bad_link.unlink()
        bad_link.symlink_to('../../outside')
        with self.assertRaisesRegex(ValueError, 'unexpected link'):
            volumes.system_libraries(self.out, root, mkapfs)
        fake = lib / storage.TRAMPOLINES[0]
        fake.unlink()
        fake.symlink_to(storage.TRAMPOLINES[1])
        with self.assertRaisesRegex(ValueError, 'invalid OS library'):
            volumes.system_libraries(self.out, root, mkapfs)

    def test_darwin_checks_use_the_os_trampolines(self):
        version = plistlib.dumps(dict(ProductVersion='27.2', ProductBuildVersion='24B119',
                                      SupportedProductTypes=['iPhone12,1']))
        (self.out / 'BuildManifest.plist').write_bytes(version)
        (self.out / 'var.skel').write_bytes(b'd\t755\t0\t0\t/private/var/mobile\n')
        for rel in storage.STOCK_FILES:
            f = self.out / rel
            f.parent.mkdir(exist_ok=True, parents=True)
            f.write_bytes(version if rel.endswith('.plist') else rel.encode())
        checks = storage.darwin_inputs(self.out)['stock-files']
        self.assertEqual(len(checks), 7 * 8)
        for i, name in enumerate(('libobjc-trampolines.dylib', 'libffi-trampolines.dylib'), 4):
            data = ('cryptex/os/usr/lib/' + name).encode()
            self.assertEqual(struct.unpack_from('<II', checks, i * 8), (len(data), zlib.crc32(data)))
        (self.out / storage.STOCK_FILES[4]).unlink()
        with self.assertRaisesRegex(ValueError, 'libobjc-trampolines'):
            storage.darwin_inputs(self.out)

    def test_only_firmware_spans_change(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            paths = [d / name for name in ('system.apfs', 'SystemRoot', 'OS', 'App')]
            for i, path in enumerate(paths):
                path.write_bytes(self.container(i + 1))
            geometry = storage.check_window(storage.geometry(*self.gpt()))
            profile = dict(storage=geometry, stage='disk', product='gram', system_partition='userdata')
            sums = {'system.apfs': build.image.sha256(paths[0].read_bytes())}
            (d / 'manifest.json').write_text(json.dumps(dict(profile=profile, sha256=sums)))
            total, spans = volumes.update(d, paths[1:])
            file = d / 'update.sparse'
            volumes.sparse(file, total, spans)
            volumes.sparse(file, total, spans, verify=True)
            plan = list(volumes.chunks(total, spans))
            self.assertEqual([(kind, n) for kind, n, _, _ in plan],
                             [(volumes.SKIP, 1)] + [(volumes.RAW, 1)] * 3 + [(volumes.SKIP, total - 4)])
            file.write_bytes(file.read_bytes()[:-1])
            with self.assertRaises(ValueError):
                volumes.sparse(file, total, spans, verify=True)
            with self.assertRaises(ValueError):
                volumes.update(d, [paths[0], *paths[2:]])
            bad = paths[2].read_bytes()[:-1] + b'x'
            paths[2].write_bytes(bad)
            with self.assertRaisesRegex(ValueError, 'checksum'):
                volumes.update(d, paths[1:])
            with self.assertRaises(ValueError):
                list(volumes.chunks(8, [(3, paths[0], 0, 1), (3, paths[1], 0, 1)]))


if __name__ == '__main__':
    unittest.main()
