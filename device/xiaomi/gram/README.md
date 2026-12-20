# POCO M2 Pro (gram)

This product builds HakiOS XNU for the Huaxing FT8756 variant of Xiaomi
M2003J6CI. The public diagnostic starts an open console on a small APFS
root. [Local storage builds](storage.md) can switch the root to UFS and
mount a writable Data volume. Apple system files, private device identities,
UEFI and vendor firmware stay on the owner's computer.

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
to the loader after 14 seconds. It exposes only `userdata` for read-only
APFS inspection. USB storage commands stay disabled. The explicit return
to the bootloader uses the verified Gen2 PON and reset scratch word.

## Stages

Select a stage with `make bootimage DEVICE=gram GRAM_STAGE=probe`.
Keep `boot.img` and `run.bin` from the same `<stage>/boot/` directory.

| Stage | Extra work |
| --- | --- |
| `first` | One core, console, temperature monitoring and read-only APFS inspection |
| `storage` | Seven cores, battery telemetry and read-only volume inspection for 30 seconds |
| `disk` | Private storage package, UFS root, writable Data and persistence check |
| `darwin` | Local 27.2 restore files, UFS system and cryptex mounts, launchd handoff |
| `darwin_metal` | Same volumes with an authenticated Adreno 618 firmware load, GPU queue and native Metal plug-in |
| `probe` | Read the PMIC keys and WLED5 route without changing brightness |
| `touch` | Start the FT8756, sample the thermistor and show the first input records |
| `touch_live` | The same touch test with a 50-second window for manual contact tests |
| `gauge` | Read voltage, current, USB presence and charger status without writing to the PMIC |
| `therm` | Measure battery, NVM, quiet and display thermistors using the two ADC5 peripherals and restore their controls |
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

## Optional SM7125 stages

Each stage has a separate loader selection and a bounded return time.
The following stages request seven CPUs, TSENS and the PM6150 gauge and
thermistor. Startup requires a fresh local battery reading of 3550–4509 mV
and 12 °C to below 39 °C. UFS stays off. GPU and modem diagnostics cannot
run together. The legacy `gpu=0` and `wifi=0` switches remain in place for
other backends. The Gram stages select `a618_draw` or `sm7125_radio`.

| `GRAM_STAGE` | Seconds | Scope |
| --- | ---: | --- |
| `gpu_tile` | 50 | Signed ZAP, GMU and a 32 × 16 offscreen RGBA8 tile |
| `gpu_fill` | 50 | Tile and 120 fills at 1080 × 2400 |
| `gpu_flat` | 50 | Fills and one flat 64 × 64 triangle |
| `gpu_color` | 50 | Fills and two triangles with interpolated colors |
| `radio_preflight` | 20 | Check reservations, SMEM headers, RPMh resources and modem segments before starting MPSS |
| `modem` | 45 | Start the signed modem and serve RAM files over GLINK |
| `gnss` | 300 | QMI LOC satellite reports, with Wi-Fi off |
| `wlan_caps` | 55 | Query WCN3990 capabilities |
| `wlan_firmware` | 55 | Load board data and inspect the copy engines |
| `wifi_scan` | 75 | Passive channel scan |
| `wifi_join` | 90 | Join a configured WPA2-Personal network with CCMP and request DHCP |
| `wifi` | 120 | Also present `en0` and use XNU sockets to check gateway replies and DNS |
| `wifi_gnss` | 300 | Run the `wifi` checks and QMI LOC concurrently on one modem |

### Adreno 618

Supply `a618_gmu.bin`, `a630_sqe.fw`, `a615_zap.mdt` and `a615_zap.b00`
through `a615_zap.b02` from this phone under `firmware/gram/adreno/`
or `$GRAM_FIRMWARE/adreno/`. Use the matching local UEFI described above.

```sh
make bootimage DEVICE=gram GRAM_STAGE=gpu_color
```

Use the ordinary USB procedure with `gpu_color/boot` and selection
`gram_huaxing_gpu_color`. Keep the inline APFS root and payload private.
The kernel requests 267 MHz, uses a fixed offscreen target, checks its
contents and reports through `kern.a618_gpu`. This path does not expose a
command queue to apps. The [Arcturus encoder](../../../graphics/arcturus/README.md)
generates the fixed triangle fixtures.

