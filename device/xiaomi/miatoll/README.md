# Xiaomi Miatoll on SM7125

This branch targets the Darwin 27.2 work in HakiOS. The current product boots
an open XNU diagnostic and a freestanding shell. It uses a placeholder identity
and a RAM root. A shell does not establish that iOS, SpringBoard or any app
works. The upstream home-screen results in the top-level README concern other
devices.

On 2026-12-19 a POCO M2 Pro with a Huaxing panel booted this product
over USB. The loader, APFS RAM root, console, framebuffer, temperature
monitoring, PMIC reads, backlight change and return to fastboot were
tested. [Hardware evidence](#evidence-and-limits) describes the limits.

## Choose one phone and its active panel

| Mu model | Fastboot product | Retail SKU | Model | Overlay ID |
| --- | --- | --- | --- | --- |
| 0 | curtana | M2003J6A1G | Redmi Note 9S | 0x20022 |
| 1 | curtana | M2003J6A1I | Redmi Note 9 Pro India | 0x20022 |
| 2 | curtana | M2002F4LG | Redmi Note 10 Lite | 0x20022 |
| 3 | joyeuse | M2003J6B2G | Redmi Note 9 Pro Global | 0x50022 |
| 4 | excalibur | M2003J6B1I | Redmi Note 9 Pro Max | 0x40022 |
| 5 | gram | M2003J6CI | POCO M2 Pro | 0x60022 |

| PANEL | Active DSI0 name |
| --- | --- |
| huaxing | `dsi_ft8756_huaxing_vid_display` |
| tianma | `dsi_nt36675_tianma_vid_display` |
| nt36672c | `dsi_nt36672c_video_display` |

Use the model number, full SKU or an unambiguous product. The three curtana
models require a number or SKU. Identify the active display from the original
`msm_drm.dsi_display0=` boot argument. The mere presence of a panel node in a
device tree cannot identify the installed panel. Neither can the common
framebuffer at `0x9c000000`. The 18 build combinations cover configuration
choices. We do not know which combinations shipped.

## Build from the fork

Follow [Building on Linux](../../../Documentation/building.md#linux) for
Python 3.12+, LLVM, the SDK and XNU dependencies. Use a checkout with history
for the translation tests. From the repository root run the following.

```sh
git clone -b miatoll-ios27 https://github.com/advnpzn/hakios-xnu-kernel.git
cd hakios-xnu-kernel
device/xiaomi/miatoll/configure.py --list
make miatoll-check
make miatoll MODEL=M2003J6CI PANEL=huaxing
```

The last command builds the loader, runs `make kernel-check` with the selected
board, builds the console with `tools/qemu-root.sh` and packs two XNUP files.
The product defaults to `../xnu-miatoll` and its own matching dependency tree.
Override `XNU_SRC` and `XNUDEPS` together to reuse a clean diagnostic build.
The bring-up fragment disables unrelated hardware. [diagnostic.config](diagnostic.config)
keeps QEMU virtio devices available for testing the very same kernel.
The ordinary loader and the phone loader have different payload reservations.

For an archive of local diagnostic artifacts use the normal product commands.

```sh
source ./envsetup.sh
lunch hakios_miatoll-userdebug
mka package MODEL=5 PANEL=huaxing MODE=open
```

Products go under `out/target/product/miatoll/5-huaxing/first/` for this example.
The `ram/` directory contains `kernel`, `loader.efi`, `console.apfs`, `usb.bin`,
`run.bin`, a manifest and checksums. `mka package` also creates a local ZIP.
The archive excludes UEFI and vendor files. Build artifacts stay out of Git.
Use `sha256sum -c SHA256SUMS` inside the relevant output directory after a
successful build. Each build writes its kernel and loader logs beside the artifacts.

## Reproduce the porting checks

Follow the [porting guide](../../../Documentation/porting.md) and its
[checklist](../../../Documentation/porting-checklist.md). The product keeps
the family template and its data together here. It renders one external
package with the usual `board.dts`, `soc.dtsi` and README. Each selection
has its own directory. Generated tables and raw device trees stay untracked.

```sh
P="$PWD/out/target/product/miatoll/5-huaxing/first"
(
  export HAKIOS_DEVICES="$P/packages"
  tools/boards.py check
  tools/boards.py doctor miatoll
  tools/boards.py status miatoll
  # With the live Android device tree from this phone, kept outside Git
  tools/boards.py compare miatoll --dts "$LIVE_DTS" --panel qcom,mdss_dsi_ft8756_huaxing_video
)
arch/arm64/boot/build.sh
make qemu KERNEL="$P/ram/kernel"
make check
kernel/verify.sh
kernel/syntax-check.sh
```

The UEFI part of `doctor` remains pending until the three local firmware
files are present. For a different phone, start with its live tree and active
panel as in step 1. Check the clock offsets against its SoC driver sources.
`configure.py --mu-dsc FILE` can cross-check the model table during selection.
`device/xiaomi/miatoll/build.py --matrix` builds every kernel and loader pair
sequentially. `--matrix --loader-only` works without an XNU toolchain.
`--matrix --headers-only` needs only the repository and Python.

## Local UEFI and hardware

A matching Mu-Silicium build is required. The port must reserve 64 MiB at
`0xb0000000`, move the XNUP payload there in BootShim and start its first
`loader.efi` entry from the boot manager. The firmware descriptor starts at
`0x9fd00000` and spans 2 MiB. Keep `BootShim.bin`, `SILICIUM_UEFI.fd` and
`device-tree.dtb` in the ignored `firmware/miatoll/uefi/` directory or set
`UEFI` to their directory. Install `dtc` for the overlay check.

```sh
make bootimage DEVICE=miatoll MODEL=5 PANEL=huaxing
cd out/target/product/miatoll/5-huaxing/first/boot
sha256sum -c SHA256SUMS
```

This checks the firmware DTB's SoC and revision 1 overlay, BootShim address
and FD size. Check the Mu build's selected retail model, active display and
payload reservation independently. Use only a verified unlocked test device.
The build commands perform no USB operations. Keep a way back to the OEM
bootloader available. Only after verifying the serial, product and panel
for the intended phone, the RAM sequence for the example is as follows.

```sh
fastboot -s "$SERIAL" getvar product           # expect gram
fastboot -s "$SERIAL" boot boot.img
fastboot -s xnuloader getvar board            # miatoll
fastboot -s xnuloader getvar selection        # m5_huaxing_first
fastboot -s xnuloader getvar screen           # 1080 2400 4320
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged loader.log
# Check the platform and display in the loader log before continuing.
fastboot -s xnuloader stage run.bin
fastboot -s xnuloader oem run
fastboot -s xnuloader getvar result           # poll until returned
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged run.log
# After "returned", save the logs before requesting an OEM reboot.
fastboot -s xnuloader reboot bootloader
fastboot -s "$SERIAL" getvar product
# From the repository root, run tools/logcheck.py /path/to/run.log
```

Use one loader at a time. Its selection string reports what was built.
The first stage uses `phone_first`, a single core, a bounded 14-second run
and read-only TSENS monitoring. Clock votes and storage remain off. There
is no `storage` node. The optional `MIATOLL_STAGE=probe` build checks the PMIC
keys and, only with a measured route, reads the WLED state. Its output is
under `probe/`. A new panel must have its own routing evidence before it can
acquire that feature. The [backlight driver](../../../Documentation/backlight.md)
also checks the feature, peripheral identities, modulator, mask and ownership.

Only after a successful probe on a matching device, the optional
`MIATOLL_STAGE=light` build requests level 600 for the timed run. Read
the `wled:` lines in the full log for both the change and restoration.
This stage rejects a matrix build and any selection without a measured
route. It leaves the key driver off. Build and use the files from the
same stage together.

```sh
make bootimage DEVICE=miatoll MODEL=5 PANEL=huaxing MIATOLL_STAGE=probe
# Check the probe first. Only the verified combination supports this stage.
make bootimage DEVICE=miatoll MODEL=5 PANEL=huaxing MIATOLL_STAGE=light
```

The 14-second timeout returns to the USB loader. A separate
`reboot bootloader` requests Xiaomi fastboot. Mu's PSCI reset implementation
does not forward Qualcomm's reset parameter. On the tested board the
IMEM word alone led to a normal restart. The original device tree also
selects a non-legacy Gen2 PON for storing the hard reset reason.
The loader checks the configured channel and owner and changes only
the boot reason bits on this explicit command. Verify the
[reset code](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/blob/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/power/reset/msm-poweroff.c)
and [PON layout](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/blob/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/input/misc/qpnp-power-on.c)
before describing another board. The other products use firmware reset.
A normal reboot starts whatever is already installed on the device.

## Evidence and limits

* The model and SKU table follows [Mu-Silicium at 36a46246](https://github.com/Project-Silicium/Mu-Silicium/blob/36a4624648fcd13aff7ef1d50af835c12c75303a/Platforms/Xiaomi/miatollPkg/miatoll.dsc).
  Model numbers select the UEFI build. The board IDs, revision and panel
  names come from the four Atoll overlays on the development phone.
* SoC topology, PMIC keys, controller addresses and PPI 19 come from the live
  tree and hardware tests. The first OSM range controls L3. The following
  two ranges are for the six small and two large cores. Atoll uses tiled GPIO.
* The [SM6250 Linux source](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/tree/803b55865869df8558ef07f51bfb8182d95d08ed)
  supplies the GCC and DISPCC branch offsets. The [WLED driver](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/blob/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/video/backlight/qcom-spmi-wled.c)
  describes the PM6150L registers. Only model 5 with Huaxing has a measured
  sink channel. The comparison against that live tree agrees on 31 values,
  with 19 outside the comparison and no conflicts for the light stage.
  The restart word and system reset settings were checked separately.
* On 2026-12-19 all 18 first-stage choices linked as ARM64 XNU kernels and
  ARM64 EFI applications. Each used one selected external board. The
  physical test device is a POCO M2 Pro with the Huaxing panel.
* The first run mounted `md0` and ran the repository's console as PID 1.
  The boot CPU reported `ID_AA64ISAR1_EL1=0x100001` and
  `ID_AA64ISAR2_EL1=0`, with no address authentication feature.
  The loader selected 4,064 MiB of contiguous RAM and reported a 63 MiB
  single USB payload limit. It accepts neither storage commands nor the
  normal loader's resident system image commands. The 4 MiB APFS root
  contains the open console. The Darwin system boot in step 7 of the
  porting checklist remains unverified.
* The framebuffer was 1080 × 2400 with a 4320-byte stride. The probe
  read the primary PON on channel 154, the volume GPIO on channel 192
  and the WLED5 sink on channel 213. The light run lasted 14.31 seconds
  with 13 temperature readings between 39.5 and 39.9 °C. The driver
  verified raw brightness 1702 → 1504 → 1702 by register readback.
  Optical output was not measured. Both a loader-only test and timed
  kernel runs returned directly to OEM fastboot on request.
* Touch, hardware-accelerated system graphics, Wi-Fi, LTE and a GPS position
  are unverified on this branch. Leave the unrelated Snapdragon drivers off.
