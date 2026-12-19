#!/bin/bash
# Arcturus Engine (arcturus-engine) for iOS 26/27, arm64e, into $OBJ (darwin/userland/env.sh): $OBJ/ArcturusEngine,
# the executable of ArcturusEngine.bundle, which root26-darwin.sh puts into /hakios/lib/ArcturusEngine.bundle
# (and symlinks HakiosMetal.bundle -> ArcturusEngine.bundle for flashed system volume compatibility).
#
# Built from graphics/arcturus/runtime/ArcturusEngineCA.m + runtime/ca_paths.c over out/ios/libarcturus-engine.a
# (make ios MESA=1) and Mesa's compiler archives (graphics/arcturus/tools/mk-mesa.sh).
set -e
RN=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
native=0
probes=0
case "$#" in
0)
	# shellcheck source=env.sh
	source "$RN/userland/env.sh"
	;;
1)
	case "$1" in
	--native-arm64e) ;;
	--qemu-a618-probes) probes=1; CHIP=618 ;;
	*) echo "usage: $0 [--native-arm64e | --qemu-a618-probes]" >&2; exit 2 ;;
	esac
	# A self-contained build for a private RAM root. Use the native ABI from
	# compilation through signing, including ld64's chained fixups.
	native=1
	IOS_REPO=$(dirname "$RN")
	: "${OBJ:?set OBJ}" "${XNUDEPS:?set XNUDEPS}" "${THEOS:?set THEOS}"
	export PATH="$XNUDEPS/host/bin:$PATH"
	SDK=${DARWIN_SDK:-$THEOS/sdks/iPhoneOS16.5.sdk}
	DARWIN_LD=${DARWIN_LD:-$THEOS/toolchain/linux/iphone/bin/ld}
	LDID=${LDID:-$(command -v ldid || echo "$THEOS/toolchain/linux/iphone/bin/ldid")}
	[ -x "$DARWIN_LD" ] && [ -x "$LDID" ] || { echo "native arm64e needs ld64 and ldid" >&2; exit 1; }
	link=("$XNUDEPS/host/bin/xnu-clang" -arch arm64e -isysroot "$SDK" -O1 -mios-version-min=16.0 --ld-path="$DARWIN_LD")
	link+=('-DHM_IMAGE_ROOT="/private/preboot"' -DHM_STOCK_QUARTZCORE=1 -fblocks)
	;;
*) echo "usage: $0 [--native-arm64e | --qemu-a618-probes]" >&2; exit 2 ;;
esac
M=$IOS_REPO/graphics/arcturus
export IOS_ARCH=arm64e
CHIP=${CHIP:-635}
ENGINE_OUT="$M/out/ios"
if [ "$CHIP" = 618 ]; then ENGINE_OUT="$ENGINE_OUT-a618"; fi
mkdir -p "$OBJ"
"$M/tools/mk-mesa.sh" > "$OBJ/mk-mesa.log" 2>&1 || { tail -20 "$OBJ/mk-mesa.log" >&2; exit 1; }
if [ "$native" = 1 ]; then
	# Neither the normal archive nor a probe built without Mesa is a valid
	# input. Recompile against the exact compiler archives built above.
	if [ "$probes" = 1 ]; then
		ENGINE_OUT="$ENGINE_OUT-qemu"
		hardware=0
	else
		ENGINE_OUT="$ENGINE_OUT-native"
		hardware=1
		link+=(-DARCTURUS_ENGINE_IOKIT_ONLY=1)
		if [ "$CHIP" = 618 ] && [ "${GRAM_METAL_CHECK:-0}" = 1 ]; then link+=(-DHM_A618_PROFILE=1); fi
	fi
	make -s -C "$M" -B MESA=1 IOKIT_ONLY=$hardware CHIP="$CHIP" IOS_ARCH=$IOS_ARCH XNUDEPS="$XNUDEPS" \
		IOSOUT="${ENGINE_OUT#"$M"/}" "${ENGINE_OUT#"$M"/}/libarcturus-engine.a"