For Metal on the actual phone, follow the [restore steps](storage.md#original-restore-files)
with `GRAM_STAGE=darwin_metal`. This selection uses the A618 system driver.
It publishes `HakiosGPU` only after a guarded RGBA8 readback and queue fence.
PID 1 binds the arm64e bundle read-only at
`/System/Library/Extensions/HakiosMetal.bundle` and enables discovery before
starting launchd. The device plug-in is built with `IOKIT_ONLY=1`. The
builder checks for the A618 compiler and rejects the test backend.

The Huaxing Metal image also needs the panel's `ft8756.bin` beside
the `adreno/` directory. The builder validates the image lengths and
packages only the named firmware files in the private RAM disk. Touch
runs from volatile controller memory. The power and volume keys and
PM6150 WLED brightness control are enabled, with an initial level of
600 on the driver's 0 to 1000 scale.

The Huaxing Metal build also packages HakiOS's display-mode and brightness
libraries on the private RAM root. It uses the same clients as the Darwin
image builder. The mode bridge goes to SpringBoard. The brightness bridge
goes to SpringBoard, backboardd and Preferences. This panel supports
dimming, so the Gram build keeps the system idle timer. The hardware
check requests brightness traces with `bl_trace=1`.

The input-only library runs in backboardd and opens `/dev/hakios-touch`
read-only. It shares the Darwin HID service properties and touch encoder
with `userland/userland/src/inject.c`. The physical side and volume keys
use the consumer-control service. When the display sleeps, use the physical
side key. A touch never becomes a key press. The kernel checks its optional
five-finger return gesture before the reader receives the sample.

Without touching the phone, look for `dtouch: queue open` and then
`dtouch: event server opened digitizer 1 buttons 1`. These show that the
reader opened the device and the HID event server acknowledged both
services. They cannot confirm actual touch response. A first dispatched
digitizer event and a first button event are logged separately, without
coordinates. An idle FT8756 may return `ff ff` on periodic polls. Check
the controller's final report and contact counts after physical input.
The return log splits reads by pending interrupt (edge or asserted
line), active contact and idle poll.
It also counts repeated active scans and scans with multiple moving
fingers. None of these counters proves that a contact was deliberate.

The FT8756 publishes new contacts and movements from one scan in a
single queue transaction. The standalone reader walks each batch once
in reverse to find redundant positions, then delivers events in order.
Adjacent movements with one scan timestamp can share a HID hand, with
one position update per moving finger. A key, landing, lift or short
read ends the group. No timer holds input waiting for another record.

As in Xiaomi's `gram-q-oss` FT8756 driver, the controller's USB mode
follows cable presence even when the battery supplies net current.
The touch thread uses a fresh PM6150 gauge sample after firmware startup
and checks again between gestures. It verifies register `0x8b` before
and after a change. A missing sample leaves the controller alone. Look
for `ft8756: USB mode 1 verified` on the tethered phone. This controls
only the panel's touch firmware. It never programs the charger.

The GPU shares system RAM. The IOVA window describes addresses available
for mappings. It does not reserve that much RAM on startup. Live allocations,
cached buffers, command rings and surfaces contribute to actual memory use.
`maxBufferLength` is a per-buffer limit. Use `currentAllocatedSize` to follow
a client's active allocations. Hardware tile memory is separate.

For a one-shot check, add `GRAM_METAL_CHECK=1` to the `darwin_metal`
build. A separate arm64e client asks iOS for the default device before
launchd, measures a 4 MiB allocation and release, imports shared pages,
copies and fills buffers, then checks a separate 32 KiB read-only import
by copying every byte through Metal and verifying its release. It also
reads back a 32 × 16 render target.
Its alarm is 25 seconds. The normal boot omits this executable.
`GRAM_USTACKS=backboardd` requests five stack samples starting at
124 seconds. With multiple process names, for example
`GRAM_USTACKS=lsd,backboardd,thermalmonitord`, the loader collects ten
samples at 30-second intervals starting at 75 seconds and enables periodic
CPU summaries. Stack samples and framebuffer captures stay private.

The normal timer is 360 seconds. To allow LaunchServices to build a new
application database, build one private image with `GRAM_FIRST_BOOT=1`.
Its loader accepts only a 900-second timer. Keep the same battery and
temperature monitoring throughout. Omit the variable and rebuild for
subsequent boots. The normal loader rejects the longer interval.

The Gram builder defaults to XNU's `DEVELOPMENT` configuration. Set
`GRAM_KERNEL_CONFIG=RELEASE` on a private `darwin_metal` build to measure
startup with the release kernel. The builder records this choice in the
profile and checks the linked kernel's version string before packaging.
Keep the same loader, monitoring, storage and GPU options for comparisons.

For a supervised session with no elapsed time limit, build the private
`darwin_metal` image with `GRAM_MANUAL_BOOT=1` and omit `GRAM_FIRST_BOOT`.
This loader alone requires `loader_return_after=0`. Keep polling the loader
over USB, monitor board, battery and die temperatures and request `oem stop`
through the same client when finished. Wait for the returned result before
rebooting. XNU syncs Data and stops the GPU on this path. This build uses
`touch_exit=0` so that a spurious five-finger hold cannot end the session.
The touch queue still delivers contacts. The software
watchdog, kernel heartbeat and cooling checks still apply. After 180 seconds
without a host command the loader requests an orderly return. With multiple
`GRAM_USTACKS` targets, sampling continues once a minute. With one
target it samples every five seconds starting at 40 seconds, to follow
short-lived processes across restarts. With
`GRAM_IO_CHECK=1`, the live log includes sampled bundle counts.

For 24B119 on the Huaxing Gram, set `GRAM_THERMAL_BRIDGE=1` with
`darwin_metal`. The builder validates the local N104AP thermal profile
and mounts a private RAM copy read-only. The six required readings are the
CPU and GPU TSENS zone maxima, battery thermistor, NVM, quiet and LCD.
The adapter reads `hw.thermal.board` for individual queries and for the
periodic HID dictionary. Unavailable measurements stay unavailable.
The daemon checks the readings, and the kernel still enforces the board's
independent cooling policy. Keep the generated profile and library local.

The ADC5 preflight count includes dropped SPMI reads of the channel
and settling delay before enable. Each gets at most three attempts.
A retry reads the same register and must still match the written value.
After the trigger, up to two dropped status reads can use the next
scheduled poll within the original 80 polls. A conversion fault takes
precedence over the completion bit and invalidates the sample.
Writes, mismatches, enable, triggers, conversions, GPIO and restore
verification are never replayed. An invalid board sample still prevents
GPU startup and stops a supervised boot.

For the first UI commit, combine `GRAM_MANUAL_BOOT=1`,
`GRAM_WATCHDOG_TRACE=1` and `GRAM_USTACKS=SpringBoard`. This samples just
the first thread every two seconds starting at 25 seconds.
`ustacks-cpu` reports its last processor, priority, switches and cumulative
time in microseconds. Compare samples with the same PID and thread ID.
Subtract the change in `user_us` plus `system_us` from the change in
`runnable_us` to estimate time queued for a CPU. Subtract the change in
`runnable_us` from the elapsed time to estimate time blocked. Use several
samples because the counters update at scheduler events. The stack label
`(running)` includes runnable threads. Last CPU samples cannot establish
residency. RELEASE can charge kernel time to the user counter.

On a blocked single-thread sample, `ustacks-wait` reports the scheduler's
wait hint and time since the last switch off CPU. `port_send` means the
thread was waiting for space to send a Mach message. `port_receive` means
it was waiting to receive one. The hint alone cannot identify the peer or
prove a reply was expected. Other numeric hints are in XNU's
`osfmk/kern/block_hint.h`. Compare the stack, switch count and `off_cpu_us`
across samples. A transition or missing switch time can omit this line.

On A618, `GRAM_WATCHDOG_TRACE=1` also records `a618-progress` at 60, 80
and 100 seconds from GPU service startup. `at_us` is the actual Mach
timestamp and `elapsed_us` is relative to that startup. The submitted and
retired fence sequence numbers include the initial driver probe. A busy
queue lock can delay a sample by up to a second of retries or leave it
unavailable (`queue_busy`). Swaps count framebuffer presentations.

`GRAM_METAL_CHECK=1` also records up to 16 `A618 slow fence` lines.
The same fence must remain at the head of the queue for at least
100 ms of observations. `head observed` is a lower bound. `measured`
uses a short busy interval from the existing governor samples. Zero
means no valid measurement. It is independent of the requested rate.
Use the GPU command timestamps to measure a draw. Several submissions
can wait behind a single slow draw.

During the same trace, `a618-import` reports up to 24 host buffer errors
or read-only imports. `first` is the original VM wire result and `result`
is the final status. `stage read_only` means VM allowed reading whole
pages after denying a writable import. The GPU mapping remains read-only
and a submission declaring writes to that buffer is rejected.

`a618-vsync` records every 60th timer callback for each subscribed client.
`vsync_callbacks` totals the callbacks across all clients. If no client
requests the type 5 notification, this can stay at zero during normal
swaps. A software timer or a timer aligned to observed readouts measures
neither notification delivery nor physical panel refresh interrupts.

The same trace records the first 64 framebuffer requests as `a618-swap`,
including `queue_timeout` or `gpu_timeout` drops. All times are absolute
Mach microseconds. Compare consecutive `offer_us` values for gaps in
requests. For each completed swap, `queued_us` marks admission and
`picked_us` starts presenter work. The presenter checks for a newer
submission before `fence_us`, then waits for GPU completion until
`ready_us`. After optional pacing, `draw_us` starts display preparation,
`composed_us` ends composition, and `end_us` follows copy or flip submission
and slot release. These timestamps do not measure physical scanout.
The five-second summaries average fence time over presented frames.
GPU timeouts have their own total wait time and count. Queue timeouts
are included in the overall drop count but never waited on a fence.
A dropped swap cannot replace the surface's last presented submission.

On the A618 a long wait backs off from 200 to 500 and then 1000 µs
between polls while the same retirement value persists. Short waits
keep the original cadence. Progress restores 200 µs polls. The original
deadline still bounds each sleep. With the watchdog trace, `a618-poll`
counts retries and how many used the longer interval. Counts include
timeouts. The `waits` and `waited_us` fields cover completed waits only.

For each referenced layer, match `a618-layer` by `attempt` to see its
surface ID and size (0x0 if missing), requested source and destination
sizes, and whether this swap supplied the layer afresh.

The seconds on `cputop` are the configured sampling delay. Check
`cputop-window` for elapsed time between completed process scans and
the latest scan duration. When a scan takes several seconds, processes
may cover substantially different intervals in that report and the next.

Add `GRAM_SB_IPC=1` to that supervised SpringBoard trace for a private
`sb-ipc` record when the sampled main thread has waited at least 250 ms
in `mach_msg2_trap`. This covers a combined send and receive on the
request's reply name or a receive with an explicit sync destination.
`dest_name` is a numeric name in SpringBoard's namespace. The sample
resolves its current send right under the port lock. `resolved 0` means
that lookup failed. `receiver_pid -1` means no user receiver was found.
A receive-only sample has `id_valid 0`. The trace records no payload or
kernel address. It skips calls between samples and cannot identify a
previous owner if the receive right moved. The limit is one record per
second and 96 per boot. The normal Mach path is unchanged.

Add `GRAM_UI_PROFILE=1` to count instruction samples on that thread. The
`dprof` records, image addresses and symbols belong in the private log.
The `cputop-arch` count is cumulative across the whole system.

For a supervised Setup launch trace, use
`GRAM_USTACKS=SpringBoard,backboardd,Setup GRAM_SB_IPC=1` with
`GRAM_MANUAL_BOOT=1 GRAM_WATCHDOG_TRACE=1`. This samples one thread per
process every two seconds. Only SpringBoard gets Mach destination tracing.
Use `GRAM_SB_IPC=2` with the same three targets to include Setup sends
and replies. The rate and boot limits apply independently to each client.
`queue` shows depth and limit at lookup. Check `resolved` before using
these fields. There is no queue history or message body in these samples.
Mode 3 adds backboardd main-thread waits. When a sampled wait resolves
to backboardd, the same pass can also capture its worker stacks.
These dumps are at least two seconds apart and limited to six per boot.
In mode 3, each `ustacks-policy` sample records the main thread's
requested/effective task role and QoS, with the task ceiling and
scheduler bucket. Compare to `ustacks-cpu` by thread and timestamp.
Runnable time includes CPU time. Counters update at scheduler events,
so use several samples with intervening context switches.
Keep the whole log private.
If runningboardd ends Setup with code `0x8badf00d`, the same private
trace captures its termination description. The SpringBoard observation
setting leaves all runningboardd decisions in force.

For a compositor CPU profile, use `GRAM_UI_PROFILE=backboardd` with
`GRAM_MANUAL_BOOT=1 GRAM_WATCHDOG_TRACE=1` on `darwin_metal`. The
profiler samples all running threads of backboardd, including workers.
Keep `GRAM_USTACKS=SpringBoard GRAM_SB_IPC=1` to correlate its work
with the shell's waits. Neither syscall tracing nor a change to watchdog
policy is required.

Each private `dprof` report covers about ten seconds of sampling.
Count `u` and `k` as user and kernel instruction samples. Use `l` and
`c` as caller clues only. A blocked thread does not contribute CPU
samples. Compare reports with `cputop-window`, framebuffer drops and
frame timings. Check performance again with the profiler off.

Give a phone with persistent Data a stable unit identity. Run
`python3 tools/identity.py gram >/dev/null` once, then export
`GRAM_UNIT_FILE="${XDG_CONFIG_HOME:-$HOME/.config}/hakios/identity/gram"`
for each build and verification. Use a distinct name for a second handset.
Keep the seed, generated images, manifests and boot logs private. The
restore device tree supplies the model, while this seed keeps the same
unit across boots. Without it the loader generates a new unit each run.
For one supervised diagnostic run, combine `GRAM_MANUAL_BOOT=1`,
`GRAM_WATCHDOG_TRACE=1` and `GRAM_SYSTRACE=SpringBoard` with
`GRAM_USTACKS=SpringBoard`. This enables XNU's failed BSD call trace
for that executable. You can also select `chronod` or `backboardd`.
The loader rejects an unfiltered or all-calls trace. Paths, arguments
and crash details can appear in these logs. Keep them private. Tracing
changes startup timing. Repeat with `GRAM_SYSTRACE` unset for comparisons.
Use the thread samples for Mach waits, which BSD tracing does not cover.

To compare widget registration with display work, select
`GRAM_USTACKS=SpringBoard,chronod,backboardd` during a manual watchdog
trace. This takes a snapshot of all three processes every ten seconds.
Gram adds the CoreDuet and Knowledge directories from the Darwin builder
to the Data template. The bootstrap reports whether they already existed.

An optional diagnostic build can also set `GRAM_WATCHDOG_OBSERVE=1`
with both manual mode and watchdog tracing. While the verified watchdog
client holds the service, XNU can record the first two SpringBoard
startup ping timeouts without delivering the termination request.
The 24B119 daemon did not query selector 5 before taking action. Leave
that selector and enforcement for every other service unchanged.
The diagnostic does not provide any service replies, change the kernel
check-in deadline or acknowledge a fatal request.
Keep host telemetry active. Leave this option unset when measuring
normal watchdog enforcement.

In a watchdog trace, selector 2 records an accepted 2,048-byte fatal
report as 32 offset-tagged hexadecimal lines in the private loader log
before returning to the loader. The report can contain personal data.
Never include it in published logs or product archives.

For a manual session, `GRAM_WATCHDOG_TRACE=1` records the reason string
when watchdogd terminates SpringBoard or thermalmonitord. It also logs
the receiving PID and queue depth for up to 64 full queues encountered
by watchdogd on nonblocking sends. Keep the log private. With
`GRAM_USTACKS=SpringBoard,thermalmonitord` this also samples
both processes every ten seconds from second 30. The service start time,
check-ins and 120-second XNU watchdog period are unchanged.

Use `GRAM_LS_TRACE=1` to diagnose catalog reuse. This limits path tracing
to LaunchServices lookups by `lsd`. The private log may include container paths.
If an older storage overlay lacks thermistor settings, regenerate it from
the matching `devices` branch with the original storage window.

For a temporary Darwin boot, export `GRAM_EPOCH=$(date +%s)` when
packaging and keep that value for verification. Refresh it for each
new boot. XNU uses this time in seconds when the firmware clock is
unavailable or stale. Without a usable time it can fall back to the
kernel build date on every restart. This leaves the PMIC RTC untouched.

Use `GRAM_IO_CHECK=1` to measure the loader's storage path before
launchd. `ufs_bench=2` reads up to 68 MiB of consecutive blocks from
System in disjoint runs at 4 KiB through 4 MiB per request. The rates
include the mailbox and memory copy. The `ufs-io` return report groups
all completed requests by size. Divide the tick counts by the reported
counter frequency for seconds of service. Write service includes cache
flushes, readback and both checksums. These are measurements of the
installed storage stack. The flash's theoretical bandwidth needs a separate
link and device measurement.

During a live Data-volume boot the loader checks for one pending UFS
request between completed 1 MiB USB upload chunks. This keeps a log or
screen capture from monopolizing the storage service for the whole upload.
It leaves write verification and both APFS flushes in place. Compare
`usb_pickup_us` and `max_pickup_us` with the same capture interval.
`usb_pickup_us` counts pickup time for requests posted while the loader
was processing USB. It cannot attribute that entire time to USB.

At shutdown `ufs-mailbox` divides each matched request into pickup,
firmware service and completion observation. `ufs-observe` splits the
last interval by polling mode and whether a context switch occurred
during the request. The scopes overlap. The first 100 seconds exclude
the benchmark, and SpringBoard covers only direct submissions. A switch
can happen before completion, so these totals cannot measure time off CPU.

`ufs-access` reports mailbox lock wait, maximum wait, pickup and firmware
service in microseconds by caller and direction. The first 100 seconds
include lock attempts and submitted requests according to their own start
times. One acquisition can serve several requests. `owner_delay_switch_us`
is the part of the wait overlapping earlier holders' observation intervals
when they both requested a delay and switched threads. Reads and writes
share this lock. Concurrent waiters can count the same interval, so the
sum describes waiting threads. A nonzero `clipped` counts waits that reach
beyond the 32 retained intervals and makes the overlap a lower bound.
These figures exclude the separate write serialization mutex.

For a comparison, keep `GRAM_IO_CHECK=1` and use the normal 2000 µs poll
first. On `darwin_metal`, set `GRAM_UFS_POLL_US=3000` for the second run.
The experiment also accepts 2500. It leaves the benchmark unchanged.
Only requests still outstanding at 2000 µs during the next 100 seconds can
extend polling. Each extension reserves its full extra interval from a
shared 500 ms allowance. The `ufs-poll` lines show reservations and how
many requests finished before entering timed waits. Preemption, backoff
after the ceiling, timeout and write verification stay in effect. Omit
the setting or use zero to restore standard polling.

The I/O check also runs the concurrent memory benchmark, samples
per-core load every five seconds, requests UFS and DDR clock readings,
groups neighboring APFS reads, and estimates distinct bundle metadata opens.
On writable volumes it samples file traffic at 4 MiB and each doubling,
up to 128 reports per mount. The most recent writable opener and the
process submitting a buffer may differ, especially during pageout.
Neither diagnostic logs paths. The clock survey uses the firmware's frequency
counter before starting XNU. A missing reading leaves that clock unverified.

To follow the first LaunchServices scan without logging app names, use the
same System image that was installed on the phone. Save a live or returned
loader log with `GRAM_IO_CHECK=1`. The helper reads local files only.

```sh
tools/apfs/build-tool.sh "$PRIVATE/apfs-tool"
python3 device/xiaomi/gram/catalog.py "$PRIVATE/run.log" "$PRIVATE/System.apfs" \
    --apfs-tool "$PRIVATE/apfs-tool"
```

Positions use directory order for installed bundles and the bootstrap's
sorted alias order for staged apps.
Concurrent workers and repeated passes can move backwards. A completed
scan requires separate evidence of a usable catalog.

The Metal target uses [load and thermal feedback](../../../Documentation/thermal.md#adaptive-osm-control-on-gram)
for the OSM CPU clocks. The hardware check also prints the available rows.

#### Warm the Adreno shader cache

Some QuartzCore specializations take longer than the window server's
watchdog interval on first boot. Capture the loader log with
`GRAM_METAL_CHECK=1`. Build the host and iOS Mesa libraries from the same
sources using `graphics/arcturus/tools/mk-mesa-host.sh` and the arm64e
Metal build. From the project root, with `PRIVATE` outside the checkout,
run the following commands in the same build environment.

```sh
make -C graphics/arcturus CHIP=618 MESA=1 IOS_ARCH=arm64e a618-stage-seed
python3 device/xiaomi/gram/shader_seed.py --restore "$DARWIN_FW" \
    --output "$PRIVATE/seed" "$PRIVATE/boot.log"
GRAM_METAL_SEED="$PRIVATE/seed" make bootimage DEVICE=gram GRAM_STAGE=darwin_metal
```

The host compiler uses the restore's QuartzCore AIR, the recorded
specialization constants and the pipeline sample count. It prepares
unlinked vertex and fragment stages. The phone links the programs and
executes all draws on its Adreno. Missing stages still compile on the
phone. Pass multiple logs or use `--previous "$PRIVATE/seed"` with a
fresh output directory for later profiles. Rebuild from the logs if
the compiler, ABI or restore changes. Keep all stages and manifests local.

For 24B119 add `--setup-text` to the seed command to include the
antialiased greeting in SetupAssistantSupportUI. The builder checks
both libraries against the local restore before packaging the stages.
This targets cold compilation. All four antialiasing samples still run
on the GPU. For read-only A618 fragments with a rolled sample loop,
the compiler can reuse constant-address buffer reads from a loop
header. Conditional and dynamic-address reads stay inside their guard.
The Mesa host tests exercise these cases on both chip profiles.

Add `--springboard` for logs with successful SpringBoard, Setup or iconservicesagent
pipeline links from the opt-in hardware check. The tool accepts known
RenderBox and SiriUICore entry points with the full observed constants.
Include the original backboardd profile as well. Incomplete requests
are ignored. The compiler and every included library must still match.

### MPSS, QMI LOC and WCN3990

The signed modem and calibration files exceed the ordinary payload
budget. These stages use a separate APFS root, limited to 128 MiB.
A Linux host needs Python 3, `mcopy` from mtools, fastboot and space in
`/dev/shm` for extraction and image construction. Put the original
`modem.img`, `modemst1.img`, `modemst2.img`, `fsg.img` and `fsc.img`
from this exact phone in a private directory outside the checkout.
Keep the original backups intact. The radio helper reads local files
and stages a temporary copy in RAM. It never writes a phone partition.

Build one stage per fresh boot. The following example assumes the
identity, SKU, panel and Mu checks above have passed and `BACKUP` names
the private directory. Run it from the repository root.

```sh
STAGE=gnss
make bootimage DEVICE=gram GRAM_STAGE="$STAGE"
OUT="out/target/product/gram/$STAGE/boot"
(cd "$OUT" && sha256sum -c SHA256SUMS)
fastboot -s "$SERIAL" getvar product          # gram
fastboot -s "$SERIAL" boot "$OUT/boot.img"
fastboot -s xnuloader getvar selection       # gram_huaxing_gnss
python3 device/xiaomi/gram/radio.py "$STAGE" --backup "$BACKUP"
fastboot -s xnuloader oem run
fastboot -s xnuloader getvar result          # repeat until returned
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged "$OUT/radio.log"
fastboot -s xnuloader oem ramdisk none
fastboot -s xnuloader reboot bootloader
```

Here `radio.py` handles both uploads. Skip the ordinary `stage run.bin`
step. The helper checks the product hashes, loader selection, display,
modem layout and file sizes. Radio files are assembled in a temporary
directory on tmpfs. Keep logs private and use a trusted host and USB
connection. After a failed run, return to OEM fastboot before trying again.

For `gnss` and `wifi_gnss` the helper sends host UTC. The optional `--area`
prompt accepts latitude and longitude in decimal degrees and rounds them to two decimal
places. A hint is never proof of a fix. Look for `satellite_fix 1` with
satellites used. The console reports counts and omits coordinates.

The GNSS status distinguishes listed, heard, tracked and used satellites.
The age shown is elapsed time since the last position report arrived,
including reports without a fix. A fresh solution requires a matching
session with the receiver on, success or an intermediate result, valid
angles and positive finite horizontal uncertainty. The report must include
a complete nonempty list of satellites used and flag satellite participation.
Reference and injected estimates are excluded. The diagnostic expires a
fix after three one-second reporting periods. Engine stop, service loss
and modem failure clear it immediately. The kernel-only
`hakios_sm7125_gnss_snapshot` API returns coordinates only for a fresh
solution. A current fix and delivery through CoreLocation remain unverified.

For `wifi_join`, `wifi` or `wifi_gnss` the helper prompts without echo for
an SSID and passphrase. The temporary RAM root contains a derived key. Use only
an authorized network. In `wifi` and `wifi_gnss` the console sends ICMP echo
requests to the on-link gateway and asks it for `example.com` only when DHCP identifies
that gateway as the DNS server. MPSS requests low power for the cellular
radio. These stages do not provide LTE data, Apple80211 or Settings support.

Only `wifi_gnss` requests both services. For that stage check for a positive
`sm7125-loc: sky reports while en0 up` count, gateway replies and, when
applicable, a verified DNS response. The count measures simultaneous
operation of the receiver and interface. A satellite fix is a separate
result. Check the session stop result and station teardown before resetting
to OEM fastboot. This test runs entirely in RAM with UFS and Metal off.

## Check the ADSP transport

Only `radio_preflight` checks the AP/ADSP shared memory partition (hosts
0 and 2). The `sm7125-lpass` line lists uncached sizes in bytes for SMP2P
items 443 and 429 and GLINK items 478–480. Zero means the entry was absent
from the uncached list. An empty partition has a valid header and no
allocations. A stable zero header leaves initialization unconfirmed.
Failures report a reason and leave the modem check unchanged. The probe
reads only headers and never starts the DSP. Entries can survive an
earlier boot and do not establish a live sensor stream.

## Check sensor firmware offline

Use the matching Gram board package, Python 3, mtools and debugfs on
Linux. Keep the phone's original `modem.img` and `persist.img` in a private
directory outside the checkout. Point `VENDOR` at an unpacked Gram MIUI
vendor image (ext4). These commands only check local inputs.

```sh
python3 device/xiaomi/gram/sensor_firmware.py --backup "$BACKUP" --adsp-only
python3 device/xiaomi/gram/sensor_firmware.py --backup "$BACKUP" --vendor "$VENDOR" --socinfo "$SOCINFO"
```

For the second command, supply one measured IDP board capture. The JSON
object contains exactly six unsigned integers from SMEM item 137, with
each little-endian field read from the byte offset shown below.

| Field | Offset |
| --- | --- |
| `format` | 0 |
| `soc_id` | 4 |
| `version` | 8 |
| `hw_platform` | 52 |
| `platform_version` | 56 |
| `platform_subtype_id` | 64 |

Read only these fields from an item of at least 68 bytes using format 0.6
or a later 0.x revision. The [Gram Linux driver](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/gram-q-oss/drivers/soc/qcom/socinfo.c#L170-L201)
defines the layout. Alternatively, pass `--soc0 DIR` with the six saved
sysfs files `soc_id`, `revision`, `hw_platform`, `platform_version`,
`platform_subtype_id` and `platform_subtype` from this phone.

Add `--pack` to create a private `fw/` tree under a fresh directory in
`/dev/shm`. Remove it after use. The full tree includes a sorted FastRPC
manifest and the phone's calibration. Keep it local and uncompressed.
The helper omits the empty registry marker. It preserves the vendor
configuration but cannot provide Android property services. It neither
boots the phone nor changes ADSP power votes. Firmware authentication,
driver startup and sensor samples remain separate hardware checks.

## Evidence and limits

### Boot from UFS on 2026-12-19

On one 6 GiB / 64 GB Huaxing phone, revision `df1395c2` booted the
bundled `disk/boot/storage.img` from the OEM boot partition without a second
USB transfer. It ran `/sbin/gram-init` from UFS as PID 1, mounted 33.12 GiB
of APFS Data at `/private/var` and verified a 64 KiB record across reboots.
The fourth generation was read back after a firmware update and a kernel
panic. The [storage guide](storage.md) covers the installation and limits.

On a temporary `darwin_metal` boot at `37fc4d5c`, the original 24B119
`launchd` ran as PID 1 from UFS. Its cache loader verified the signed job
cache and sent it to launchd. The GPU wrote all 512 expected pixels with
both fences complete and no guard errors. `backboardd` selected Adreno 618,
created a Metal command queue and started compiling render pipelines.
This first run returned to the OEM bootloader after repeated `watchdogd`
crashes looking for the primary PMU. The recovery image stayed installed.

### Metal and storage measurements

These temporary `darwin_metal` boots used the same 6 GiB Huaxing handset
and 24B119 System, cryptexes and writable Data on UFS.

* **GPU.** The arm64e Metal client identified the Adreno 618. Allocations
  rose by 4 MiB and returned to baseline on release. Shared import, blit
  and all 512 render pixels passed. A hardware sample reached 750 MHz.
  On the 1080 × 2400 boot screen, packed vector promotion reduced a
  QuartzCore shader from 41,248 words at `dd99816f` to 32 at `50f88611`.
  The measured full-screen draw fell from 736.044 to 9.733 ms and the
  three-draw pass from 746.79 to 13.62 ms. The captured frames matched
  byte for byte. These timings cover the boot logo only.
* **UFS.** At `607f523a`, sequential System reads of 4, 16, 64, 256, 1024
  and 4096 KiB per request yielded 29, 97, 234, 281, 359 and 443 MB/s
  respectively. The last point used four requests. The measured path
  includes a serial loader mailbox and copies. The maximum link rate
  and sustained large writes remain unverified.
* **Data.** In two 360-second boots the loader wrote 4,849,737,728
  bytes at `50f88611` and 326,377,472 at `607f523a`. Between those builds
  the driver began mapping outgoing page data read-only. Final sync took
  37,286 ms and 29 ms respectively. Both runs verified the writes by
  readback with zero I/O errors. The background workloads varied. These
  counts exclude flash-internal write amplification.
* **Clocks.** One Silver core serviced the loader. Five Silver and two
  Gold cores ran XNU. We observed the 1804.8 and 2323.2 MHz CPU rows
  and the board's 1555.2 MHz Gold cooling cap. All 72 DDR samples at
  `607f523a` read 1805 MHz rounded. Firmware requested L3 row 7
  (1209.6 MHz). The table extended to 1459.2 MHz. The survey reads
  the request and leaves it unchanged.

The two six-minute runs reached 1024 LaunchServices metadata opens at
329.2 and 326.8 seconds from the first thermal sample. Both reached the
same plug-in during registration. SpringBoard was waiting for the catalog.
The stock thermal monitor and watchdog also restarted. These observations
do not establish a working lock screen or home screen.

### First catalog and restart

Using the same private unit identity and installed volumes, `af52b5c8`
ran past the six-minute and 15-minute limits in supervised manual mode.
The full restore contained 216 bundles in Applications, 50 staged apps
and 326 ExtensionKit bundles. The scan progressed through plug-ins and
frameworks, with at least 1,413 distinct Info.plist files sampled.
The first successful open of the final LaunchServices catalog came
1,393 seconds after the first thermal sample. SpringBoard selected
Adreno at 1,422 seconds. Four SpringBoard processes received SIGKILL
from watchdogd. A manual host stop synced Data and stopped the GPU.

On the next temporary boot with the display libraries at `d55b967b`,
the same catalog opened at 44 seconds and SpringBoard selected Adreno
at 88 seconds. A stack sample reached Cover Sheet gesture registration.
The watchdog still terminated SpringBoard during startup. Captures
alternated between black and the Apple logo. The time to open the
catalog measures one part of startup only.

### Watchdog diagnosis on the release kernel

The supervised RAM boot at `876a97b6` retained watchdogd from startup.
Elapsed times here start at the first thermal sample. The saved catalog
opened at 31.5 s, and SpringBoard selected Adreno 618 at 58.1 s. The
first two service failures had different causes.

* At 94.4 s thermalmonitord answered its health check with a zero sensor
  mask. The expected mask had 49 bits set. The first 34 complete sensor
  names in the description matched the order of the N104AP thermal
  profile. The board driver still measured CPU 58.3 °C and GPU 50.3 °C.
  Reading TSENS and PM6150 in XNU does not populate the sensor services
  that Darwin queries. This mask counts checks in the restore profile,
  not physical sensors on Gram.
* At 114.2 s watchdogd reported that it could not send a ping to
  SpringBoard and had received no successful check-in for 62 seconds.
  The immediately preceding send returned `MACH_SEND_TIMED_OUT` with
  a zero timeout. This is consistent with a full queue. The trace omits
  port names. Samples of the main thread showed Home Screen layout,
  preferences and bundle loading during that interval. They do not
  identify a single blocked call.

These events are independent of the 120-second XNU timer that monitors
watchdogd itself. A SIGKILL of a service does not indicate that the
kernel timer expired or that a board temperature trip occurred.

On the next boot (`dfe5419a`), the failed send immediately before
SpringBoard's termination at 114.2 s reported a queue depth of 6/6 with
PID 1 (launchd) holding the receive right. The active launch cache lists
`com.apple.springboard.oswatchdog` in SpringBoard's MachServices. Check
when the shell takes over its endpoint during startup. The queue trace
does not identify the service name or explain why takeover is late.

At `028c62e2` the real A618 Metal client verified 1,024 compute results,
both indirect draw paths, and all 32,256 pixels of each system-memory
and tiled color pass. The GMEM runs each used two tiles with depth
writes alternately enabled and disabled. This covers the test workload.
Full SpringBoard composition and frame pacing require separate checks.

At `46dd77f4` the polling adapter supplied all six temperatures. The
same thermalmonitord process received pings for the whole run. At
`fb584bf2` all 45 first-launch main-thread samples last ran on either
Gold core. The SpringBoard watchdog receive right still belonged to
launchd when the first check-in window expired. A request from watchdogd
to panic triggers an ordered return. Record this as a failed startup
even if the Data sync and GPU shutdown succeed.

### Supervised setup screen on 24B119

The following RAM boots used the installed System, OS and App cryptex
containers and the existing writable Data. They retained the stock
watchdog service and the Gram thermal profile. All three used
`GRAM_WATCHDOG_OBSERVE=1`. They demonstrate the setup screen under
diagnostic conditions. Normal watchdog enforcement still needs a
faster startup.

| Source | First SpringBoard timeout | First observed ping queued to SpringBoard's own PID | Display evidence |
| --- | ---: | ---: | --- |
| `766163db` | 102.7 s | 162.5 s | Swipe prompt and greeting with SpringBoard syscall tracing |
| `b31d2c1c` | 102.6 s | 162.3 s | Swipe prompt and greeting over wallpaper |
| `9958095c` | 104.2 s | 184.1 s | Wallpaper and successive greetings |

Times start at the first thermal sample. At the first deadline the
service queue was full (6/6) and launchd held its receive right.
SpringBoard kept its PID after the observed timeout. CPU samples show
it building views and waiting on interprocess calls, including Core
Animation commits to backboardd. An earlier 2,048-byte selector 2
report identified SpringBoard as missing its initial check-ins. Port
ownership and queue depth come from the separate Mach trace.

At `9958095c` the A618 counters showed 14/14, 14/14 and 17/17 jobs
submitted/retired at 60, 80 and 100 seconds after GPU service startup.
These include the hardware probe. No client requested the measured
timer callback. This gives no physical vsync rate. Later, 52 of 61
traced frame requests completed and nine timed out on the GPU wait.
Draw timestamps put one greeting text draw above three seconds.
backboardd imported read-only 32, 112 and 128 KiB buffers successfully.
The UI reported zero remaining battery while the local gauge supplied
voltage, current and temperature only. Treat capacity as unknown.
On new Gram Metal Data volumes the initial preferences leave percentage
display at the OS default. Existing preferences are preserved. The
status icon or a low battery alert may still use zero as a fallback.

#### Setup and frame timing

On `bca642ca` the precompiled welcome text linked in 6.5 ms, but a
453 × 252 greeting draw took 2.061 seconds on the GPU. During the
corresponding slow fence a short busy window measured 750 MHz.
Clocking and compilation time alone do not explain that frame.

On `da65d9c4` three SpringBoard RenderBox links took 20.4 ms combined
with the new seed, down from 26.1 seconds on the preceding boot. The
first ping to SpringBoard's PID was queued at 143.2 seconds. The greeting
appeared, then runningboardd terminated Setup repeatedly with code
`0x8badf00d`. SpringBoard aborted during scene invalidation. This
deadline is independent of watchdogd's first check-in.

The same boot grouped APFS transaction writes before the checkpoint
barrier. There were 8,286 transaction writes and 1,346 flush calls for
673 commits. Across the Data volume UFS averaged 69 calls per MiB written,
compared to 141 before grouping. Workloads varied between boots. To check
ordering, duplicate writes and error propagation on a host without an
image, run `bash tools/apfs/build-wtest.sh` and `apfs-work/apfs-wtest io-order`.

#### Checking the display service and Setup

At `44565d92` all six worker snapshots during long UI sends showed
the same three waits in backboardd. One worker was in
`EDRGetDefaultMinScalingFactor`, the display thread waited for a mutex
in `register_libedr_callbacks` and the render server waited in
`set_next_update`. The first five samples had no pending swap or nearby
slow GPU fence. The stock job advertises `com.apple.libEDR.Notification`.
The storage build now starts libEDR for display 1 via the brightness
client in backboardd, using the same helper as the full Darwin image.
Do not start the service from both libraries.

These runs used the same installed volumes, Adreno 618 and the diagnostic
watchdog observation option. Times are approximate seconds since the
first thermal sample. A successful send only establishes delivery to
the port. Normal startup enforcement remains unverified on this path.

| Source | First missed ping | First ping queued to SpringBoard's PID | Setup through screen sleep |
|---|---:|---:|---|
| `44565d92` | 103.2 | 123.5 | Restarted |
| `b9418277` with libEDR | 103.2 | 133.3 | Stayed up |
| `c5ac831d` without stack or draw tracing | 102.2 | 132.4 | Stayed up |
| `f078c613` with scheduling samples | 102.7 | 132.3 | Stayed up |

An intervening test split GPU mapping and fence waits between connections.
It reached a timeout with 1,416 submissions and 1,366 retirements. The
ring advanced later. The split was reverted. The driver now refuses
new submissions after failed recovery. On the reduced-trace run, the
driver reported 239 frames in 5.013 s, then four in 7.744 s during
the greeting. Check the later framebuffer summaries as well as the
first 64 swap records. Smooth interaction and completion of Setup
remain unverified.

In a supervised boot with the same installed volumes, the longest UFS
mailbox pickup during live captures fell from 354 to 37 ms for reads
and 333 to 34 ms for writes after interleaving the uploads. These are
maxima from separate boots, with different request counts. Neither is
a measure of flash bandwidth. The later boot completed 54,056 reads
and 11,223 writes with no unmatched requests or UFS errors. The first
SpringBoard ping still missed its deadline.

### Radio and sensor preflight

At `f078c613` the RAM-only preflight found a valid empty AP/ADSP
partition. None of the five surveyed SMP2P or GLINK entries was present
before DSP startup. The modem preflight passed and the loader returned
to OEM fastboot. This checks the SMEM table boundary on the 16 KiB
kernel. It cannot establish sensor delivery.

At `3db3c8f9` a separate five-minute combined radio boot completed four
scans of 38 channel visits each. The configured SSID was absent across
both bands, so association and DHCP remain unverified on this branch.
The receiver reported 289 satellite lists indoors with no measured
signals or satellite fix. Saved board fields from SMEM validated the
private sensor package with 31 DSP payloads and 301 vendor and registry
files. This checks packaging only. It does not exercise DSP startup,
calibration or sensor delivery to Darwin.

### Console and input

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
and the console received input. Later runs still reported invalid responses
and bursts of contacts. At `39b2b073` a reported nine-contact peak
triggered gesture shutdown. Data synced successfully. Confirm touch
accuracy separately on each panel.

### Earlier lab runs on this handset

These observations predate the migration to `gram-ios27`. Use the
measurements above for this branch.

* **Wi-Fi** covered 38 channel visits and joined a WPA2-CCMP network.
  DHCP, gateway echo replies and a DNS response were verified through
  native XNU `en0`. Throughput, roaming and suspend remain unmeasured.
* **GNSS** reassembled a 4,216-byte sky report from 4,096 and 120 byte
  fragments. One indoor run tracked a GLONASS satellite in 109 of 287
  reports. The final five-minute indoor run had no measured signal. No
  satellite-derived fix was confirmed. The modem flagged an injected
  estimate in a separate run, which was excluded.
* **Adreno 618** used authenticated firmware and a 267 MHz request.
  The tile, 120 full-size fills and both triangle cases passed pixel
  checks. All 2,592,000 final fill pixels and 4,096 interpolated pixels
  matched. These are offscreen results. They do not establish accelerated
  display composition, Metal application support or UI frame rates.

The CPU reported no address authentication feature. A working lock screen,
interactive UI performance, Wi-Fi, LTE and a satellite fix still need
separate validation on this branch.
