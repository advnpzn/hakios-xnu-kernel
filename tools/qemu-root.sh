#!/bin/bash
# A root for the kernel in QEMU, made of nothing of Apple's: an APFS image (tools/apfs/mkapfs.py)
# with /dev, where the kernel mounts devfs, /etc/motd, and /sbin/launchd, tools/qemu-init/ built as a static arm64
# program with clang and ld64.lld (kernel/host/llvm/place-kernel.py --program makes it one a kernel runs
# without dyld).
#
#   tools/qemu-root.sh OUT.img [--bench] [--input] [--local-fw DIR]
#   --storage LABEL: mount the selected UEFI partition read only and report system files.
#   --disk-boot: build a small root that switches to a read-only UFS system.
#   --disk-system: build the separate on-disk root with the APFS data test.
#   --disk-darwin DIR: bootstrap the three local, read-only firmware containers on UFS.
#   --disk-metal DIR: the same, plus a private A618 firmware set and native Arcturus bundle.
#   --disk-metal-probe DIR: a separate QEMU-only root with two isolated Darwin tests.
#   --a618: print fixed offscreen draw results from the GPU driver.
#   --radio N: report the selected radio stage (1..9). Stages 8 and 9 also check en0.
#   --program-only: emit the static PID 1 executable for a separately assembled RAM root.
#   --local-fw: include a prepared local firmware directory in /fw. Keep this image private.
#   --bench: run the built-in CPU and kernel benchmarks once at startup.
#   Used on a phone when the serial console is output only. No emulator needed.
#   tools/qemu-kernel.sh --ramdisk OUT.img --boot-args rd=md0 KERNEL
#
# XNU_CLANG_DIR: the directory of clang and ld64.lld (default: where clang is found).
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out=$(cd "$(dirname "${1:?usage: tools/qemu-root.sh OUT.img}")" && pwd -P)/$(basename "$1")   # (no GNU realpath on macOS)
L=${XNU_CLANG_DIR:-$(dirname "$(command -v clang)")}
flags=(-fno-stack-protector -Wall -Wextra)
shift
local_fw=
program_only=0
metal_probe=0
disk=
option_count=$#
while [ "$#" -gt 0 ]; do
	case "$1" in
	--bench) flags+=(-DCONSOLE_START_BENCH) ;;
	--disk-darwin|--disk-metal|--disk-metal-probe)
		[ "$option_count" = 2 ] || { echo "disk mode takes a single local directory" >&2; exit 2; }
		disk=$1
		shift
		metadata=$1
		flags+=(-DCONSOLE_DISK_DARWIN)
		if [ -d "$metadata/xpc" ]; then flags+=(-DCONSOLE_DISK_XPC); fi
		if [ "$disk" = --disk-metal-probe ]; then
			flags+=(-DCONSOLE_METAL_PROBE)
			metal_probe=1
			disk=--disk-metal
		fi
		if [ "$disk" = --disk-metal ]; then flags+=(-DCONSOLE_DISK_METAL); fi
		if [ "$disk" = --disk-metal ] && [ "$metal_probe" = 0 ] && [ -f "$metadata/fw/ft8756.bin" ]; then
			flags+=(-DCONSOLE_GRAM_DISPLAY)
			if [ -f "$metadata/libhakios-thermal.dylib" ]; then
				flags+=(-DCONSOLE_GRAM_THERMAL)
			fi
		fi
		if [ "$disk" = --disk-metal ] && [ "$metal_probe" = 0 ] && [ -f "$metadata/metal_hardware" ]; then
			flags+=(-DCONSOLE_METAL_HARDWARE)
		fi
		;;
	--disk-boot|--disk-system)
		[ "$option_count" = 1 ] || { echo "disk mode must be used alone" >&2; exit 2; }
		disk=$1
		if [ "$disk" = --disk-boot ]; then
			flags+=(-DCONSOLE_DISK_BOOT)
		else
			flags+=(-DCONSOLE_DISK_SYSTEM)
		fi
		;;
	--storage)
		shift
		[[ "$1" =~ ^[a-z][a-z0-9_]{0,30}$ ]] || { echo "invalid system label" >&2; exit 2; }
		flags+=("-DCONSOLE_STORAGE=$1")
		disk=--storage
		;;
	--a618) flags+=(-DCONSOLE_A618) ;;
	--radio)
		shift
		[[ "$1" =~ ^[1-9]$ ]] || { echo "invalid radio stage" >&2; exit 2; }
		flags+=("-DCONSOLE_RADIO_STAGE=$1")
		;;
	--program-only) program_only=1 ;;
	--input) flags+=(-DCONSOLE_START_INPUT) ;;
	--local-fw)
		shift
		local_fw=${1:?--local-fw needs a prepared directory}
		[ -d "$local_fw" ] && [ -z "$(find "$local_fw" ! -type f ! -type d -print -quit)" ] ||
			{ echo "qemu-root: local firmware must be regular files" >&2; exit 2; }
		;;
	*) echo "usage: tools/qemu-root.sh OUT.img [--bench] [--input] [--local-fw DIR] [--program-only] [--a618 | --radio N | --storage LABEL | --disk-boot | --disk-system | --disk-darwin DIR | --disk-metal DIR | --disk-metal-probe DIR]" >&2; exit 2 ;;
	esac
	shift
