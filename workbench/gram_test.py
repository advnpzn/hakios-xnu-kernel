#!/usr/bin/env python3
"""The gram product works with the standard board readers. No private package is needed."""
import hashlib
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
import catalog  # noqa: E402
import configure  # noqa: E402
import metal  # noqa: E402
import qemu_gram  # noqa: E402
import radio  # noqa: E402
import sensor_firmware as sensors  # noqa: E402
import shader_seed  # noqa: E402
import storage  # noqa: E402
import thermal_profile  # noqa: E402
import volumes  # noqa: E402
import xpc_trust  # noqa: E402

sys.path.insert(0, str(ROOT / 'tools/apfs'))
import mkapfs  # noqa: E402


class Trust(unittest.TestCase):
    def test_detached(self):
        data = b'x' * 4096 + b'y'
        cd = bytearray(168 + 64)
        struct.pack_into('>9I4B', cd, 0, 0xfade0c02, len(cd), 0x20500, 0x10002, 168,
                         96, 2, 2, len(data), 32, 2, 0, 12)
        cd[168:] = hashlib.sha256(data[:4096]).digest() + hashlib.sha256(data[4096:]).digest()
        digest = hashlib.sha256(cd).digest()[:20]
        sig = struct.pack('>5I24x', 0xfade0cc0, 44 + len(cd), 4, 0, 44) + cd
        self.assertEqual(xpc_trust.verified_hash(data, sig, {digest}), digest)
        for payload, blob, entries in ((data[:-1], sig, {digest}), (data[:-1] + b'x', sig, {digest}),
                                       (data, sig, set()), (data, sig[1:], {digest}),
                                       (data, sig[:-1], {digest}), (data, sig[:32], {digest})):
            with self.assertRaises(ValueError):
                xpc_trust.verified_hash(payload, blob, entries)


class SensorFiles(unittest.TestCase):
    def test_relocatable_adsp(self):
        layout = dict(memory=0x600000, memory_size=8192)
        end = 52 + 32 * 4
        data = bytearray(end + 16)
        data[:6] = b'\x7fELF\x01\x01'
        struct.pack_into('<I', data, 28, 52)
        struct.pack_into('<HH', data, 42, 32, 4)
        struct.pack_into('<8I', data, 52, 0, 0, 0, 0, end, 0, 7 << 24, 0)
        struct.pack_into('<8I', data, 84, 0, 4096, 0, 0, 16, 4096, 2 << 24, 4096)
        struct.pack_into('<8I', data, 116, 1, 0, 0, 0x3000, 4, 4096, 1 << 27, 0)
        struct.pack_into('<8I', data, 148, 1, 0, 0, 0x2000, 0, 4096, 1 << 27, 0)
        parts = {'adsp.mdt': data, 'adsp.b02': b'fake'}
        with patch.object(sensors, 'read_image', side_effect=lambda _, name: parts[name]):
            self.assertEqual(sensors.firmware(None, layout), parts)
            with self.assertRaises(ValueError):
                sensors.firmware(None, dict(layout, memory_size=4096))
            for where, value in ((84 + 4, 1024), (116 + 24, 0), (148 + 12, 0x3000), (116 + 12, 0xfffffffc)):
                changed = data.copy()
                struct.pack_into('<I', changed, where, value)
                parts['adsp.mdt'] = changed
                with self.assertRaises(ValueError):
                    sensors.firmware(None, layout)
            parts.update({'adsp.mdt': data, 'adsp.b02': b'bad'})
            with self.assertRaises(ValueError):
                sensors.firmware(None, layout)

    def test_sensor_manifest(self):
        config = ''.join(f'file={k}=/{sensors.SOC}/{k}\n' for k in sensors.KEYS)
        config += f'file=output=/{sensors.REG}\n'
        fixtures = {'etc/sensors': {'sns_reg_config': config.encode()},
                    'etc/sensors/config': {'sample.json': b'{}'},
                    'sensors/registry/registry': {'one': b'value', 'sensors_registry': b''}}

        def fake(image, name, listing=False):
            if name == 'build.prop':
                return b'ro.board.platform=atoll\nro.product.vendor.device=gram\n'
            if listing:
                return ''.join(f'/8/100644/0/0/{k}/{len(v)}/\n' for k, v in fixtures[name].items()).encode()
            parent, key = name.rsplit('/', 1)
            return fixtures[parent][key]

        with patch.object(sensors, 'read_image', side_effect=fake):
            inputs = sensors.sensor_files(None, None)
            self.assertEqual(len(inputs), 3)
            self.assertEqual(inputs[sensors.REG + '/one'], b'value')
            combined = sensors.combine({}, inputs, {})
            self.assertEqual(combined['sensors/manifest'].decode().splitlines(), sorted(inputs))
            fixtures['etc/sensors/config']['../escape'] = b'bad'
            with self.assertRaises(ValueError):
                sensors.sensor_files(None, None)
        with patch.object(sensors, 'read_image', return_value=b'ro.product.vendor.device=other\n'):
            with self.assertRaises(ValueError):
                sensors.sensor_files(None, None)
        for bad in (b'/1/120777/0/0/x/2/\n', b'/1/100600/0/0/x/2/\n' * 2, b'/1/100600/0/0/a../2/\n'):
            with patch.object(sensors, 'read_image', return_value=bad), self.assertRaises(ValueError):
                sensors.ls(None, 'fixture')

    def test_socinfo_is_minimal(self):
        raw = dict(format=6, soc_id=configure.HARDWARE['msm_id'][0], version=(3 << 16) + 4,
                   hw_platform=34, platform_version=0x10002, platform_subtype_id=3)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'input.json'
            src.write_text(json.dumps(raw))
            files = sensors.socinfo(src)
            self.assertEqual(len(files), 6)
            self.assertEqual(files[sensors.SOC + '/revision'], b'3.4\n')
            self.assertEqual(files[sensors.SOC + '/platform_subtype'], b'strange_2a\n')
            self.assertEqual(files[sensors.SOC + '/platform_version'], b'65538\n')
            with self.assertRaises(ValueError):
                sensors.board_files(src.parent)
            for path, data in files.items():
                (src.parent / Path(path).name).write_bytes(data)
            self.assertEqual(sensors.board_files(src.parent), files)
            for change in (dict(format=5), dict(format=1 << 16), dict(soc_id=0), dict(hw_platform=11),
                           dict(version=True), dict(platform_version=-1), dict(extra=0), dict(version=1 << 32)):
                src.write_text(json.dumps({**raw, **change}))
                with self.assertRaises(ValueError):
                    sensors.socinfo(src)
            src.write_text('{"format":6,' + json.dumps(raw)[1:])
            with self.assertRaises(ValueError):
                sensors.socinfo(src)


