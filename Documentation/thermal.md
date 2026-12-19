# Thermal limiter

The phone heats up: before graphics were removed, a GPU sensor read 69.1 °C (`darwin26-boot.md`, item 14), and
`cpufreq=1` requests the fastest rows before the load governor starts. The kernel side is
`drivers/board/thermal.c` (the arithmetic is in
`board/thermal_core.h`). It is device-independent: the sensor and frequency controller addresses come
from the board's files.

## Adaptive OSM control on Gram

The `darwin_metal` target uses `cpufreq=2 thermal=1 battery=2`. The governor
chooses rows from each cluster's own hardware frequency table. It follows the
busiest XNU core in the cluster and applies thermal limits even during UI boosts.
One small core stays in the loader to service storage, USB and timed return.
Its load is invisible to XNU, so this cluster normally keeps its boot row as
a minimum. A lower cooling cap takes priority.
The loader gets the original requests back at shutdown.

`th_board=1` uses the temperatures in the Gram package. The sources are the
ATOLL-AB Gram DT overlay and the normal thermal profile from the India
V14.0.5.0.SJPINXM vendor image. The package pairs each value with its sensor.

| Input | Action | Release |
| --- | --- | --- |
| PM6150 NVM at 50 °C | Gold capped at 1555.2 MHz | 48 °C |
| PM6150 NVM at 53 °C | Silver capped at 1324.8 MHz | 51 °C |
| PM6150L quiet at 60 °C | Drop both clock ceilings to the minimum | 57 °C |
| TSENS CPU cores at 110 °C | Request CPU cooling | 100 °C |
| TSENS GPU at 95 °C | Request GPU cooling | Below 95 °C |

The die values are passive cooling trips in the
[Gram thermal tree](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/gram-q-oss/arch/arm64/boot/dts/qcom/atoll-thermal.dtsi).
No maximum junction rating is inferred. This is a port of the sensor
assignments and clock limits. It does not implement MIUI's charger
current control or core hotplug. The supervised test returns to the
loader at a die trip or a board hotplug request (61 °C on quiet).
The battery must remain in the full-current JEITA band common to
the Gram battery profiles, 15.1 to 45 °C, with USB present.

Sample the thermistors every five seconds. GPIO1 must be high impedance
during the NVM conversion. The driver verifies and restores its original
state and each ADC's controls. Sample TSENS every 100 ms and log normal
readings at 2 Hz. A missing gauge, loss of a reporting sensor or a stale
sweep takes the governor to its floor. Only the load governor writes OSM.

Use `cpufreq_table=1` to log the frequency rows. Compare the requests in
`tl: h` with `tl: osm` for actual average kHz between OSM counter samples.
For a short boost, `tl: osm_top` also reports the longest measured
interval at the top request during each ten-second reporting period.
On boards with an `osm-l3` register block the survey also reads the
L3 frequency table and labels the row requested by firmware. This
reading alone cannot establish the actual cache clock.

`a618_dvfs=1` on the Metal target uses this ceiling for the GPU as well.
The GMU starts at 267 MHz. An outstanding fence or at least 50% busy time
requests the highest permitted row in the fused speed table. A lighter
load can step up a row. After 50 ms without demand it returns to 267 MHz.
`adreno: A618 DCVS` reports requests in kHz. The GPU field of `tl: h`
reports a separate hardware clock measurement in MHz. A brief boost
can end between those samples.
The samples are taken on governor ticks and split after half a second.
This observation never requests a boost.

With `GRAM_METAL_CHECK=1`, Gram additionally enables `a618_clock=1`.
For up to 120 seconds a separate observer reads the command processor
cycle counter against the GMU's 19.2 MHz crystal. The driver selects
the masked busy event in reserved RBBM counter zero during startup.
Each `adreno: A618 clock fence` line averages adjacent 1–12 ms windows
within one outstanding fence and one acknowledged GMU request. Both
ends must show hardware activity and at least 98% of the cycles in
each window must be busy. `cycles * 19200 / xo` gives the measured kHz.
Up to 24 intervals are reported. Short draws may escape sampling.
These measurements describe the observed windows only. They cannot
establish sustained throughput or shader utilization.