else
	make -s -C "$M" ios MESA=1 CHIP="$CHIP" IOS_ARCH=$IOS_ARCH XNUDEPS="$XNUDEPS" -j"$(nproc)"
	# shellcheck disable=SC2206  # DYN is a compiler command with arguments
	link=($DYN)
fi
if [ "$CHIP" = 618 ]; then link+=(-DARCTURUS_ENGINE_A618=1); fi
TMPMK=$(mktemp /tmp/arcturus-mesa-libs.XXXXXX.mk)
trap 'rm -f "$TMPMK"' EXIT
printf 'include tools/compiler.mk\nprint:\n\t@echo $(ARCTURUS_ENGINE_IOS_MESA_LIBS)\n' > "$TMPMK"
MESA_LIBS=$(make -s -C "$M" -f "$TMPMK" IOS_ARCH=$IOS_ARCH XNUDEPS="$XNUDEPS" print)
if [ "$probes" = 1 ]; then
	# Two executables for the QEMU test root only. The first loads the product with dyld.
	# Only the second links a packet interpreter. It never enters the plug-in directory.
	src="$M/runtime/validation"
	"${link[@]}" -I"$M/include" -DARCTURUS_ENGINE_IOKIT_ONLY=1 -lobjc "$src/metal_probe.c" -o "$OBJ/metal_probe"
	# shellcheck disable=SC2086  # MESA_LIBS is a list of words
	"${link[@]}" -framework Foundation -framework IOKit -framework IOSurface -framework Metal -lobjc \
		-I"$M/include" -I"$M/runtime" "$src/metal_model.m" "$M/runtime/ca_paths.c" \
		"$ENGINE_OUT/libarcturus-engine.a" $MESA_LIBS -lc++ -o "$OBJ/metal_model"
	"$LDID" -S "$OBJ/metal_probe"
	"$LDID" -S "$OBJ/metal_model"
	exit 0
fi
# shellcheck disable=SC2086  # MESA_LIBS is a list of words
"${link[@]}" -bundle -framework Foundation -framework IOKit -framework IOSurface -framework Metal -lobjc \
	-I"$M/include" -I"$M/runtime" -o "$OBJ/ArcturusEngine" "$M/runtime/ArcturusEngineCA.m" "$M/runtime/ca_paths.c" "$ENGINE_OUT/libarcturus-engine.a" $MESA_LIBS -lc++
if [ "$native" = 0 ]; then pac_strip "$OBJ/ArcturusEngine"; fi
"$LDID" -S "$OBJ/ArcturusEngine"
if [ "$native" = 1 ] && [ "$CHIP" = 618 ] && [ "${GRAM_METAL_CHECK:-0}" = 1 ]; then
	# Objective-C++ for the engine's own AIR fixtures. Only the plug-in links a driver.
	"${LLVM_AS:-llvm-as}" "$M/tools/kernels/imageblock_fill.ll" -o "$OBJ/imageblock_fill.bc"
	python3 -I "$M/tools/bc-header.py" "$OBJ/imageblock_fill.bc" imageblock_fill > "$OBJ/imageblock_fill_bc.hpp"
	"${link[@]}" -I"$OBJ" -x objective-c++ -std=c++17 -Wall -Werror -framework Foundation -framework Metal -lobjc -lc++ \
		"$M/runtime/validation/metal_hardware.m" -o "$OBJ/metal_hardware"
	"$LDID" -S "$OBJ/metal_hardware"
fi
if [ "$(uname -s)" = Darwin ]; then SIZE=$(stat -f %z "$OBJ/ArcturusEngine"); else SIZE=$(stat -c %s "$OBJ/ArcturusEngine"); fi
echo "  ArcturusEngine: $(file -b "$OBJ/ArcturusEngine" | cut -c1-60), $SIZE bytes"
