# POCO M2 Pro (gram)

This package describes Xiaomi M2003J6CI, revision 1, with the Huaxing FT8756
display. The observed product was `gram`, the SoC ID was `<443 0>` and the
board ID was `<0x60022 1>`. Confirm the active panel is
`dsi_ft8756_huaxing_vid_display` on the phone before booting.

## Sources

* The stock live tree supplied the Atoll interrupt controller, PPI 19,
  PSCI topology, TSENS, SPMI, display blocks and OSM domains. The first OSM
  range controls L3. The following ranges serve the six small and two big cores.
* The [Qualcomm clock drivers](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/tree/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/clk/qcom)
  supplied the GCC and DISPCC offsets. The
  [Atoll OSM driver](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/gram-q-oss/drivers/clk/qcom/clk-cpu-osm.c)
  describes the CPU clock registers. Both the device's original Android
  policy and its hardware frequency tables report 300–1804.8 MHz on the
  six small cores and 652.8–2323.2 MHz on the two large cores. The board
  feature is named `cpufreq-epss` for both layouts. The SoC file selects
  OSM and the default diagnostic leaves the firmware requests alone.
* [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium/blob/36a4624648fcd13aff7ef1d50af835c12c75303a/Platforms/Xiaomi/miatollPkg/miatoll.dsc)
  assigns model 5 to this SKU. The port uses a 2 MiB descriptor at
  `0x9fd00000` and a 1080 × 2400 framebuffer at `0x9c000000` with a
  4320-byte stride. The physical phone confirmed that geometry.

## Validation on 2026-12-19

This initial data-only revision passes the schema in `common` at `af2c2899`.
Comparing the Huaxing panel against the live tree found 19 matching values,
zero differences and 21 values the comparison could not check. Booting
requires the timer and loader changes in
`gram-ios27` and a matching local UEFI build. Schema validation alone does
not establish that a kernel can run on this phone.

## PMIC and RAM diagnostic support

