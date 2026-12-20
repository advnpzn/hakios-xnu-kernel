"""Build-time checks for Gram's private A618 payload. Never edit the restore tree."""
import hashlib
import json
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import zlib

from configure import require

SETUP_LIBRARY = 'rootfs/System/Library/PrivateFrameworks/SetupAssistantSupportUI.framework/default.metallib'
OPTIONAL_LIBRARIES = {
    'setup_sha256': SETUP_LIBRARY,
    'renderbox_sha256': 'rootfs/System/Library/PrivateFrameworks/RenderBox.framework/default.metallib',
    'siri_sha256': 'rootfs/System/Library/PrivateFrameworks/SiriUICore.framework/default.metallib',
}


def preflight(source):
    extensions = source / 'rootfs/System/Library/Extensions'
    require(extensions.is_dir() and not extensions.is_symlink(), 'missing Extensions directory')
    for name in ('HakiosMetal.bundle', 'ArcturusEngine.bundle'):
        path = extensions / name
        require(not path.exists() and not path.is_symlink(), f'refusing to cover an existing {name}')
    return shader_library(source / 'rootfs/System/Library/Frameworks/QuartzCore.framework/default.metallib')


def shader_library(shaders):
    require(shaders.is_file() and not shaders.is_symlink() and shaders.stat().st_size <= 32 << 20,
            f'missing or oversized shader library {shaders.parent.name}')
    data = shaders.read_bytes()
    # Match graphics/arcturus/src/metallib.cpp. The 27.2 restore ships a
    # universal library containing both AIR64 and a vendor-specific slice.
    offset, size = 0, len(data)
    if data.startswith(b'\xca\xfe\xba\xbe'):
        require(size >= 8, 'short universal shader library')
        count, = struct.unpack_from('>I', data, 4)
        require(0 < count <= 64 and 8 + count * 20 <= size, 'invalid shader slice table')
        entries = struct.iter_unpack('>5I', data[8:8 + count * 20])
        air = [(off, n) for cpu, _, off, n, _ in entries if cpu == 0x01000017]
        require(len(air) == 1 and air[0][0] >= 8 + count * 20, 'expected one AIR64 slice')
        offset, size = air[0]
    require(size >= 88 and offset + size <= len(data) and data[offset:offset + 4] == b'MTLB' and
            struct.unpack_from('<Q', data, offset + 16) == (size,), 'invalid shader library')
    return data


