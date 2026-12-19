# Gram storage boots

This is the Huaxing FT8756 POCO M2 Pro (M2003J6CI) only. Use the matching
[device package](https://github.com/advnpzn/hakios-xnu-kernel/tree/devices/gram)
and [local UEFI build](README.md#install-the-board-description). Boot the
`storage` stage with the public package first and verify the selection,
partition geometry, display, temperatures and return to the OEM bootloader.
It opens only `/dev/ufs_userdata` read-only and reports known file paths.
It can report an unrecognized filesystem on an Android installation.

## Layout

The OEM GPT keeps the name `userdata`. A local package specifies its
partition type, unique GUID and inclusive LBA range from both GPT copies.
Only this partition is exported by the loader. In a disk build the loader
offers it to the existing HakiOS driver as `darwin` after checking the
partition handle, unit, block size, GUIDs, size and layout record.

| Region of userdata | Contents | Running system |
| --- | --- | --- |
| Block 0 | Small recovery APFS with `/sbin/gram-init` | Read-only, container 0 |
| After recovery | System, OS and App APFS, consecutively | Read-only, containers 1, 2 and 3 |
| Block 3145727 | `HKSPLIT1` layout record | Read-only |
| Block 3145728 through the last block | APFS Data | Read-write `/dev/ufs_darwin_var` |

All offsets count 4096-byte blocks relative to the partition. The first
12 GiB include all the read-only regions. This follows the data offset in
`drivers/board/ufs.c`. The reference 64 GB phone has 8,682,963 Data blocks
(33.12 GiB). The loader checks the recovery and Data superblocks, object
checksums, UUIDs and lengths before exposing a write window. The kernel
checks the offered bounds against its own board table. UEFI writes flush
to the medium and are read back. The native controller path stays off.
The checks detect layout and transfer errors. They do not authenticate
a kernel or protect the phone from an untrusted boot image.

## Why the console reports 4063 MiB on a 6 GiB phone

The original live device tree on the reference phone describes three
ranges totalling 6092 MiB in the 6 GiB span from `0x80000000` up to
`0x200000000`. The gap is 52 MiB. The UEFI log before staging reported
5552 MiB of conventional memory across several free ranges. A 1 MiB
boot-services allocation immediately below `0x100000000` separates the
two largest ranges. The loader keeps UEFI alive for USB and UFS.

[choose_window](../../../arch/arm64/boot/src/window.c) selects one free
range and aligns both ends to 32 MiB. The largest range was
`[0x100000000, 0x1ff27d000)`, giving a 4064 MiB window after alignment.
[The XNU handoff](../../../arch/arm64/boot/src/run.c) reserves 1 MiB at
the end for panic logs. The console prints `hw.memsize` shifted by 20,
so the line labelled `4063 MB` describes the kernel allocation. The
loader's 7.75 GiB upper bound was never reached. Changing that limit or
reporting the nominal RAM size would not make the gaps safe to use.

## Enroll this phone

Use private copies of the first six and last five 4096-byte blocks of the
phone's UFS LUN 0 from the same backup. Verify the physical device, LUN and
sector size before collecting them. The parser expects Gram's protective
MBR, both headers and both entry tables. It checks checksums, ranges,
partition overlap and duplicate identities. It never opens a USB device.

Keep one visible Gram package at a time. If `make device DEVICE=gram`
installed `gram/` inside the checkout, move that package to a separate
local device directory before selecting the private one. Run from the
kernel tree and substitute the local paths.

```sh
umask 077
GRAM=device/xiaomi/gram
PRIVATE=/path/to/private-gram
PUBLIC=/path/to/public-devices/gram
python3 "$GRAM/storage.py" --package "$PUBLIC" \
    --front "$PRIVATE/sda-front.gpt" --rear "$PRIVATE/sda-rear.gpt" \
    --out "$PRIVATE/devices"
export HAKIOS_DEVICES="$PRIVATE/devices"
make bootimage DEVICE=gram GRAM_STAGE=disk
DISK=out/target/product/gram/disk/boot
(cd "$DISK" && sha256sum -c SHA256SUMS)
```

The generated `devices/gram` directory must be new. Use the public
package again for non-disk stages. Keep the generated DTS, headers, loaders, payloads,
APFS files, device logs and boot images off public branches. Disk stages
are local-only and refuse ZIP packaging.

## First install on a disposable device

**Installing the initialization image replaces the entire userdata
filesystem.** Back up anything needed for recovery first, including the
OEM boot and recovery images and GPTs. Never install this image over
Data you intend to keep. There is no need to resize the GPT, erase
metadata or write modem or calibration partitions.

The host needs Linux sparse-file support, `mkapfs` and `apfsck` from
apfsprogs. The scripts below prepare files locally. `volumes.py` checks
each input, creates the Android sparse stream and compares it with the
source extents before publishing the output file.

```sh
python3 "$GRAM/volumes.py" --product "$DISK" --out "$PRIVATE/init.sparse" init
```

With exactly the intended unlocked device in OEM fastboot, check the
serial, product, sector size, both GPT copies and userdata size against
the enrollment. The GPT checks in the HakiOS loader run **after** OEM
fastboot has written an image. They cannot protect an OEM flash to the
wrong phone. Use the serial of that phone for `SERIAL`.

```sh
fastboot -s "$SERIAL" getvar product
fastboot -s "$SERIAL" getvar partition-size:userdata
# Destructive first install only
fastboot -s "$SERIAL" flash userdata "$PRIVATE/init.sparse"
fastboot -s "$SERIAL" boot "$DISK/storage.img"
```

`storage.img` bundles UEFI, the loader, XNU and a small md0 bootstrap.
It starts on its own. `boot.img` is the staged alternative described in
the product README. An OEM `fastboot boot` still loads the boot image
from the host for this run. A permanent boot installation additionally
requires an independently verified boot image and recovery path.

The `disk` stage switches from md0 to container 0, executes
`/sbin/gram-init` as PID 1 from UFS and mounts Data on `/private/var`.
It verifies a 64 KiB record from the previous boot, writes the next
generation under a temporary name, calls fsync, renames it and compares
every word after remount. Data is unmounted before the timed return.
The test refuses malformed records and unexpected temporary files.

```sh
fastboot -s xnuloader getvar selection
fastboot -s xnuloader getvar result
# After the kernel returns
fastboot -s xnuloader oem log
fastboot -s xnuloader get_staged "$PRIVATE/disk.log"
fastboot -s xnuloader reboot bootloader
```

Check for a successful root switch, a UFS PID 1, the previous and new
generations, nonzero writes and zero refusals. Boot the same image
again without flashing. The reported previous generation must now be
the one written in the first run.

## Original restore files

The `darwin` and `darwin_metal` stages use a locally unpacked
iPhone12,1 27.2 (24B119) restore tree. It uses the source `DeviceTree.bin`,
`BuildManifest.plist`, `var.skel`, `rootfs/`, `cryptex/os/` and `cryptex/app/`.
It does not change Apple executables, shared caches or system services.
Lossless filesystem compression keeps all three volumes within the
read-only area on the reference phone.

Keep `iPhone12,1_27.2_24B119_Restore.ipsw` in `$DARWIN_FW`. The builder
reads its manifest and static trust cache and checks the cache's SHA-384
digest against the 24B119 pin. It verifies each page of `launchd.plist`
and `extensions.plist` against the corresponding CodeDirectory. Use the
original `rootfs/System/Library/xpc/` directory. For an already installed
System with an edited job list, supply an intact copy of that directory at
`$DARWIN_FW/signed-xpc/`. Both lists, both detached signatures and
`foreground_user_endpoints.plist` must come from this restore.

The private bootstrap binds this directory read-only over `/System/Library/xpc`.
Apple's loader checks the signature and queries the static cache through
`AppleMobileFileIntegrity`. Only the two verified CDHashes are compiled
into this kernel. Other builds clear that generated header. This provides
job-cache verification only. The port still uses HakiOS's development
MAC policy for executables.

```sh
export DARWIN_FW=/path/to/ios27
python3 "$GRAM/volumes.py" --out "$PRIVATE/firmware" pack --source "$DARWIN_FW"
python3 "$GRAM/volumes.py" --out "$PRIVATE/firmware" verify --source "$DARWIN_FW"
make bootimage DEVICE=gram GRAM_STAGE=darwin
DARWIN=out/target/product/gram/darwin/boot
(cd "$DARWIN" && sha256sum -c SHA256SUMS)
```

The `pack` command reads the restore tree without changing its contents.
It uses the repository's APFS writer with bounded compression workers
and runs `apfsck` on each result. Keep enough disk space for the images,
temporary compression data and the final sparse stream.

Some 24B119 extractors prepend the host path to `rootfs` to absolute
links, including the wallpaper extension under `/System/Library/LocationBundles`.
Like `darwin/tools/mkimage26.py`, the Gram builder removes that prefix
in memory. If links still name a previous extraction directory, use the
original location or extract again. The System link `/usr/share/zoneinfo`
must lead to `/var/db/timezone/zoneinfo`. Data must in turn point to the
shipped `/usr/share/zoneinfo.default` or an installed time zone database.
Repacking System leaves existing Data links unchanged.

The `verify` command uses `apfs-tool` to check the packed wallpaper and
time zone links along with the volume role, libraries and restore files.
Older System images with host paths or a broken relative time zone link
need a new System image to pass this check. A boot image rebuild alone
does not change the contents of the System container.

Use three distinct APFS filenames and the same enrolled `disk` product
used for initialization. The first container must remain identical and
in place. The update skips it, all space after App, the layout record
and Data. Back up Data before relying on an OEM bootloader to preserve
the skipped parts of an Android sparse stream.

```sh
python3 "$GRAM/volumes.py" --product "$DISK" --out "$PRIVATE/restore.sparse" update \
    --system "$PRIVATE/firmware/System.apfs" --os "$PRIVATE/firmware/OS.apfs" \
    --app "$PRIVATE/firmware/App.apfs"
# Only after matching this phone to the initialized disk product
fastboot -s "$SERIAL" -S 256M flash userdata "$PRIVATE/restore.sparse"
fastboot -s "$SERIAL" boot "$DARWIN/storage.img"
```

For an already provisioned phone, rebuild only the boot image after a
kernel or bootstrap change. The Metal stage also requires the local
[Adreno firmware](README.md#adreno-618), the iOS SDK and the A618 Mesa
compiler build dependencies.

```sh
make bootimage DEVICE=gram GRAM_STAGE=darwin_metal
DARWIN=out/target/product/gram/darwin_metal/boot
(cd "$DARWIN" && sha256sum -c SHA256SUMS)
fastboot -s "$SERIAL" boot "$DARWIN/storage.img"
```

After switching to System, the bootstrap mounts the OS and App cryptexes
under `/private/preboot/Cryptexes`. It compares the sizes and CRCs of
`launchd`, `dyld`, SpringBoard, the main shared cache header file,
both trampoline libraries and `SystemVersion.plist` with the source. The
Metal build also checks the plug-in executable, Info.plist and QuartzCore
shader library. It mounts Data, creates missing directories and links
from `var.skel` and requests exec of the original
`/sbin/launchd`. Both stages default to `systrace=0` and a 360-second limit.
For first boot or supervised manual return on Metal, see the
[Gram product options](README.md#adreno-618).
The exec request alone cannot establish a working launchd, SpringBoard
or graphics path. Look for process activity and a visible UI on the panel.
See the [observations for the tested revision](README.md#boot-from-ufs-on-2026-12-19)
before using this mode. Keep the known-good recovery boot image available.