done
[ -x "$L/ld64.lld" ] || { echo "qemu-root: no ld64.lld beside clang in $L (XNU_CLANG_DIR=DIR)" >&2; exit 1; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
# (the platform as the kernel's link gives it: 2, the phones')
objects=()
for c in "$HERE"/tools/qemu-init/*.c; do
	IPHONEOS_DEPLOYMENT_TARGET=16.5 "$L/clang" -target arm64-apple-darwin -O2 -ffreestanding -fno-builtin \
		"${flags[@]}" -c "$c" -o "$W/$(basename "$c" .c).o"
	objects+=("$W/$(basename "$c" .c).o")
done
"$L/ld64.lld" -arch arm64 -platform_version 2 16.5 16.5 -e _start -no_adhoc_codesign -no_fixup_chains \
	-o "$W/init.lld" "${objects[@]}"
mkdir -p "$W/root/sbin" "$W/root/dev" "$W/root/etc" "$W/root/mnt" "$W/root/tmp"
printf '%s\n' "This root was made by tools/qemu-root.sh: an APFS image of nothing of Apple's, with" \
	"/sbin/launchd, which is tools/qemu-init/, and /dev, where the kernel mounts devfs." > "$W/root/etc/motd"
python3 "$HERE/kernel/host/llvm/place-kernel.py" --program "$W/init.lld" "$W/root/sbin/launchd" > /dev/null
chmod 755 "$W/root/sbin/launchd"
if [ "$disk" = --disk-darwin ] || [ "$disk" = --disk-metal ]; then
	mkdir -p "$W/root/flash" "$W/root/Cryptexes"/{App,OS,Supplemental}
	# The old root becomes /private/preboot. Mobile clients need search
	# permission to follow System's cryptex links through its directories.
	chmod 755 "$W/root" "$W/root/flash" "$W/root/Cryptexes" "$W/root/Cryptexes"/{App,OS,Supplemental}
	cp "$metadata"/{var.skel,stock-files,stock-apps} "$W/root/etc/"
	if [ -d "$metadata/xpc" ]; then
		install -d -m 755 "$W/root/xpc"
		install -m 644 "$metadata"/xpc/{launchd.plist,extensions.plist}{,.sig} \
			"$metadata/xpc/foreground_user_endpoints.plist" "$W/root/xpc/"
	fi
	if [ "$disk" = --disk-metal ]; then
		bundle="$W/root/lib/ArcturusEngine.bundle"
		mkdir -p "$W/root/fw" "$bundle"
		for f in a618_gmu.bin a630_sqe.fw a615_zap.{mdt,b00,b01,b02}; do
			test -f "$metadata/fw/$f" && test ! -L "$metadata/fw/$f" || exit 2
			install -m 644 "$metadata/fw/$f" "$W/root/fw/$f"
		done
		if [ "$metal_probe" = 0 ] && [ -f "$metadata/fw/ft8756.bin" ]; then
			test ! -L "$metadata/fw/ft8756.bin" || exit 2
			install -m 644 "$metadata/fw/ft8756.bin" "$W/root/fw/"
			if [ -f "$metadata/libhakios-thermal.dylib" ]; then
				for f in libhakios-thermal.dylib N104AP-Info.plist; do
					test -s "$metadata/$f" && test ! -L "$metadata/$f" || exit 2
				done
				install -m 755 "$metadata/libhakios-thermal.dylib" "$W/root/lib/"
				install -d -m 755 "$W/root/ThermalMonitor"
				install -m 644 "$metadata/N104AP-Info.plist" "$W/root/ThermalMonitor/"
			fi
			for f in libhakios-backlight.dylib libhakios-brightness.dylib libhakios-input.dylib; do
				test -s "$metadata/$f" && test ! -L "$metadata/$f" || exit 2
				install -m 755 "$metadata/$f" "$W/root/lib/"
			done
		fi
		install -m 755 "$metadata/ArcturusEngine" "$bundle/ArcturusEngine"
		install -m 644 "$metadata/Info.plist" "$bundle/Info.plist"
		chmod 755 "$W/root/lib" "$bundle"
		if [ "$metal_probe" = 0 ] && [ -d "$metadata/shader-seed" ]; then
			seed="$W/root/share/arcturus-engine-cache"
			install -d -m 755 "$W/root/share" "$seed"
			for stage in "$metadata"/shader-seed/*.stage; do
				test -f "$stage" && test ! -L "$stage" || exit 2
				install -m 444 "$stage" "$seed/"
			done
		fi
		if [ "$metal_probe" = 1 ]; then
			install -m 755 "$metadata"/{metal_probe,metal_model} "$W/root/sbin/"
		elif [ -f "$metadata/metal_hardware" ]; then
			install -m 755 "$metadata/metal_hardware" "$W/root/sbin/"
		fi
	fi
	printf 'Private restore metadata for a storage boot, with the open bootstrap on md0.\n' > "$W/root/etc/motd"
elif [ "$disk" = --disk-boot ] || [ "$disk" = --storage ]; then
	mkdir -p "$W/root/flash"
elif [ "$disk" = --disk-system ]; then
	mkdir -p "$W/root/private/preboot" "$W/root/private/var"
	mv "$W/root/sbin/launchd" "$W/root/sbin/gram-init"
	printf 'HakiOS storage v1\n' > "$W/root/etc/hakios-storage"
	printf 'Open XNU UFS system. /sbin/gram-init runs the APFS persistence check.\n' > "$W/root/etc/motd"
fi
if [ "$program_only" = 1 ]; then
	[ -z "$local_fw" ] || { echo "qemu-root: --program-only excludes --local-fw" >&2; exit 2; }
	cp "$W/root/sbin/launchd" "$out"
	exit 0
fi
if [ -n "$local_fw" ]; then
	cp -R "$local_fw" "$W/root/fw"
fi
python3 "$HERE/tools/apfs/mkapfs.py" -o "$out" Root="$W/root" | tail -1