class Gram(unittest.TestCase):
    def test_local_thermal_profile(self):
        keys = ['TG0B', 'Tc0x', 'Tg2x', 'TN0n'] + [f'P{i:03}' for i in range(58)]
        sensors = [{'4CharCode': key, 'requiresWatchDog': n < 49} for n, key in enumerate(keys)]
        config = dict.fromkeys(['needsPushingTSFDtoDisplayDriver', 'monitorsCameraSensors',
                                'shouldDispatchVirtualTemp', 'enableSendingMaxTempToDisplayDriver'], True)
        data = plistlib.dumps(dict(Sensors=sensors, generalProductConfig=config, thermalMitigationLimits={'limit': 1}))
        profile = plistlib.loads(thermal_profile.adapt(data))
        self.assertEqual({r['matchName'] for r in profile['Sensors']}, set(thermal_profile.KEYS))
        self.assertTrue(all(r['requiresWatchDog'] and not r['synthSensor'] for r in profile['Sensors']))
        self.assertEqual(profile['thermalMitigationLimits'], {'limit': 1})
        sensors.pop()
        with self.assertRaises(ValueError):
            thermal_profile.adapt(plistlib.dumps(dict(Sensors=sensors)))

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

    def test_metal_kernel_selection(self):
        metal_profile = configure.select('darwin_metal')
        with patch.dict(os.environ, KERNEL_CONFIG='RELEASE', GRAM_KERNEL_CONFIG='DEVELOPMENT'):
            self.assertEqual(build.environment(metal_profile, self.out)['KERNEL_CONFIG'], 'DEVELOPMENT')
        with patch.dict(os.environ, GRAM_KERNEL_CONFIG='RELEASE'):
            self.assertEqual(build.environment(metal_profile, self.out)['KERNEL_CONFIG'], 'RELEASE')
            with self.assertRaises(ValueError):
                build.environment(self.phone, self.out)
        for invalid in ('', 'release', 'DEBUG', '../RELEASE'):
            with patch.dict(os.environ, GRAM_KERNEL_CONFIG=invalid), self.assertRaises(ValueError):
                build.environment(metal_profile, self.out)

    def test_watchdog_diagnostics_preserve_startup_and_timer(self):
        stage = 'darwin_metal'
        self.assertNotIn('hakios_watchdog_trace', build.boot_line(self.board, stage))
        self.assertIn('apfs_cheap=0', build.boot_line(self.board, stage).split())
        self.assertNotIn('apfs_cheap', build.boot_line(self.board, 'darwin'))
        for trace, manual in (('1', '0'), ('2', '1')):
            with patch.dict(os.environ, GRAM_WATCHDOG_TRACE=trace, GRAM_MANUAL_BOOT=manual), self.assertRaises(ValueError):
                build.boot_line(self.board, stage)
        with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1', GRAM_MANUAL_BOOT='1',
                        GRAM_USTACKS='SpringBoard,thermalmonitord'):
            args = set(build.boot_line(self.board, stage).split())
            self.assertTrue({'hakios_watchdog=120', 'hakios_watchdog_trace=1', 'th_board=1', 'systrace=0',
                             'ustacks_at=30', 'ustacks_ms=10000', 'ustacks_count=0'} <= args)

        with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1', GRAM_MANUAL_BOOT='1',
                        GRAM_USTACKS='SpringBoard,chronod,backboardd'):
            args = set(build.boot_line(self.board, stage).split())
            self.assertTrue({'hakios_watchdog=120', 'ustacks_at=45', 'ustacks_ms=10000',
                             'ustacks=SpringBoard,chronod,backboardd'} <= args)

    def test_systrace_requires_supervision_and_one_ui_service(self):
        with patch.dict(os.environ, GRAM_WATCHDOG_OBSERVE='1', GRAM_MANUAL_BOOT='1'):
            with self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')
            with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1'):
                self.assertTrue({'hakios_watchdog=120', 'hakios_watchdog_observe=1', 'th_board=1',
                                 'battery=2'} <= set(build.boot_line(self.board, 'darwin_metal').split()))
        with patch.dict(os.environ, GRAM_SYSTRACE='SpringBoard', GRAM_MANUAL_BOOT='1'):
            with self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')
            with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1'):
                for name in ('SpringBoard', 'chronod', 'backboardd'):
                    with patch.dict(os.environ, GRAM_SYSTRACE=name):
                        line = build.boot_line(self.board, 'darwin_metal')
                        self.assertEqual([arg for arg in line.split() if arg.startswith('systrace')],
                                         ['systrace=1', 'systrace_name=' + name, 'systrace_live=1'])
                for invalid in ('1', '*', 'SpringBoard,chronod', 'chronod ufs=0'):
                    with patch.dict(os.environ, GRAM_SYSTRACE=invalid), self.assertRaises(ValueError):
                        build.boot_line(self.board, 'darwin_metal')

    def test_backboardd_profile_keeps_springboard_sampling_independent(self):
        stage = 'darwin_metal'
        with patch.dict(os.environ, GRAM_MANUAL_BOOT='1', GRAM_WATCHDOG_TRACE='1', GRAM_UI_PROFILE='backboardd'):
            for samples in ({}, dict(GRAM_USTACKS='SpringBoard', GRAM_SB_IPC='1')):
                with patch.dict(os.environ, **samples):
                    args = build.boot_line(self.board, stage).split()
                    self.assertEqual([arg for arg in args if arg.startswith('hakios_prof')],
                                     ['hakios_prof=backboardd', 'hakios_prof_secs=10'])
                    self.assertTrue({'loader_return_after=0', 'hakios_watchdog=120', 'hakios_watchdog_trace=1',
                                     'th_board=1', 'battery=2', 'thermal=1', 'systrace=0'} <= set(args))
                    self.assertNotIn('hakios_watchdog_observe=1', args)
                    self.assertNotIn('hakios_pmu=', ' '.join(args))
                    if samples:
                        self.assertTrue({'ustacks=SpringBoard', 'ustacks_threads=1', 'ustacks_ms=2000',
                                         'sb_ipc=1', 'cputop=20'} <= set(args))
                    else:
                        self.assertNotIn('ustacks=', ' '.join(args))
                    self.assertLess(len(' '.join(args)) + 90, 1024)
            for invalid in (dict(GRAM_MANUAL_BOOT='0'), dict(GRAM_WATCHDOG_TRACE='0'),
                            dict(GRAM_UI_PROFILE='all'), dict(GRAM_UI_PROFILE='backboardd thermal=0')):
                with patch.dict(os.environ, **invalid), self.assertRaises(ValueError):
                    build.boot_line(self.board, stage)
            with self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin')

    def test_sb_ipc_requires_supervised_main_thread_samples(self):
        with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1', GRAM_MANUAL_BOOT='1', GRAM_USTACKS='SpringBoard'):
            self.assertNotIn('sb_ipc=', build.boot_line(self.board, 'darwin_metal'))
            with patch.dict(os.environ, GRAM_SB_IPC='1'):
                args = set(build.boot_line(self.board, 'darwin_metal').split())
                self.assertTrue({'sb_ipc=1', 'ustacks_threads=1', 'ustacks=SpringBoard', 'ustacks_ms=2000',
                                 'hakios_watchdog=120', 'systrace=0'} <= args)
                with patch.dict(os.environ, GRAM_USTACKS='SpringBoard,backboardd,Setup'):
                    line = build.boot_line(self.board, 'darwin_metal')
                    self.assertTrue({'sb_ipc=1', 'ustacks_threads=1', 'ustacks=SpringBoard,backboardd,Setup',
                                     'ustacks_ms=2000', 'ustacks_count=0'} <= set(line.split()))
                    self.assertLess(len(line), 1024)
                    for mode in ('2', '3'):
                        with patch.dict(os.environ, GRAM_SB_IPC=mode):
                            self.assertIn('sb_ipc=' + mode, build.boot_line(self.board, 'darwin_metal').split())
                for overrides in (dict(GRAM_USTACKS='SpringBoard,backboardd'), dict(GRAM_WATCHDOG_TRACE='0'),
                                  dict(GRAM_MANUAL_BOOT='0'), dict(GRAM_SB_IPC='2'), dict(GRAM_SB_IPC='3'),
                                  dict(GRAM_USTACKS='SpringBoard,backboardd,Setup', GRAM_SB_IPC='4')):
                    with patch.dict(os.environ, overrides), self.assertRaises(ValueError):
                        build.boot_line(self.board, 'darwin_metal')

    def test_kernel_copy_with_both_configurations_built(self):
        profile = configure.select('darwin_metal')
        obj = self.out / 'BUILD/obj'
        obj.mkdir(parents=True)
        marker = struct.pack('<II', 0xfeedfacf, 0x0100000c) + profile['description'].encode() + b'\0'
        (self.out / 'warnings-ours.txt').touch()
        paths = {}
        for config in ('DEVELOPMENT', 'RELEASE'):
            paths[config] = obj / f'mach.{config.lower()}.bcm2837'
            paths[config].write_bytes(marker + f'/{config}_ARM64_BCM2837'.encode())
        with patch.object(build, 'run'), patch.object(build, 'HEADERS', ()):
            for config, path in paths.items():
                env = dict(XNU_SRC=self.out, XNUDEPS=self.out, KERNEL_CONFIG=config)
                build.build_kernel(profile, self.out, env)
                self.assertEqual((self.out / 'kernel').read_bytes(), path.read_bytes())
            paths['RELEASE'].write_bytes(paths['DEVELOPMENT'].read_bytes())
            with self.assertRaisesRegex(ValueError, 'wrong XNU kernel configuration'):
                build.build_kernel(profile, self.out, dict(env, KERNEL_CONFIG='RELEASE'))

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
                darwin = stage in configure.DARWIN_STAGES
                gpu = stage == configure.METAL_STAGE
                self.assertEqual('-v' in args, not darwin)
                services = {a for a in args if a.startswith(('hakios_watchdog=', 'hakios_driverkit='))}
                self.assertEqual(services, {'hakios_watchdog=120', 'hakios_driverkit=1'} if darwin else set())
                count = {'bench2': 2, 'bench7': 7, 'storage': 7}.get(stage, 1)
                if stage in (*configure.GPU_STAGES, *configure.RADIO_STAGES, *configure.DISK_STAGES):
                    count = 7
                seconds = 50 if stage == 'touch_live' or stage in configure.GPU_STAGES else 14
                flags = build.loader_flags(profile)
                self.assertEqual('-DRAM_STORAGE_METAL=1' in flags, gpu)
                self.assertEqual('metal.config' in build.environment(profile, self.out)['KCONFIG_FRAGMENTS'], gpu)
                self.assertIn('metal=1' if gpu else 'metal=0', args)
                self.assertEqual({a for a in args if a.startswith('metal_')},
                                 {'metal_all=1', 'metal_strict=1', 'metal_luma_boost=1'} if gpu else set())
                self.assertEqual('fb_boot_wait_ms=2000' in args, gpu)
                self.assertEqual('a618_dvfs=1' in args, gpu)
                self.assertIn('-DUSB_KEEP_BELOW=0xc0000000ULL', flags.split())
                boot = build.PRODUCT['boot']
                self.assertLessEqual(int(boot['payload_base'], 0) + int(boot['payload_size'], 0),
                                     int(boot['usb_keep_below'], 0))
                if stage == 'storage':
                    seconds = 30
                if stage in configure.DISK_STAGES:
                    seconds = 360 if darwin else 45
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
                    self.assertTrue({'wifi=0', 'adsp=0', 'sound=0', f'gpu={int(gpu)}'} <= set(args))
                if stage in configure.RADIO_STAGES:
                    level, seconds = configure.RADIO_STAGES[stage]
                    self.assertIn(f'sm7125_radio={level}', args)
                    self.assertIn(f'-DRAM_RADIO_STAGE={level}', flags)
                    self.assertIn(f'-DRAM_RADIO_SECONDS={seconds}', flags)
                    if stage in ('radio_preflight', 'wifi_gnss'):
                        self.assertTrue({'th_board=1', 'th_period_ms=100', 'battery=2'} <= set(args))
                else:
                    self.assertNotIn('-DRAM_RADIO', flags)
                    self.assertFalse(any(a.startswith('sm7125_radio=') for a in args))
                if stage in configure.GPU_STAGES:
                    self.assertIn(f'a618_draw={configure.GPU_STAGES[stage]}', args)
                else:
                    self.assertFalse(any(a.startswith('a618_draw=') for a in args))
                self.assertTrue({f'cpus={count}', 'vtimer_intid=19', 'bootcpu=7', 'rd=md0', 'thermal=1',
                                 ('ufs=2' if access else 'ufs=0'),
                                 'cpufreq=2' if stage in (configure.METAL_STAGE, 'radio_preflight', 'wifi_gnss') else 'cpufreq=0',
                                 'wifi=0', f'gpu={int(gpu)}',
                                 f'loader_return_after={seconds}'} <= set(args))
                self.assertIn('touchscreen=1' if gpu or stage in ('touch', 'touch_live') else 'touchscreen=0', args)
                if stage in configure.LOCAL_STAGES or stage == 'therm':
                    self.assertIn('battery=2', args)
                if gpu:
                    self.assertTrue({'buttons=1', 'backlight=2', 'bl_level=600'} <= set(args))
                elif stage == 'light':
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

    def test_combined_radio_needs_both_features(self):
        self.assertEqual(configure.LOC_STAGES, {'gnss', 'wifi_gnss'})
        self.assertEqual(configure.RADIO_STAGES['wifi_gnss'], (9, 300))
        self.assertEqual(configure.RADIO_STAGES['wifi'], (8, 120))
        self.assertEqual(configure.RADIO_STAGES['gnss'], (3, 300))
        profile = configure.select('wifi_gnss')
        with patch.object(radio, 'product', return_value=(profile, {}, '')), patch.object(radio, 'variable') as device:
            with self.assertRaisesRegex(ValueError, 'selected radio stage'):
                radio.stage_radio(self.out / 'wifi' / 'boot', self.out, False)
            device.assert_not_called()
        common = {'buttons-pmic', 'backlight-wled5', 'battery-pm6150', 'touch-ft8756'}
        radio_features = {'modem-sm7125', 'gnss-qmi-loc', 'wifi-wcn3990'}
        board = dict(soc=profile['soc'], description=profile['description'], boot=dict(fastboot_product='gram', cpus=1),
                     loader=dict(fb_base=int(build.PRODUCT['framebuffer'], 0), qcom_pon_gen2_channel=1, qcom_restart_reason=1),
                     uefi=dict(header_version=build.PRODUCT['boot']['header_version']), mpss_pas={},
                     backlight=dict(type='pm6150l-wled'), features=common | radio_features)
        for name in ('board.dts', 'soc.dtsi'):
            (self.out / name).touch()
        with patch.object(build, 'package_dir', return_value=self.out), \
                patch.object(build.boards, 'load', return_value=({}, {'gram': board})), \
                patch.object(build.mkboot, 'uefi_board', return_value=('gram', board['uefi'])):
            self.assertEqual(build.read_package(profile, self.out), board)
            for missing in radio_features:
                board['features'] = common | (radio_features - {missing})
                with self.subTest(missing=missing), self.assertRaisesRegex(ValueError, 'SM7125 radio'):
                    build.read_package(configure.select('wifi_gnss'), self.out)
        with patch.dict(os.environ, GRAM_MANUAL_BOOT='1'), self.assertRaises(ValueError):
            build.boot_line(self.board, 'wifi_gnss')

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
        sqe = self.out / 'a630_sqe.fw'
        sqe.unlink()
        sqe.symlink_to('unrelated.img')
        with self.assertRaisesRegex(ValueError, 'linked'):
            build.gpu_firmware(self.out, 8192)
        sqe.unlink()
        sqe.write_bytes(bytes(8))
        with self.assertRaises(ValueError):
            build.gpu_firmware(self.out, 512)
        (self.out / 'a615_zap.b01').write_bytes(bytes(4))
        with self.assertRaises(ValueError):
            build.gpu_firmware(self.out, 8192)

    def test_storage_loader_accepts_generated_command_lines(self):
        for source, stages in (('loader_storage_test', ('disk', 'darwin')),
                               ('loader_storage_metal_test', ('darwin_metal',))):
            parser = self.out / source
            subprocess.run(['cc', '-I', ROOT / 'arch/arm64/boot', ROOT / f'workbench/{source}.c',
                            '-o', parser], check=True)
            subprocess.run([parser, 'arguments'], check=True)
            for stage in stages:
                for check in ('0', '1'):
                    with patch.dict(os.environ, GRAM_METAL_CHECK=check, GRAM_USTACKS='lsd,backboardd,thermalmonitord'):
                        line = build.boot_line(self.board, stage)
                    subprocess.run([parser, 'cmdline', line], check=True)
                    self.assertNotEqual(subprocess.run([parser, 'cmdline', line + ' ufs_write=0']).returncode, 0)

    def test_stable_darwin_unit(self):
        file = self.out / 'unit'
        with patch.dict(os.environ, GRAM_UNIT_FILE=str(file), GRAM_LS_TRACE='1'):
            file.write_text('00123456789abcDE\n')
            for stage in ('darwin', 'darwin_metal'):
                self.assertIn('identity=00123456789abcde', build.boot_line(self.board, stage).split())
                self.assertIn('trace_open=lsd trace_open_path=LaunchServices', build.boot_line(self.board, stage))
            self.assertNotIn('identity=', build.boot_line(self.board, 'touch'))
            self.assertNotIn('trace_open', build.boot_line(self.board, 'touch'))
            for bad in ('', '1', '0' * 15 + 'X', 'f' * 16 + ' gpu=0', '0' * 17):
                file.write_text(bad)
                with self.assertRaises(ValueError):
                    build.boot_line(self.board, 'darwin_metal')

    def test_optional_darwin_wall_time(self):
        with patch.dict(os.environ, GRAM_EPOCH=''):
            self.assertNotIn('epoch=', build.boot_line(self.board, 'darwin_metal'))
        for bad in ('0', '-1700000000', '0123456789', '1700000000000', '1' * 9 + '٢', '1700000000 gpu=0'):
            with patch.dict(os.environ, GRAM_EPOCH=bad), self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')

    def test_ufs_poll_requires_gram_metal_profiling(self):
        stage = 'darwin_metal'
        with patch.dict(os.environ, GRAM_IO_CHECK='1'):
            with patch.dict(os.environ, GRAM_UFS_POLL_US='0'):
                self.assertNotIn('gram_ufs_poll_us', build.boot_line(self.board, stage))
            for value in ('2500', '3000'):
                with patch.dict(os.environ, GRAM_UFS_POLL_US=value):
                    self.assertIn('gram_ufs_poll_us=' + value, build.boot_line(self.board, stage).split())
                    with self.assertRaises(ValueError):
                        build.boot_line(self.board, 'darwin')
                    with patch.dict(os.environ, GRAM_IO_CHECK='0'), self.assertRaises(ValueError):
                        build.boot_line(self.board, stage)
            for value in ('3001', '2000', '-1', '3000 ufs_write=1'):
                with patch.dict(os.environ, GRAM_UFS_POLL_US=value), self.assertRaises(ValueError):
                    build.boot_line(self.board, stage)

    def test_manual_and_timed_loaders_require_their_own_return_mode(self):
        profile = dict(configure.select('darwin_metal'), system_partition='userdata')
        for seconds in (0, 360, 900):
            parser = self.out / str(seconds)
            with patch.dict(os.environ, GRAM_FIRST_BOOT=str(int(seconds == 900)), GRAM_MANUAL_BOOT=str(int(seconds == 0)),
                            GRAM_USTACKS='lsd,SpringBoard',
                            GRAM_IO_CHECK='1', GRAM_UFS_POLL_US='3000', GRAM_EPOCH='1800000000'):
                line = build.boot_line(self.board, 'darwin_metal')
                self.assertIn('epoch=1800000000', line.split())
                self.assertIn('membench=2', line.split())
                self.assertIn('cpuload=5000', line.split())
                self.assertIn('ufs_bench=2', line.split())
                self.assertIn('apfs_cheap=0', line.split())
                self.assertIn('apfs_bundles=1', line.split())
                self.assertIn('apfs_writers=1', line.split())
                self.assertIn('th_board=1', line.split())
                self.assertIn('th_period_ms=100', line.split())
                self.assertIn('-DRAM_STORAGE_CLOCKS=1', build.loader_flags(profile).split())
                self.assertIn(f'loader_return_after={seconds}', line.split())
                self.assertEqual('touch_exit=0' in line.split(), seconds == 0)
                count = {0: 0, 360: 10, 900: 14}[seconds]
                self.assertIn(f'ustacks_count={count}', line.split())
                flags = [v for v in build.loader_flags(profile).split()
                         if v.startswith(('-DRAM_STORAGE_FIRST_BOOT=', '-DRAM_STORAGE_MANUAL='))]
                self.assertEqual(flags, {0: ['-DRAM_STORAGE_MANUAL=1'], 360: [],
                                         900: ['-DRAM_STORAGE_FIRST_BOOT=1']}[seconds])
            subprocess.run(['cc', '-I', ROOT / 'arch/arm64/boot', *flags,
                            ROOT / 'workbench/loader_storage_metal_test.c', '-o', parser], check=True)
            for test in (0, 360, 899, 900, 901, 10000):
                trial = line.replace(f'loader_return_after={seconds}', f'loader_return_after={test}')
                self.assertEqual(subprocess.run([parser, 'cmdline', trial]).returncode == 0, test == seconds)
            self.assertNotEqual(subprocess.run([parser, 'cmdline', line + ' loader_return_after=900']).returncode, 0)
            self.assertNotEqual(subprocess.run([parser, 'cmdline', line + ' sm7125_radio=9']).returncode, 0)
            observer = line + ' hakios_watchdog_trace=1 hakios_watchdog_observe=1'
            self.assertEqual(subprocess.run([parser, 'cmdline', observer]).returncode == 0, seconds == 0)
            for bad in (observer + ' hakios_watchdog_observe=1', line + ' hakios_watchdog_observe=1',
                        observer.replace('hakios_watchdog=120', 'hakios_watchdog=0')):
                self.assertNotEqual(subprocess.run([parser, 'cmdline', bad]).returncode, 0)
            scoped = line.replace('systrace=0', 'systrace=1') + ' hakios_watchdog_trace=1 systrace_live=1'
            for name in ('SpringBoard', 'chronod', 'backboardd'):
                trial = scoped + ' systrace_name=' + name
                self.assertEqual(subprocess.run([parser, 'cmdline', trial]).returncode == 0, seconds == 0)
            for trial in (scoped, scoped + ' systrace_name=', scoped + ' systrace_name=all',
                          line + ' systrace_name=SpringBoard', trial + ' systrace_name=chronod',
                          trial.replace(' systrace_live=1', ''), trial + ' systrace_live=1',
                          trial.replace('systrace=1', 'systrace=2'), trial.replace(' hakios_watchdog_trace=1', '')):
                self.assertNotEqual(subprocess.run([parser, 'cmdline', trial]).returncode, 0)
            if not seconds:
                for arg in ('loader_return_after=0', 'th_board=1', 'hakios_watchdog=120', 'battery=2', 'thermal=1'):
                    self.assertNotEqual(subprocess.run([parser, 'cmdline', line.replace(arg, '')]).returncode, 0)
        for manual, first, stage in (('1', '1', 'darwin_metal'), ('1', '0', 'darwin'),
                                     ('1', '0', 'touch'), ('2', '0', 'darwin_metal')):
            with patch.dict(os.environ, GRAM_MANUAL_BOOT=manual, GRAM_FIRST_BOOT=first), self.assertRaises(ValueError):
                build.boot_line(self.board, stage)
        for key, target in (('1', 'darwin'), ('1', 'touch'), ('900', 'darwin_metal')):
            with patch.dict(os.environ, GRAM_FIRST_BOOT=key), self.assertRaises(ValueError):
                build.boot_line(self.board, target)

    def test_metal_hardware_check(self):
        with patch.dict(os.environ, GRAM_METAL_CHECK='1'):
            self.assertIn('a618_clock=1', build.boot_line(self.board, 'darwin_metal').split())
            self.assertNotIn('a618_clock=', build.boot_line(self.board, 'darwin'))
            self.assertIn('bl_trace=1', build.boot_line(self.board, 'darwin_metal').split())
            self.assertNotIn('bl_trace=1', build.boot_line(self.board, 'darwin').split())
            self.assertIn('metal_fps=draws,mainpass', build.boot_line(self.board, 'darwin_metal').split())
            self.assertNotIn('metal_fps=', build.boot_line(self.board, 'darwin'))
        self.assertNotIn('metal_fps=', build.boot_line(self.board, 'darwin_metal'))
        self.assertNotIn('a618_clock=', build.boot_line(self.board, 'darwin_metal'))
        with patch.dict(os.environ, GRAM_USTACKS='SpringBoard', GRAM_MANUAL_BOOT='1'):
            args = build.boot_line(self.board, 'darwin_metal').split()
            self.assertTrue({'ustacks_count=0', 'ustacks_at=40', 'ustacks_ms=5000'} <= set(args))
            with patch.dict(os.environ, GRAM_WATCHDOG_TRACE='1'):
                args = build.boot_line(self.board, 'darwin_metal').split()
                self.assertTrue({'ustacks_threads=1', 'ustacks_at=25', 'ustacks_ms=2000',
                                 'ustacks_count=0', 'hakios_watchdog=120'} <= set(args))
                self.assertNotIn('hakios_prof=SpringBoard', args)
                with patch.dict(os.environ, GRAM_UI_PROFILE='1'):
                    line = build.boot_line(self.board, 'darwin_metal')
                    self.assertTrue({'hakios_prof=SpringBoard', 'hakios_prof_main=1',
                                     'hakios_prof_secs=10'} <= set(line.split()))
                    self.assertLess(len(line), 1024)
            with patch.dict(os.environ, GRAM_UI_PROFILE='1'), self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')
        with patch.dict(os.environ, GRAM_USTACKS='backboardd'):
            self.assertIn('ustacks=backboardd', build.boot_line(self.board, 'darwin_metal').split())
            self.assertNotIn('ustacks=', build.boot_line(self.board, 'first'))
        with patch.dict(os.environ, GRAM_USTACKS='backboardd extra'):
            with self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')
        with patch.dict(os.environ, GRAM_USTACKS='lsd,backboardd,thermalmonitord'):
            args = build.boot_line(self.board, 'darwin_metal').split()
            self.assertIn('ustacks=lsd,backboardd,thermalmonitord', args)
            self.assertIn('ustacks_count=10', args)
        for invalid in ('lsd,lsd', 'lsd,', 'lsd,backboardd,thermalmonitord,SpringBoard', 'lsd,other'):
            with patch.dict(os.environ, GRAM_USTACKS=invalid), self.assertRaises(ValueError):
                build.boot_line(self.board, 'darwin_metal')
        client = struct.pack('<4I', 0xfeedfacf, 0x0100000c, 0x80000002, 2) + \
            b'_MTLCreateSystemDefaultDevice\0metal-hardware: '
        self.assertEqual(metal.hardware_check(client), hashlib.sha256(client).hexdigest())
        for extra in (b'FakeGpu', b'_arcturus_engine_open_fake', b'metal-model:'):
            with self.assertRaises(ValueError):
                metal.hardware_check(client + extra)

    def test_metal_requires_unmodified_extension_directory_and_air(self):
        ext = self.out / 'rootfs/System/Library/Extensions'
        ext.mkdir(parents=True)
        shader = ext.parent / 'Frameworks/QuartzCore.framework/default.metallib'
        shader.parent.mkdir(parents=True)
        data = bytearray(88)
        struct.pack_into('<4s12xQ', data, 0, b'MTLB', len(data))
        fat = struct.pack('>7I', 0xcafebabe, 1, 0x01000017, 0, 28, len(data), 0) + data
        for content in (data, fat):
            shader.write_bytes(content)
            self.assertEqual(metal.preflight(self.out), content)
        cover = ext / 'HakiosMetal.bundle'
        cover.symlink_to('absent')
        with self.assertRaisesRegex(ValueError, 'cover'):
            metal.preflight(self.out)
        cover.unlink()
        for bad in (b'', data[:-1], fat[:7], fat[:-1], fat[:8] + bytes(4) + fat[12:],
                    fat[:16] + bytes(4) + fat[20:], fat[:-88] + bytes(88)):
            shader.write_bytes(bad)
            with self.assertRaises(ValueError):
                metal.preflight(self.out)

    def test_metal_bundle_and_crcs(self):
        plist = ROOT / 'graphics/arcturus/runtime/ArcturusEngine.plist'
        # A structural fixture without executable code, never installed.
        markers = (b'Adreno 618\0_OBJC_CLASS_$_ArcturusDevice\0_IOServiceOpen\0_arcturus_engine_open\0'
                   b'_air_to_nir\0_ir3_compiler_create\0' + b'f' * 24 + b'-a618\0')
        binary = (struct.pack('<8I', 0xfeedfacf, 0x0100000c, 0x80000002, 8, 3, 56, 0, 0) +
                  struct.pack('<6I', 0x32, 24, 2, 0x100000, 0x100500, 0) +
                  struct.pack('<8I', 0x80000034, 16, 88, 8, 0x1d, 16, 96, 8) + bytes(16) + markers)
        xml = plist.read_bytes()
        metal.check_bundle(binary, xml)
        for bad in (binary[:32], binary[:-1], binary + b'FakeGpu', binary.replace(b'618', b'635')):
            with self.assertRaises(ValueError):
                metal.check_bundle(bad, xml)
        for at, value in ((8, 2), (12, 6), (16, 7), (36, 1), (40, 7), (56, 0), (72, 0x80000034), (80, 1)):
            bad = bytearray(binary)
            struct.pack_into('<I', bad, at, value)
            with self.assertRaises(ValueError):
                metal.check_bundle(bad, xml)
        with self.assertRaises(ValueError):
            metal.check_bundle(binary, xml.replace(b'ArcturusDevice', b'Unknown'))
        (self.out / 'ArcturusEngine').write_bytes(binary)
        (self.out / 'stock-files').write_bytes(bytes(56))
        (self.out / 'stock-apps').write_bytes(b'a.app\n')
        (self.out / 'var.skel').write_bytes(b'd\t755\t0\t0\t/private/var/db\n')
        firmware = {name: b'data' for name in build.GPU_FILES}
        report = metal.stage(self.out, firmware, plist, b'shaders')
        self.assertEqual(len(report['sha256']), 8)
        self.assertEqual(report['chip'], '0x06010800')
        records = (self.out / 'stock-files').read_bytes()
        self.assertEqual(records, bytes(56) + b''.join(struct.pack('<II', len(v), zlib.crc32(v))
                                                       for v in (binary, xml, b'shaders')))
        self.assertIn(b'd\t1777\t0\t0\t/private/var/db/arcturus-engine-cache\n', (self.out / 'var.skel').read_bytes())

    def test_profile_pairs_only_complete_unlinked_scalar_stages(self):
        first = 'ArcturusEngine[backboardd 4]: link 8 '
        second = first.replace('d 4', 'd 5')
        request = 'request target 80 samples 4 linked 0 bytes 12/24'
        vs = 'vs first_vert (alias) 2 0=a 10=ff'
        fs = 'fs first_frag (frag) 0'
        log = [first + request, second + request.replace('4 linked', '2 linked'), first + vs,
               second + fs, first + fs, second + 'vs other (b) 0']
        self.assertEqual(list(shader_seed.jobs(log)), [
            ('first_vert', '0=a,10=ff', 'first_frag', '-', '4'), ('other', '-', 'first_frag', '-', '2')])
        for bad in (vs.replace('10=', '0='), vs.replace(' 2 ', ' 1 '), vs + '+1=ff', vs.replace('10=', '65536='),
                    vs.replace('first_vert', '../a'), vs.replace('ff', 'f' * 17)):
            self.assertFalse(list(shader_seed.jobs([first + request, first + bad, first + fs])))
        for bad in (request.replace('linked 0', 'linked 1'), request.replace('4 linked', '8 linked'),
                    request.replace('/24', '/0')):
            self.assertFalse(list(shader_seed.jobs([first + bad, first + vs, first + fs])))

    def test_springboard_requires_complete_successful_specializations(self):
        for process in ('iconservicesagent', 'Setup'):
            prefix = f'ArcturusEngine[{process} 8]: link 1 '
            lines = [prefix + line for line in (
                'request target 115 samples 1 linked 0 bytes 128/256',
                'vs uber_vertex (uber_vertex) 0',
                'fs uber_fragment (alias) 1 0=0+1=22',
                'ok target 115 samples 1 linked 0 in 83.4 ms')]
            self.assertEqual(list(shader_seed.springboard_jobs(lines)),
                             [('renderbox_sha256', ('uber_vertex', '-', 'uber_fragment', '0=0:22', '1'))])
        first = 'ArcturusEngine[SpringBoard 4]: link 7 '
        second = first.replace('d 4', 'd 5')
        request = 'request target 115 samples 4 linked 0 bytes 24/50'
        vs = 'vs uber_vertex (uber_vertex) 0'
        fs = 'fs uber_fragment (alias) 1 0=0+1=abc'
        ok = 'ok target 115 samples 4 linked 0 in 93.1 ms'
        log = [first + request, second + request, first + vs, second + 'vs siriChipVert (a) 1 0=0',
               second + 'fs siriChipFrag (b) 0', first + fs, second + ok, first + ok]
        self.assertEqual(list(shader_seed.springboard_jobs(log)), [
            ('siri_sha256', ('siriChipVert', '0=0', 'siriChipFrag', '-', '4')),
            ('renderbox_sha256', ('uber_vertex', '-', 'uber_fragment', '0=0:abc', '4'))])
        setup = first.replace('SpringBoard', 'Setup')
        combined = [first + request, setup + request, first + vs, setup + vs, first + fs,
                    setup + fs.replace('abc', 'ff'), setup + ok, first + ok]
        self.assertEqual([v[3] for k, v in shader_seed.springboard_jobs(combined)], ['0=0:ff', '0=0:abc'])
        for changed in ([request, vs, fs], [request, vs, fs, ok.replace('ok', 'failed')],
                        [request, vs, fs, ok.replace('115', '80')], [request, vs, fs, ok.replace('4', '1')],
                        [request.replace('linked 0', 'linked 2'), vs, fs, ok], [request, vs, vs, fs, ok],
                        [request, vs, fs, fs, ok], [request, vs.replace(' 0', ' 1 0=1'), fs, ok]):
            self.assertFalse(list(shader_seed.springboard_jobs(first + line for line in changed)))
        for bad in (fs.replace('0=0', '1=0'), fs.replace(' 1 ', ' 2 '), fs + '+2=1', fs + '+1=a',
                    fs.replace('abc', 'f' * 17), fs.replace('uber_fragment', 'bad_fragment')):
            self.assertFalse(list(shader_seed.springboard_jobs([first + request, first + vs, first + bad, first + ok])))

    def test_metal_seed_is_private_and_build_specific(self):
        compiler = 'a' * 24 + '-a618'
        binary = compiler.encode() + b'\0'
        name = '00000001-' + 'b' * 32 + '.stage'
        data = b'HMCS' + bytes(64)
        (self.out / name).write_bytes(data)
        info = dict(compiler=compiler, generation='00000001', quartzcore_sha256='c' * 64,
                    files={name: hashlib.sha256(data).hexdigest()})
        manifest = self.out / 'seed.json'
        manifest.write_text(json.dumps(info))
        dest = self.out / 'staged'
        self.assertEqual(metal.stage_seed(self.out, dest, binary, 'c' * 64), info)
        self.assertEqual((dest / name).read_bytes(), data)
        setup = self.out / metal.SETUP_LIBRARY
        setup.parent.mkdir(parents=True)
        setup.write_bytes(struct.pack('<4s12xQ64x', b'MTLB', 88))
        extra = dict(info, setup_sha256=hashlib.sha256(setup.read_bytes()).hexdigest())
        manifest.write_text(json.dumps(extra))
        self.assertEqual(metal.stage_seed(self.out, self.out / 'both', binary, 'c' * 64, self.out), extra)
        with self.assertRaisesRegex(ValueError, 'SetupAssistant'):
            metal.stage_seed(self.out, self.out / 'unknown', binary, 'c' * 64)
        for key in ('renderbox_sha256', 'siri_sha256'):
            library = self.out / metal.OPTIONAL_LIBRARIES[key]
            library.parent.mkdir(parents=True)
            library.write_bytes(struct.pack('<4s12xQ64x', b'MTLB', 88))
            extra[key] = hashlib.sha256(library.read_bytes()).hexdigest()
            manifest.write_text(json.dumps(extra))
            self.assertEqual(metal.stage_seed(self.out, self.out / key, binary, 'c' * 64, self.out), extra)
            library.write_bytes(struct.pack('<4s12xQ65x', b'MTLB', 89))
            with self.assertRaisesRegex(ValueError, library.parent.stem):
                metal.stage_seed(self.out, self.out / ('bad-' + key), binary, 'c' * 64, self.out)
            library.write_bytes(struct.pack('<4s12xQ64x', b'MTLB', 88))
        setup.write_bytes(struct.pack('<4s12xQ65x', b'MTLB', 89))
        with self.assertRaisesRegex(ValueError, 'SetupAssistant'):
            metal.stage_seed(self.out, self.out / 'different', binary, 'c' * 64, self.out)
        for i, override in enumerate(({'files': {'../' + name: 'a'}}, {'compiler': 'b' * 24 + '-a618'},
                                      {'generation': '00000002'}, {'quartzcore_sha256': 'f' * 64},
                                      {'files': {name: 'e' * 64}}, {'files': {}})):
            manifest.write_text(json.dumps(dict(info, **override)))
            with self.assertRaises(ValueError):
                metal.stage_seed(self.out, self.out / str(i), binary, 'c' * 64)

    def test_firmware_size_and_complement(self):
        data = bytearray(400)
        struct.pack_into('>HH4xHH', data, 0x100, 160, 0xffff - 160, 40, 0xffff - 40)
        build.touch_firmware(data)
        self.board['touch_spi'] = {'firmware': 'ft8756.bin'}
        self.board['gpu_pas'] = {'memory_size': 8192}
        with patch.object(build, 'gpu_firmware', return_value={'a618_gmu.bin': b'gpu'}):
            (self.out / 'ft8756.bin').write_bytes(data)
            self.assertEqual(build.metal_firmware(self.out, self.board),
                             {'a618_gmu.bin': b'gpu', 'ft8756.bin': data})
            (self.out / 'ft8756.bin').write_bytes(data[:-1])
            with self.assertRaises(ValueError):
                build.metal_firmware(self.out, self.board)
            self.board['touch_spi']['firmware'] = '../ft8756.bin'
            with self.assertRaises(ValueError):
                build.metal_firmware(self.out, self.board)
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