This revision pairs with the [gram-ios27 kernel and product](https://github.com/advnpzn/hakios-xnu-kernel/tree/gram-ios27/device/xiaomi/gram).
It requires the WLED5 and Gen2 reset keys from that branch. The package
describes the wired devices. The product selects which drivers run.

The PM6150 PON at peripheral 0x008 and the PM6150L GPIO2 were checked
against the live tree and read back on channels 154 and 192. The
[WLED driver](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/blob/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/video/backlight/qcom-spmi-wled.c)
describes the register layout. On this panel the sink channel is 213
and the string mask is 0x70. An earlier RAM test on the same hardware
read levels 1702 → 1504 → 1702 during a temporary brightness change.
The comparison now agrees on 31 values with no conflicts and 19 values
outside the comparison. Reset routing was verified separately against
the primary PON and IMEM and by returning to OEM fastboot.

## Fuel gauge and battery temperature

The PM6150 QG, charger, USB and ADC peripheral IDs and thermistor input
come from the stock tree. Its ADC5 user channel was measured at 168,
owned by system 0. The phone starts with the battery ID channel selected.
The `battery-pm6150` driver in `gram-ios27` reads the gauge with `battery=1`
and can temporarily select the 100 kΩ thermistor with `battery=2`.

The cooling profile uses the ATOLL-AB Gram overlay (SoC 0x1bb, board
0x60022 revision 1) and the normal profile in the Gram India MIUI
V14.0.5.0.SJPINXM vendor image. The CPU and GPU TSENS trips request
passive cooling. They do not specify the chip's maximum junction
temperature. The NVM and quiet thermistors measure board temperatures.
The battery has a separate ADC input and charge profile. Temperatures in
`thermal` are in tenths of a degree Celsius, with CPU groups in Silver,
Gold order. Use the matching kernel branch for the optional ADC fields.
No part of this package changes charger settings. This adds five matching
values in the live tree comparison. The channel is verified separately.

## Touch wiring

The [Atoll pin controller](https://github.com/LineageOS/android_kernel_xiaomi_sm6250/blob/803b55865869df8558ef07f51bfb8182d95d08ed/drivers/pinctrl/qcom/pinctrl-atoll.c)
maps GPIOs 0–118 across west, north and south. The live SPI mux group
lists 53–56. The FT8756 client uses MISO, MOSI, clock and chip select in
that order. The interrupt is GPIO 9. GPIO 8 is shared with display reset
and must stay untouched. The wiring, sensor size and SPI limit bring the
live tree comparison to 41 matches, zero conflicts and 23 values outside
the comparison. Confirm the active panel even when these values agree.

Use the `touch-ft8756` driver in the matching `gram-ios27` branch. The
controller needs the matching local `ft8756.bin` in the RAM disk. No
firmware is part of this package.

On 2026-12-19 the FT8756 acknowledged the firmware and the kernel logged
26 contact starts, 347 moves and 26 releases. The console received events.
Later Metal runs still saw malformed reports and unexpected simultaneous
contacts. A five-finger exit was recorded with nine contacts at peak.
The supervised manual build keeps touch input and disables this exit
shortcut. Input accuracy in SpringBoard remains unverified.

## Storage

`boot.system-partition` names the existing UFS partition on the development
handset. Standard Gram builds offer this one partition read-only through
UEFI Block I/O. The label alone never grants write access. The public
package contains no handset-specific GPT identifier or writable bounds.
For a writable Data volume, generate a separate local package using both
GPT copies from the intended handset. Follow the
[Gram storage guide](https://github.com/advnpzn/hakios-xnu-kernel/blob/gram-ios27/device/xiaomi/gram/storage.md)
and keep that package outside this branch.

On the tested 6 GiB / 64 GB phone the standalone Gram build loaded from
the boot partition, switched the root to UFS and preserved a 64 KiB file
on APFS Data across reboots and an update. A temporary 27.2 boot started
Apple's launchd from UFS. Subsequent Metal boots reached the boot logo
and the SpringBoard process waited on LaunchServices. The kernel
branch records the full result and the memory window exposed to XNU.

## SM7125 GPU, Wi-Fi and GNSS

Use this revision with the matching `gram-ios27` product. The SoC file
records the Atoll RPMh command database and RSC, GFX and application
SMMUs, Adreno registers, APCS, AOP and SMEM. The stock tree supplied
the carveouts, ICNSS power sequence and WCN3990 stream pair. The kernel
checks the command database against the firmware pointer at startup.

The board reserves 8 KiB for signed ZAP at `0x93b15000`, 132 MiB for
the modem at `0x86000000` and 2 MiB for the WLAN MSA at `0x93900000`.
The modem image used on the reference handset had 29 loadable segments.
Its A618 reported speed bin 159. A different bin, memory layout, board
revision or rail map needs independent verification. These values apply
only to the documented Gram variant.

The product keeps all four features off on a normal diagnostic boot.
The separate `darwin_metal` build passed shared-buffer import, blit and
512-pixel readback on the phone. The window server used the Adreno 618
for the boot logo. The highest sampled GPU clock was 750 MHz. This
does not establish interactive UI performance.
Earlier experiments on this phone confirmed offscreen A618 draws, a
WPA2 connection through XNU and QMI LOC reception. There was no confirmed
satellite fix. See the [product notes](https://github.com/advnpzn/hakios-xnu-kernel/tree/gram-ios27/device/xiaomi/gram)
for the scope of those observations. No firmware or calibration images
belong in this package.

### Sensor transport preparation

The captured Gram and MIUI V14 trees put the sensor domain on the ADSP.
Its 40 MiB PAS reservation ends at the first byte of the WLAN MSA.
The AP sends GLINK and SMP2P notifications through APCS bits 8 and 10.
The FastRPC sensor context uses APPS SMMU stream 0x1003 with a zero mask.
The board records those routes while leaving the `adsp` feature off.
No sensor streams or calibration have been verified on hardware.
