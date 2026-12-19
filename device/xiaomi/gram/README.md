# POCO M2 Pro (gram)

This product builds a RAM diagnostic for the Huaxing FT8756 variant of
Xiaomi M2003J6CI. It runs HakiOS XNU and an open console from a small
APFS root, using a placeholder identity. It does not include an iOS system,
Apple userland, a firmware dump or a usable phone identity.

## Install the board description

Use the [Linux build prerequisites](../../../Documentation/building.md#linux)
and a full checkout. Install the [gram package](https://github.com/advnpzn/hakios-xnu-kernel/tree/devices/gram)
from the same fork. It holds the SM7125 hardware description in `soc.dtsi`
and the phone wiring in `board.dts`.

```sh
git clone -b gram-ios27 https://github.com/advnpzn/hakios-xnu-kernel.git
cd hakios-xnu-kernel
make device DEVICE=gram
tools/boards.py doctor gram
make gram-check
source envsetup.sh
lunch hakios_gram-userdebug
mka package
```

When developing both branches, use `git worktree add ../hakios-devices devices`
and `export HAKIOS_DEVICES="$PWD/../hakios-devices"` in place of `make device`.
Use one copy at a time. A duplicate would hide edits in one of the packages.
`tools/device.py export gram DIR` copies a locally installed package back to
the devices checkout.

The build uses `phone_first`, the shared `bringup` Kconfig fragment and
`diagnostic.config`. Its default source and dependency directories are
`../xnu-gram` and `../xnu-gram-deps`. Override them with `XNU_SRC` and
`XNUDEPS`. The USB payload is built under `out/target/product/gram/first/ram/`.
The kernel, generated headers, EFI loader and console are checked together.
The manifest records the stage and the digests of both device source files.

## Verify the hardware

Before a boot, check the original active panel argument
`msm_drm.dsi_display0=dsi_ft8756_huaxing_vid_display:`, retail SKU and
fastboot product. The overlay has `qcom,msm-id = <443 0>` and
`qcom,board-id = <0x60022 1>`. A panel node can exist even when the installed
display is different. Compare the decompiled live tree kept on your machine.

```sh
tools/boards.py compare gram --dts "$LIVE_DTS" --panel qcom,mdss_dsi_ft8756_huaxing_video
python3 device/xiaomi/gram/build.py --headers-only --mu-dsc "$MU_DSC"
```

Select model 5 in the [Mu-Silicium source](https://github.com/Project-Silicium/Mu-Silicium/blob/36a4624648fcd13aff7ef1d50af835c12c75303a/Platforms/Xiaomi/miatollPkg/miatoll.dsc).
The local port must reserve 64 MiB at `0xb0000000`, move the XNUP payload
there in BootShim and run the first `loader.efi` entry. The descriptor
occupies 2 MiB at `0x9fd00000`. Put `BootShim.bin`, `SILICIUM_UEFI.fd` and
`device-tree.dtb` in the ignored `firmware/gram/uefi/` directory or set
`UEFI` to their directory. Install `dtc` for the overlay check. Keep the
local UEFI, device tree and phone logs private.

## Run a bounded USB diagnostic

Use only the verified unlocked development phone. Keep a path back to
OEM fastboot. The build commands have no USB side effects. With the
intended serial in `SERIAL` and a single USB loader attached, run the
following from the checkout.

```sh
make bootimage DEVICE=gram
cd out/target/product/gram/first/boot
sha256sum -c SHA256SUMS
fastboot -s "$SERIAL" getvar product          # gram
fastboot -s "$SERIAL" boot boot.img
fastboot -s xnuloader getvar board           # gram
fastboot -s xnuloader getvar selection       # gram_huaxing_first
fastboot -s xnuloader getvar screen          # 1080 2400 4320
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged loader.log
# Verify the platform, display and RAM-only mode before staging the kernel.
fastboot -s xnuloader stage run.bin
fastboot -s xnuloader oem run
fastboot -s xnuloader getvar result          # repeat until returned
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged run.log
fastboot -s xnuloader reboot bootloader
fastboot -s "$SERIAL" getvar product
```

Use `tools/logcheck.py /path/to/run.log` from the repository root.
The first run uses the software framebuffer, monitors TSENS and returns
to the loader after 14 seconds. No storage partition is configured.
The loader accepts no storage commands. The explicit return to the
bootloader uses the verified Gen2 PON and reset scratch word.

## Stages

Select a stage with `make bootimage DEVICE=gram GRAM_STAGE=probe`.
Keep `boot.img` and `run.bin` from the same `<stage>/boot/` directory.

| Stage | Extra work |
| --- | --- |
| `first` | One core, console and temperature monitoring |
| `probe` | Read the PMIC keys and WLED5 route without changing brightness |
| `touch` | Start the FT8756, sample the thermistor and show the first input records |
| `touch_live` | The same touch test with a 50-second window for manual contact tests |
| `gauge` | Read voltage, current, USB presence and charger status without writing to the PMIC |
| `therm` | Also measure the battery thermistor through the idle ADC5 user peripheral and restore its controls |
| `light` | Request level 600 and restore the original value on return |
| `bench1`, `bench2`, `bench7` | Run the console benchmark on one, two or seven cores with device probes off |

Run `probe` before `light` and confirm the sink, ownership, string mask
and initial level. The [backlight driver](../../../Documentation/backlight.md)
checks the PMIC configuration before changing the register.

For the touch stages, place the exact Huaxing firmware from the handset
in `firmware/gram/ft8756.bin` or set `GRAM_FIRMWARE` to a directory containing
that file. The driver checks the controller and confirms each transfer.
It leaves the panel reset alone. Use `make bootimage` for these local stages.
The console root and `run.bin` contain firmware and must stay private.
No local firmware enters an open product archive.

For `therm`, run `gauge` first and verify the ADC route and owner. A positive
current indicates discharge. `-2730` means the thermistor is unavailable.
The driver reads the battery without setting charging parameters. It has
no calibrated percentage estimate for this cell.

## Evidence and limits

On 2026-12-19 the gram product at `be23a4e4` booted from USB, mounted
`md0` and started the repository's PID 1. The 1080 × 2400 framebuffer
used 4320 bytes per row. PMIC probes read the power key on channel 154,
volume GPIO on 192 and WLED5 sink on 213. Register readback confirmed
1702 → 1504 → 1702. Optical brightness was not measured.

The one, two and seven-core trials reported the requested online CPU
counts. The same short parallel workload took 801, 400 and 119 ms,
respectively. The hottest TSENS reading in these trials was 40.9 °C.
Each timed run returned to OEM fastboot on request.

The `7fe627d4` gauge and thermistor trials read 4326–4342 mV and
20–76 mA with USB present. Each of the three ADC5 samples read 33.8 °C.
The gauge-only run reported the temperature as unavailable. These are
short measurements with the phone plugged in.

With the matching local firmware, the FT8756 run at `d92411da` registered
26 presses, 347 moves and 26 releases. The operator confirmed the gestures
and the console received input. One malformed report at startup failed
the zero-error check. The subsequent change delays the first read and
records peak contacts. It has not been retested on the phone.

The CPU reported no address authentication feature. A successful console
run establishes neither compatibility with the iOS 27.2 userland nor
a working lock screen. Accelerated system graphics, Wi-Fi, LTE and a
satellite position still need separate validation on this branch.