class Catalog(unittest.TestCase):
    def test_framework_plugins(self):
        for directory, label in [('Frameworks', 'framework'), ('PrivateFrameworks', 'private framework')]:
            parent = '/System/Library/' + directory
            tree = {
                '': [(16, 'd', 'System')],
                '/System': [(17, 'd', 'Library')],
                '/System/Library': [(19, 'd', directory)],
                parent: [(20, 'd', 'Solo.appex'), (32, 'd', 'Service.framework')],
                parent + '/Service.framework': [(33, 'd', 'PlugIns')],
                parent + '/Service.framework/PlugIns': [(40, 'd', 'Plugin.appex')],
                parent + '/Service.framework/PlugIns/Plugin.appex': [(45, '-', 'Info.plist')],
            }
            self.assertEqual(catalog.describe(tree.__getitem__, 40), label + ' 1/1, plug-in 1/1')

    def test_staged_alias_order_and_duplicates(self):
        tree = {
            '': [(16, 'd', 'Applications'), (55, 'd', 'private')],
            '/Applications': [(20, 'd', 'BuiltIn.app')],
            '/private': [(56, 'd', 'var')],
            '/private/var': [(60, 'd', 'staged_system_apps')],
            catalog.STAGED: [(95, 'd', 'Zoo.app'), (70, 'd', 'BuiltIn.app'), (61, 'd', 'A.app')],
            catalog.STAGED + '/Zoo.app': [(96, '-', 'Info.plist')],
        }
        self.assertEqual(catalog.describe(tree.__getitem__, 95), 'staged app 2/2')

    def test_directory_order_and_private_names(self):
        tree = {
            '': [(16, 'd', 'Applications')],
            '/Applications': [(51, 'd', 'Other.app'), (17, 'd', 'Private Name.app')],
            '/Applications/Private Name.app': [(18, '-', 'Info.plist'), (19, 'd', 'PlugIns')],
            '/Applications/Private Name.app/PlugIns': [(20, 'd', 'Service.appex')],
            '/Applications/Private Name.app/PlugIns/Service.appex': [(21, '-', 'Info.plist')],
            '/Applications/Other.app': [],
        }
        opens = 'apfs: lsd device 0 opens 256 distinct_min 64 parent 20'
        rows = list(catalog.samples(['other', opens, '[ 12.34]: ' + opens,
                                     opens.replace('device 0', 'device 1')], tree.__getitem__))
        self.assertEqual(rows, ['256 opens, at least 64 distinct files, system app 2/2, plug-in 1/1',
                                '256 opens, at least 64 distinct files, other volume'])
        for oid in (1, 18, 51, 500):
            self.assertEqual(catalog.describe(tree.__getitem__, oid), 'unmapped')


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

    def test_restore_system_links_in_memory(self):
        path = self.out / 'rootfs'
        alias = self.out / 'restore'
        alias.symlink_to(self.out)
        share = path / 'usr/share'
        (share / 'zoneinfo.default').mkdir(parents=True)
        (share / 'zoneinfo').symlink_to('var/db/timezone/zoneinfo')
        links = path / 'System/Library/LocationBundles'
        links.mkdir(parents=True)
        targets = {'unpacked': (str(path) + '/System/Cryptexes/App/Example', b'/System/Cryptexes/App/Example'),
                   'alias': (str(alias / 'rootfs/System/Example'), b'/System/Example'),
                   'root': (str(path), b'/'),
                   'absolute': ('/System/Example', b'/System/Example'),
                   'relative': ('../../Example', b'../../Example'),
                   'similar': (str(path) + '-old/Example', os.fsencode(str(path) + '-old/Example'))}
        for name, (target, _) in targets.items():
            (links / name).symlink_to(target)
        root = mkapfs.read_tree(str(path))
        for _ in range(2):
            volumes.restore_system_links(alias, root)
            bundle = root.children['System'].children['Library'].children['LocationBundles']
            for name, (original, device) in targets.items():
                self.assertEqual(bundle.children[name].target, device)
                self.assertEqual(os.readlink(links / name), original)
            zone = root.children['usr'].children['share'].children['zoneinfo']
            self.assertEqual(zone.target, b'/var/db/timezone/zoneinfo')
            self.assertEqual(os.readlink(share / 'zoneinfo'), 'var/db/timezone/zoneinfo')

    def test_refuse_ambiguous_system_links(self):
        path = self.out / 'rootfs'
        share = path / 'usr/share'
        (share / 'zoneinfo.default').mkdir(parents=True)
        zone = share / 'zoneinfo'
        zone.symlink_to('/var/db/timezone/zoneinfo')
        bad = path / 'link'
        for target in (path / '../outside', '/previous/rootfs/System/Example'):
            bad.symlink_to(target)
            with self.assertRaisesRegex(ValueError, 'restore root'):
                volumes.restore_system_links(self.out, mkapfs.read_tree(str(path)))
            bad.unlink()
        zone.unlink()
        zone.symlink_to('/unrelated')
        with self.assertRaisesRegex(ValueError, 'zoneinfo'):
            volumes.restore_system_links(self.out, mkapfs.read_tree(str(path)))
        self.assertEqual(os.readlink(zone), '/unrelated')

    def test_system_libraries_are_staged_without_modifying_restore(self):
        lib = self.out / 'cryptex/os/usr/lib'
        dest = self.out / 'rootfs/usr/lib'
        system = self.out / 'rootfs/System'
        for d in (dest, lib, system / 'Cryptexes'):
            d.mkdir(parents=True)
        for name, target in volumes.CRYPTEX_LINKS.items():
            (system / 'Cryptexes' / name).symlink_to(target.decode())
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
        for name in entries:
            self.assertEqual(entries[name].target, ('/System/Cryptexes/OS/usr/lib/' + name).encode())
        self.assertFalse((system / 'Volumes').exists())
        links = root.children['System'].children['Volumes'].children
        self.assertEqual({k: v.target for k, v in links.items()}, volumes.VOLUME_LINKS)
        for role in (-1, 65536):
            with self.assertRaisesRegex(ValueError, 'volume role'):
                mkapfs.Volume(0, 'System', root, False, 0, role=role)
        volume = mkapfs.Volume(0, 'System', root, False, 0, role=volumes.SYSTEM_ROLE)
        container = mkapfs.Container([volume], 512, 'test gram')
        container.layout()
        packed = self.out / 'System.apfs'
        container.write(str(packed))
        self.assertEqual(struct.unpack_from('<H', packed.read_bytes(), volume.sb_bno * 4096 + 0x3c4), (1,))
        existing = dest / storage.TRAMPOLINES[0]
        existing.write_bytes(b'conflict')
        root = mkapfs.read_tree(str(self.out / 'rootfs'))
        with self.assertRaisesRegex(ValueError, 'conflicting System link'):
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
        template = b'd\t755\t0\t0\t/private/var/mobile\nd\t711\t501\t501\t/private/var/mobile/Library\n'
        (self.out / 'var.skel').write_bytes(template)
        for rel in storage.STOCK_FILES:
            f = self.out / rel
            f.parent.mkdir(exist_ok=True, parents=True)
            f.write_bytes(version if rel.endswith('.plist') else rel.encode())
        result = storage.darwin_inputs(self.out)
        checks = result['stock-files']
        skel = self.out / 'var.skel'
        self.assertEqual(skel.read_bytes(), template)
        self.assertEqual(result['var.skel'], template +
                         b'd\t755\t501\t501\t/private/var/mobile/Library/CoreDuet\n'
                         b'd\t755\t501\t501\t/private/var/mobile/Library/CoreDuet/Knowledge\n')
        skel.write_bytes(result['var.skel'])
        self.assertEqual(storage.darwin_inputs(self.out)['var.skel'], result['var.skel'])
        skel.write_bytes(template + b'l\t/tmp\t/private/var/mobile/Library/CoreDuet\n')
        with self.assertRaisesRegex(ValueError, 'CoreDuet'):
            storage.darwin_inputs(self.out)
        skel.write_bytes(template)
        self.assertEqual(len(checks), 7 * 8)
        for i, name in enumerate(('libobjc-trampolines.dylib', 'libffi-trampolines.dylib'), 4):
            data = ('cryptex/os/usr/lib/' + name).encode()
            self.assertEqual(struct.unpack_from('<II', checks, i * 8), (len(data), zlib.crc32(data)))
        (self.out / storage.STOCK_FILES[4]).unlink()
        with self.assertRaisesRegex(ValueError, 'libobjc-trampolines'):
            storage.darwin_inputs(self.out)

    def test_qemu_requires_a_matching_private_product(self):
        profile = configure.select('darwin')
        digest = {}
        for name in ('console.apfs', 'kernel'):
            (self.out / name).write_bytes(name.encode())
            digest[name] = hashlib.sha256(name.encode()).hexdigest()
        meta = dict(profile=profile, selection=build.selection(profile), identity='local', sha256=digest)
        (self.out / 'manifest.json').write_text(json.dumps(meta))
        self.assertEqual(qemu_gram.product(self.out, False), profile)
        with self.assertRaisesRegex(ValueError, 'require darwin_metal'):
            qemu_gram.product(self.out, True)
        (self.out / 'kernel').write_bytes(b'wrong')
        with self.assertRaisesRegex(ValueError, 'kernel changed'):
            qemu_gram.product(self.out, False)

    def test_qemu_disk_has_only_the_verified_containers(self):
        paths = [self.out / (name + '.apfs') for name in qemu_gram.CONTAINERS]
        target = self.out / 'drive.img'
        for i, path in enumerate(paths):
            path.write_bytes(self.container(i + 1))
        with patch.object(volumes, 'verify_files', side_effect=ValueError('wrong role')):
            with self.assertRaisesRegex(ValueError, 'wrong role'):
                qemu_gram.disk(target, self.out, self.out, 'reader')
        self.assertFalse(target.exists())
        with patch.object(volumes, 'verify_files') as verify, patch.object(
                subprocess, 'check_output', side_effect=[b'[0] OS  role 0', b'[0] App  role 0']):
            qemu_gram.disk(target, self.out, self.out, 'reader')
            verify.assert_called_once_with(self.out, self.out, 'reader')
        self.assertEqual(target.read_bytes(), b''.join(p.read_bytes() for p in paths))
        paths[-1].write_bytes(paths[0].read_bytes())
        with self.assertRaisesRegex(ValueError, 'duplicate'):
            qemu_gram.disk(target, self.out, self.out, 'reader')

    def test_qemu_marker_alone_never_passes(self):
        text = ('storage: QEMU, read-only virtio disk and volatile Data\n'
                'storage: A618 unavailable, leaving Metal discovery off\n'
                'metal-check: PASS\nfork: child 2 ran it and exited with 0\n'
                'metal-model: PASS\nfork: child 3 ran it and exited with 0\n' + qemu_gram.FINISHED)
        qemu_gram.check_log(text, True, True)
        for bad in (text + '\npanic(cpu 0)', text.replace('with 0', 'with 1'),
                    text.replace('metal-model: PASS', 'failed'), text.replace('child 3', 'child 2'),
                    text + 'Metal discovery enabled', qemu_gram.FINISHED):
            with self.assertRaises(ValueError):
                qemu_gram.check_log(bad, True, True)
        with self.assertRaises(ValueError):
            qemu_gram.check_log(text, False, True)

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
