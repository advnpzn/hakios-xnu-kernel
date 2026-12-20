# Loader

A UEFI application that plays iBoot's part for the kernel: it finds the payload (kernel, images, boot
arguments) in RAM, picks XNU's memory window, builds the Apple-format device tree and `boot_args`,
and jumps to the kernel. It stays resident: when the kernel is done it returns here with its log, and
the loader takes commands over USB (the fastboot protocol) for the next run.

| File | What it is |
| --- | --- |
| `loader.c` | The loader: its entry point, and the list of its parts. One compilation unit. |
| `src/` | The parts, by topic (below). `src/platform.h` has `struct platform`, which says what the loader needs to know of a machine. |
| `platforms.h` | The boards it knows. **Generated** at build time, not in the repository: `build.sh` runs `tools/boards.py gen`, which writes it into `build/boards/` from the device packages that are present (`loader { }` of `arch/arm64/boot/dts/NAME/board.dts`, `platform { }` of the `soc.dtsi` beside it). |
| `efi.h` | The parts of UEFI it uses. |
| `identity.h`, `mkidentity.py` | Which iPhone Darwin is told it runs on, taken from that iPhone's own device tree: `build.sh` makes `identity.h` from the `DeviceTree.bin` that `darwin/tools/unpack.sh` leaves beside the IPSW (`IDENTITY=FILE` for another). It is Apple's data and is never in the repository; without it the loader is built with a placeholder, and iOS does not start. |
| `mkpayload.py` | Packs the "XNUP" payload: kernel + images + boot arguments (and `identity=FILE`, the identity made from your own IPSW). |
| `mkboot.py` | Packs a phone's UEFI and a payload into the Android boot image `fastboot boot` takes. The board's `[uefi]` section says where the UEFI runs; its build (`SILICIUM_UEFI.fd`, `BootShim.bin`, `device-tree.dtb`) is in `firmware/NAME/uefi/`, which is never published. |
| `build.sh` | Makes `platforms.h`, then builds `loader.efi` with clang and lld. No EDK2. The build is reproducible. |

The Redwood board package and its U-Boot/Mu-Silicium port are maintained outside the kernel in the sibling
`poco-x5-pro-device` and `poco-x5-pro-uefi` repositories. Set `HAKIOS_DEVICES` to the device repository when
building the shared loader. The UEFI repository boots this same generic `loader.efi` through U-Boot's `bootefi`
service; it holds the board-specific menu, USB fastboot and UEFI integration.

At EFI entry, the loader clears the text screen and shows the colored HakiOS banner before its hardware and recovery status lines.

## The parts

`loader.c` includes them in this order; a part may use what the parts before it define. They are not
compiled alone: one unit keeps every function local to it, and the binary is the same byte for byte
as when it was one file.