def check_native(binary, expected_kind):
    """Check the native arm64e ABI and iOS linker output.

    A code signature load command is a packaging check only. Trust is decided by the OS.
    """
    require(32 <= len(binary) <= 24 << 20, 'invalid Mach-O binary size')
    magic, cpu, subtype, kind, count, size = struct.unpack_from('<6I', binary)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x0100000c, 0x80000002, expected_kind),
            'unexpected Mach-O type or arm64e architecture')
    pos, end = 32, 32 + size
    require(end <= len(binary) and 3 <= count <= size // 8, 'invalid Mach-O command table')
    seen = set()
    for _ in range(count):
        require(pos + 8 <= end, 'truncated load command')
        cmd, length = struct.unpack_from('<II', binary, pos)
        require(8 <= length <= end - pos and length % 8 == 0, 'invalid load command size')
        if cmd in (0x32, 0x1d, 0x80000034):  # LC_BUILD_VERSION, CODE_SIGNATURE, DYLD_CHAINED_FIXUPS
            require(cmd not in seen and length >= 16, 'duplicate or incomplete load command')
            seen.add(cmd)
            offset, length_data = struct.unpack_from('<II', binary, pos + 8)
            if cmd == 0x32:
                require(length >= 24 and offset == 2, 'expected the iOS platform')
            else:
                require(offset >= end and 0 < length_data <= len(binary) - offset, 'invalid link-edit range')
        pos += length
    require(pos == end and len(seen) == 3, 'missing iOS build version, signature or chained fixups')


def build_display(directory, env):
    """Build the input and display libraries with Arcturus's native arm64e toolchain."""
    root = Path(__file__).resolve().parents[3]
    source = root / 'components/brightness'
    theos = Path(env['THEOS'])
    tools = theos / 'toolchain/linux/iphone/bin'
    sdk = env.get('DARWIN_SDK') or theos / 'sdks/iPhoneOS16.5.sdk'
    linker = env.get('DARWIN_LD') or tools / 'ld'
    ldid = env.get('LDID') or shutil.which('ldid', path=env.get('PATH')) or tools / 'ldid'
    compiler = Path(env['XNUDEPS']) / 'host/bin/xnu-clang'
    flags = [compiler, '-arch', 'arm64e', '-isysroot', sdk, '-O1', '-mios-version-min=16.0',
             f'--ld-path={linker}', '-fblocks', '-dynamiclib', '-framework', 'CoreFoundation', '-lobjc']
    hashes = {}
    modules = ['backlight', 'brightness', 'input']
    if env.get('GRAM_THERMAL_BRIDGE') == '1':
        modules.append('thermal')
    for module in modules:
        name = f'libhakios-{module}.dylib'
        output = directory / name
        install = '/private/preboot/lib/' + name
        options = ['-DHAKIOS_NATIVE_IDLE=1'] if module == 'backlight' else []
        if module == 'brightness':
            options = ['-DHAKIOS_BRIGHTNESS_EDR=1', '-I', root / 'userland/userland/src']
        client = Path(__file__).with_name('thermal_client.c') if module == 'thermal' else source / f'inject_{module}.c'
        if module == 'input':
            client = root / 'userland/userland/src/inject_input.c'
            options = ['-framework', 'IOKit']
        subprocess.run([*flags, *options, '-install_name', install, client,
                        '-o', output], env=env, check=True)
        subprocess.run([ldid, '-S', output], env=env, check=True)
        binary = output.read_bytes()
        check_native(binary, 6)  # MH_DYLIB
        if module == 'brightness':
            require(all(marker in binary for marker in (b'EDRServerStartService\0',
                    b'EDRServerAddMainDisplay\0', b'backboardd\0')), 'missing main display EDR service')
        if module == 'input':
            require(all(marker in binary for marker in (b'/dev/hakios-touch\0',
                    b'_IOHIDVirtualServiceClientDispatchEvent\0', b'_IOHIDEventCreateDigitizerFingerEvent\0',
                    b'_IOHIDEventCreateKeyboardEvent\0')), 'missing hardware input bridge')
        require(install.encode() + b'\0' in binary, 'wrong install name for ' + name)
        hashes['lib/' + name] = hashlib.sha256(binary).hexdigest()
    return hashes


def check_bundle(binary, plist):
    """Check the Arcturus bundle metadata and plug-in entry points."""
    info = plistlib.loads(plist)
    require(isinstance(info, dict) and all(info.get(k) == v for k, v in (
        ('CFBundleExecutable', 'ArcturusEngine'), ('CFBundleIdentifier', 'org.arcturus.engine'),
        ('CFBundlePackageType', 'BNDL'), ('NSPrincipalClass', 'ArcturusDevice'),
        ('CFBundleSupportedPlatforms', ['iPhoneOS']))), 'unexpected Arcturus plug-in metadata')
    check_native(binary, 8)  # MH_BUNDLE
    for marker in (b'Adreno 618', b'_OBJC_CLASS_$_ArcturusDevice', b'_IOServiceOpen',
                   b'_arcturus_engine_open', b'_air_to_nir', b'_ir3_compiler_create'):
        require(marker + b'\0' in binary, f'missing A618 component {marker.decode()}')
    require(re.search(rb'[0-9a-f]{24}-a618\x00', binary), 'missing A618 compiler cache identity')
    require(b'_arcturus_engine_open_fake\0' not in binary and b'_arcturus_engine_fake_' not in binary and b'FakeGpu' not in binary,
            'test GPU linked into the hardware plug-in')


def hardware_check(binary):
    """A normal arm64e Metal client. Keep the engine itself in the production bundle."""
    require(32 < len(binary) < 256 << 10 and struct.unpack_from('<4I', binary) ==
            (0xfeedfacf, 0x0100000c, 0x80000002, 2) and
            b'_MTLCreateSystemDefaultDevice\0' in binary and b'metal-hardware: ' in binary and
            all(s not in binary for s in (b'_arcturus_engine_', b'FakeGpu', b'metal-model:', b'qemu-virt')),
            'unexpected Metal hardware check executable')
    return hashlib.sha256(binary).hexdigest()


def stage_seed(seed, destination, binary, library_hash, source=None):
    """Copy only stages generated locally for this plug-in and this restore."""
    seed = Path(seed)
    path = seed / 'seed.json'
    require(not seed.is_symlink() and not path.is_symlink() and path.is_file() and path.stat().st_size < 65536,
            'missing or oversized Metal seed manifest')
    info = json.loads(path.read_bytes())
    required = {'compiler', 'generation', 'quartzcore_sha256', 'files'}
    require(isinstance(info, dict) and required <= set(info) <= required | OPTIONAL_LIBRARIES.keys(),
            'unexpected Metal seed manifest')
    for key, library in OPTIONAL_LIBRARIES.items():
        if key in info:
            require(source is not None and
                    info[key] == hashlib.sha256(shader_library(source / library)).hexdigest(),
                    f'different {Path(library).parent.stem} shader library')
    compiler, generation, files = info['compiler'], info['generation'], info['files']
    require(isinstance(compiler, str) and re.fullmatch('[0-9a-f]{24}-a618', compiler) and
            compiler.encode() + b'\0' in binary and info['quartzcore_sha256'] == library_hash,
            'different Metal seed compiler or shader library')
    require(isinstance(generation, str) and re.fullmatch('[0-9a-f]{8}', generation) and
            isinstance(files, dict) and 0 < len(files) <= 512, 'unexpected Metal seed generation or size')
    destination.mkdir()
    total = 0
    for name, digest in files.items():
        require(re.fullmatch(generation + r'-[0-9a-f]{32}\.stage', name), 'unexpected stage name')
        src = seed / name
        require(not src.is_symlink() and src.is_file() and 0 < src.stat().st_size <= 2 << 20, 'bad stage file')
        data = src.read_bytes()
        total += len(data)
        require(total <= 24 << 20 and data.startswith(b'HMCS') and hashlib.sha256(data).hexdigest() == digest,
                'invalid, oversized or changed shader stage')
        (destination / name).write_bytes(data)
    return info


def stage(directory, firmware, plist_path, shaders, seed=None, source=None):
    binary, plist = (directory / 'ArcturusEngine').read_bytes(), plist_path.read_bytes()
    check_bundle(binary, plist)
    (directory / 'Info.plist').write_bytes(plist)
    # Appended in the exact order checked at the bind mount by storage_darwin.c.
    with (directory / 'stock-files').open('ab') as checks:
        for data in (binary, plist, shaders):
            checks.write(struct.pack('<II', len(data), zlib.crc32(data)))
    require((directory / 'stock-apps').read_bytes().count(b'\n') < 64, 'no APFS synthetic slot for Metal')
    skel = directory / 'var.skel'
    template = skel.read_bytes()
    cache = b'/private/var/db/arcturus-engine-cache'
    require(cache not in template and b'\t/private/var/db\n' in template, 'unexpected shader cache layout')
    template += b'd\t1777\t0\t0\t' + cache + b'\n'
    require(len(template) < 16384, 'oversized Data template')
    skel.write_bytes(template)
    fw = directory / 'fw'
    fw.mkdir()
    for name, data in firmware.items():
        (fw / name).write_bytes(data)
    files = {'fw/' + name: data for name, data in firmware.items()}
    files['lib/ArcturusEngine.bundle/ArcturusEngine'] = binary
    files['lib/ArcturusEngine.bundle/Info.plist'] = plist
    report = dict(chip='0x06010800', arch='arm64e', plugin='HakiosMetal', principal='ArcturusDevice',
                  quartzcore_sha256=hashlib.sha256(shaders).hexdigest(),
                  sha256={name: hashlib.sha256(data).hexdigest() for name, data in files.items()})
    if seed:
        report['seed'] = stage_seed(seed, directory / 'shader-seed', binary, report['quartzcore_sha256'], source)
    return report