## Direct thermal control

Once a second (`th_period_ms`), it reads every sensor of both TSENS controllers that has a reading. It never
writes to them, and it ignores implausible readings (below −40 °C or above 150 °C). Then, from the hottest reading:

| Hottest | Processors (each EPSS group's frequency row) | Panel |
| --- | --- | --- |
| ≥ `th_trip` (70.0 °C) | one row lower each second, down to the group's floor (1.0 GHz for the small cores, 1.1 GHz for the big ones) | capped, linearly down to 60 % |
| between `th_clear` and `th_trip` | stays where it is (hysteresis) | stays |
| ≤ `th_clear` (62.0 °C) | one row back each second | the cap rises with it |
| ≥ `th_critical` (95.0 °C) | the floor at once | 60 % |
| no reading at all | stays where it is: not knowing how hot it is is no reason to give rows back to a phone held back because it was hot | stays |
| a sensor that had readings silent, the others cool | nothing given back (held further if another is hot) until it answers again: the silent one may be the hot one | stays |

The limiter never raises a group above the row it found at start: without `cpufreq=1` the groups stay at their
300 MHz and it never writes. At the end of the run the rows are restored, so the loader is not left slow.

The panel's cap goes to `hakios_backlight_set_cap()` (`Documentation/backlight.md`, `hw.backlight.cap`): an AMOLED
at full white is heat as well, and an iPhone dims when hot. The GPU's speed is not changed here, because it
belongs to its GMU (`adreno_speed`). `hakios_thermal_step()` exposes how far things are held back, for when the
GPU driver wants to follow.

## Boot arguments and sysctl

| Boot argument | Default (`boot26.py`) | |
| --- | --- | --- |
| `thermal=0/1/2` | 0 (1) | off; read and log the hottest sensor every 10 s; hold back |
| `th_trip=`, `th_clear=`, `th_critical=` | 700, 620, 950 | tenths of a degree; must satisfy clear < trip < critical, otherwise the defaults are used |
| `th_period_ms=` | 1000 | 100 to 10000 |

`sysctl hw.thermal`: `hottest` (tenths of a degree), `step`, `most`, and `trip`/`clear`/`critical`, which root can
change while running, for tuning without a new kernel.

## Device data

The driver reads the board's row (`hakios_board()`): `thermal { }` and `cpufreq { }` of the SoC's file, and
`thermal { }` of the board's. For the SM7350 and SM7325 phones so far, whose board files are their
packages on the `devices` branch:
- TSENS `tsens_tm_physical` at 0x0c263000 and 0x0c265000;
- EPSS at 0x18591000, three groups of 0x1000;
- floors 1000/1100/1100 MHz.

`tools/boards.py new --dts` reads the first two from a device tree. A board without `thermal { }` is
told so and nothing is read. Without `cpufreq { }` in its SoC file the limiter only looks.

## Testing

`workbench/run.sh` runs:
- `thermal_test.c`: the arithmetic (sensor word, hottest reading, steps, hysteresis, rows, panel cap).
- `thermal_driver_test.c`: the driver itself, unchanged, against a model of two TSENS controllers and three EPSS
  groups. Scenarios:
  - off by default
  - looking only
  - heating then cooling, row by row, with the panel cap
  - hysteresis
  - critical, with restore at the run's end
  - never raising when `cpufreq` is off
  - silent sensors (all of them, or the hot one alone): nothing given back
  - tuning at run time
  - an unknown board
  - a contradictory policy

The tests run on the host and under qemu-aarch64.

On the phone:
1. `boot26.py` (`thermal=1`): the log gets `thermal: hottest sensor NN.N C` every ten seconds. These are the first
   numbers to compare with Android's readings for the same sensors.
2. `--boot-arg thermal=2`: under load (`cpuload=1000`), `thermal: ... held back N of M` should appear around
   70 °C, and the temperature should level off.