| Part | What it is |
| --- | --- |
| `src/conventions.h` | What the boot shim, the packer and the kernel agree on with the loader. |
| `src/xnu.h` | The kernel's own structures the loader fills in or reads. |
| `src/base.c` | The loader's globals, memory and strings. |
| `src/console.c` | What the loader says, on the screen and into its log; the caches. |
| `src/logstore.c` | The log kept across runs: a raw write to a partition (phone only). |
| `src/devicetree.c` | The writer of the Apple-format device tree. |
| `src/identity_given.c` | Which iPhone Darwin is told it runs on: the one built in (`identity.h`), or the payload's `identity` entry (`mkidentity.py --blob`), so that a loader built with the placeholder -- one that is passed around -- carries no Apple data and is given it at boot. |
| `src/platform.h` | `struct platform`: what the loader needs to know of a machine; includes the generated `platforms.h`. |
| `src/return.c` | The reset, the way back from the kernel, the jump into it. |
| `src/othercore.c` | The kernel on another core: the stub it starts in, its log read while it runs. |
| `src/charger.c` | The battery, read through the firmware's charger protocols. |
| `src/ufs_crc32.h` | IEEE CRC-32 for the partition table and verified writes, with Arm acceleration where available. |
| `src/ufs_survey.c` | `ufs=1`: what the phone's storage holds, read only. |
| `src/block_page.h` | The page through which the kernel asks for the storage's blocks, as both sides lay it out. |
| `src/ufs_block.c` | `ufs=2`: the kernel reads the phone's storage through the loader: the page's place, the controller, the firmware's tables. |
| `src/own_partition.c` | The one partition a write may reach: is this it? |
| `src/partition_named.c` | A partition of the phone's storage, by its name. |
| `src/dsu_extents.c` | Where the DSU image lies in userdata: Android's `lp_metadata`, read. |
| `src/dsu_place.c` | The DSU image found on the phone, and read through its extents. |
| `src/storage_layout.h` | Checks the enrolled APFS recovery and Data containers against the private layout record before offering writes. |
| `src/ufs_clocks.c` | Optional Qualcomm clock readings for the Gram storage check. Zero Hz means no reading. |
| `src/ufs_service.c` | `ufs=2`, the service itself: the storage's units and partitions listed, the kernel's requests answered. |
| `src/charger_start.c` | The firmware's charger protocols found, the first reading (`charger.c` reads). |
| `src/othercore_start.c` | The kernel on another core: started through the firmware's power interface, watched. |
| `src/watchdog.c` | The hypervisor's watchdog. |
| `src/exception.c` | A fault of the loader into the log instead of onto the screen. |
| `src/payload.c` | The payload: kernel, images and boot arguments, found and taken apart. |
| `src/nvram.c` | The NVRAM image the kernel is given. |
| `src/unit.c` | This unit's identity: serial number, MLB serial, ECID, the Wi-Fi and Bluetooth addresses, the boot manifest's hash, all from one seed (`identity=` among the boot arguments, which `tools/identity.py` keeps per phone; a random one without it). |
| `src/window.c` | The kernel's memory: the firmware's map and the block chosen from it. |
| `src/extra_ram.h` | Claims extra conventional RAM around the payload on selected boards with no low DMA clients. |
| `src/pac.c` | Pointer authentication of the kernel image: keys, and the image's pointers signed. |
| `src/ram_pon.h` | Optional Gen2 PON bootloader restart for a RAM diagnostic. Verify peripheral and SPMI ownership before changing the reboot reason. |
| `src/ram_only.h` | Optional USB diagnostic command policy and selected display check. |
| `src/run.c` | The kernel loaded, given its device tree and boot arguments, and run. |
| `src/usb.c` | The USB command channel: a small server of the fastboot protocol. |
| `src/dsu_write.c` | The system image written through its extents, and nowhere else. |
| `src/dsu.c` | The Darwin system image as an Android DSU image ("oem dsu"). |
| `src/download.c` | Where a download over USB goes, and how much of it fits. |
| `src/upload.h` | Sends staged data in chunks and polls for pending storage requests between live transfers. |
| `src/commands.c` | The commands taken over USB. |
| `src/ramfb.c` | QEMU's display in the shape of the phone's screen. |

`workbench/loader_test.c` runs the parts that are plain C (`base.c`, `devicetree.c`, `identity_given.c`, `nvram.c`,
`payload.c`, `unit.c`) on the host, and `workbench/loader_window_test.c`, `loader_download_test.c`, `loader_dsu_test.c` and
`loader_own_partition_test.c` the choice of the kernel's memory, the bounds of a download, the finding of the
system image and the one partition a write may reach; the whole loader is compiled without a warning and linked by `make check`
where clang and lld are installed.

Where to look for a change:

- a new board needs none of them: `loader { }` in its board file and `platform { }` in its SoC file;
- something the kernel is to be told of the machine: `src/platform.h` for the value, `src/run.c` where the
  device tree and the boot arguments are made, `tools/boards.py` for the key;
- a new command over USB: `src/commands.c`;
- how the kernel's memory is chosen: `src/window.c`.

## How it knows the board

The UEFI reports a framebuffer; the loader compares its base with `fb-base` of each board and takes the
one that matches. A display that matches none is QEMU's. The board's name then goes to the kernel as
`/chosen/darwin-board`, where the kernel finds its own row (`drivers/board/board.c`).

The storage controller the loader and the kernel may use directly (`ufs_native=`) is where
`ufs` of `platform { }` says; without that key it is not touched.

So a new device needs no code here: its `loader { }` section and its SoC's `platform { }` section, then
`build.sh`. [Documentation/porting.md](../../../Documentation/porting.md) says where each value comes from.

The loader knows the boards whose packages were present when it was built. The repository describes
no phone: `tools/device.py add NAME` brings a phone's package in from the `devices` branch. Built with
none, the loader knows only the emulator's board.

No phone is named in the loader's code, and no phone's numbers are in it: the partition a write may
reach is the board file's `storage { }` as well (below). What differs between boards beyond the framebuffer is in `loader { }`
as well: `uefi-charger = true` says the firmware has Qualcomm's charger protocols, and the loader then
reads the battery through them.

## Where it runs

Under a UEFI started with `fastboot boot`: [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
on the phones (the `hakios-uefi` repository has the two changes the UEFI needs, and a phone's device repository its own
port), stock firmware under QEMU.

## What it writes to the phone's storage

On a phone as it comes: nothing. The loader has three places where it writes, and each exists only
if you made it:

| Where | When | The code |
| --- | --- | --- |
| A partition named `logdump` | After a run, its log and the kernel's, so that a run that ends in a reset leaves something. A phone without such a partition keeps the log in RAM only. | `src/logstore.c` |
| The Darwin system image stored as an Android DSU image (`system_gsi`) | Only on `fastboot oem dsu patch OFFSET` followed by a download: into the image's own extents, read back. | `src/dsu_write.c` |
| The port's own partition `darwin` | Only for a kernel started with `ufs_write=1`, only past what the build wrote there, and only if the partition's GPT entry is in every field the one the board file's `storage { }` gives. A board without `storage { }` has no such partition. | `src/ufs_service.c`, `src/own_partition.c` |

Nothing else calls the firmware's `write_blocks`, and `make check` fails if a fourth place appears
without a row here. No partition table is touched, nothing is erased, and no tool in this repository
flashes anything.

Renoir is currently started by a resident USB loader from the team's working tree, which is not in this
repository; it passes the same board name.

## USB diagnostics in RAM

Set `LOADER_OUT` and `LOADER_HEADERS` to per-build directories and
`LOADER_IDENTITY` to a placeholder header to leave the checkout's default
identity and board table unchanged. Create the output directory first.

A bring-up build can define `LOADER_RAM_ONLY` in `LOADER_CFLAGS`. Supply
`RAM_PLATFORM` (the generated platform symbol), `RAM_WIDTH`, `RAM_HEIGHT`,
`RAM_STRIDE` (bytes per row) and `RAM_SELECTION` (a single identifier for
`fastboot getvar selection`). The loader checks the board and geometry before
`oem run`. A shared framebuffer cannot verify a retail model or a panel.

By default in this mode a host stages the kernel and its inline root over USB. The
loader keeps logs in memory, declines storage service requests and skips
one-shot boot. The host can fetch a log or screenshot, stop a run and
request the bootloader after the kernel returns. These restrictions apply
to the loader alone. Use an image you trust.

`RAM_STORAGE_PARTITION` selects a single read-only partition via UEFI
Block I/O. It excludes raw units, controller handoff, DSU and USB storage
commands. `RAM_STORAGE_DATA` additionally requires the matching private
`storage` board node, a writable logical partition handle, a valid
`HKSPLIT1` layout record and two distinct APFS containers. Only the
verified Data window accepts kernel writes. A bundled kernel and inline
bootstrap can start on this build without a host. See the
[Gram storage guide](../../../device/xiaomi/gram/storage.md).

A dedicated RAM loader built with `RAM_RADIO_STAGE` and
`RAM_RADIO_SECONDS` accepts one separate APFS root for the selected
timed radio run. Use `oem ramdisk` before uploading the image, then
upload the matching kernel. The loader checks the APFS header and size
(up to 128 MiB), the stage, return time, `rd=md0`, `ufs=0` and the DMA
allocation. It rejects append, patch, alternate root addresses and a
combined GPU run. These checks cannot authenticate an image. Use only
your own trusted build. After return, `oem ramdisk none` clears the
resident root and a reboot is required before another radio run.
See the [Gram product](../../../device/xiaomi/gram/README.md) for the
separate host staging command and handling of private files.
