/* Storage bring-up in two different executables. The RAM bootstrap can
 * switch root, but contains none of the on-disk program's write path. */
#include "init.h"

#if defined(CONSOLE_DISK_BOOT) || defined(CONSOLE_DISK_SYSTEM)
#define SYS_mount     167
#define MNT_RDONLY    1
#define SWITCH_ROOT   "kern.hakios_switch_root"
#define INIT          "/sbin/gram-init"

void storage_boot(void);

#ifdef CONSOLE_DISK_BOOT
#define SYS_execve    59

void
storage_boot(void)
{
	static const char marker[] = "HakiOS storage v1\n";
	static const char target[] = "/flash private/preboot";
	const char *argv[] = { INIT, NULL }, *env[] = { "PATH=/sbin:/bin", NULL };
	char data[sizeof(marker)];
	long fd, n;
	long rc = syscall6(SYS_mount, (long)"apfs", (long)"/flash", MNT_RDONLY,
	    (long)"/dev/ufs_darwin", 0, 0);

	if (rc < 0) {
		say_failed("storage", "mount system", rc);
		return;
	}
	fd = syscall6(SYS_open, (long)"/flash/etc/hakios-storage", 0, 0, 0, 0, 0);
	if (fd < 0) {
		say_failed("storage", "open system marker", fd);
		return;
	}
	n = syscall6(SYS_read, fd, (long)data, sizeof(data), 0, 0, 0);
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	if (n != sizeof(marker) - 1 || !bytes_same(marker, data, sizeof(marker) - 1)) {
		say("storage: wrong system marker\n");
		return;
	}
	say("storage: UFS system mounted read only, switching root\n");
	rc = syscall6(SYS_sysctlbyname, (long)SWITCH_ROOT, sizeof(SWITCH_ROOT) - 1, 0, 0,
	    (long)target, sizeof(target) - 1);
	if (rc < 0) {
		say_failed("storage", "switch root", rc);
		return;
	}
	rc = syscall6(SYS_execve, (long)INIT, (long)argv, (long)env, 0, 0, 0);
	say_failed("storage", "exec " INIT, rc);
}
#else
#define SYS_fsync     95
#define SYS_rename    128
#define SYS_unmount   159
#define O_NOFOLLOW    0x100
#define O_CREAT       0x200
#define O_EXCL        0x800
#define DATA          "/private/var"
#define DEVICE        "/dev/ufs_darwin_var,rw"
#define RECORD        DATA "/.hakios-storage-check"
#define NEXT          RECORD ".next"
#define WORDS_PER_IO  1024
#define COUNT         16

/* 64 KiB. Verify every word, including the generation and block number.
 * A malformed existing file is never replaced. */
static uint32_t io[WORDS_PER_IO];

static uint32_t
pattern(uint32_t generation, unsigned block, unsigned word)
{
	if (word == 0) return generation;
	return (generation * 0x735941U) ^ ((block << 16) + word) ^ 0x484b5354U;
}

static long
read_record(uint32_t *generation)
{
	long fd = syscall6(SYS_open, (long)RECORD, O_NOFOLLOW, 0, 0, 0, 0);
	long rc = 0;

	*generation = 0;
	if (fd == -2) return 0; /* ENOENT on a fresh volume */
	if (fd < 0) return fd;
	for (unsigned b = 0; b < COUNT; b++) {
		long n = syscall6(SYS_read, fd, (long)io, sizeof(io), 0, 0, 0);
		if (n != sizeof(io)) {
			rc = n < 0 ? n : -5;
			break;
		}
		if (b == 0) *generation = io[0];
		for (unsigned i = 0; i < WORDS_PER_IO; i++) {
			if (!*generation || io[i] != pattern(*generation, b, i)) {
				rc = -5;
				break;
			}
		}
		if (rc) break;
	}
	if (!rc && syscall6(SYS_read, fd, (long)io, 1, 0, 0, 0) != 0) rc = -5;
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return rc;
}

static long
save_record(uint32_t generation)
{
	long fd = syscall6(SYS_open, (long)NEXT, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600, 0, 0, 0);
	long rc = 0;

	if (fd < 0) return fd;
	for (unsigned b = 0; b < COUNT; b++) {
		for (unsigned i = 0; i < WORDS_PER_IO; i++) io[i] = pattern(generation, b, i);
		long n = syscall6(SYS_write, fd, (long)io, sizeof(io), 0, 0, 0);
		if (n != sizeof(io)) {
			rc = n < 0 ? n : -5;
			break;
		}
	}
	if (!rc) rc = syscall6(SYS_fsync, fd, 0, 0, 0, 0, 0);
	long closed = syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	if (rc < 0 || closed < 0) return rc < 0 ? rc : closed;
	return syscall6(SYS_rename, (long)NEXT, (long)RECORD, 0, 0, 0, 0);
}

static long
mount_data(void)
{
	return syscall6(SYS_mount, (long)"apfs", (long)DATA, 0, (long)DEVICE, 0, 0);
}

static long
unmount_data(void)
{
	return syscall6(SYS_unmount, (long)DATA, 0, 0, 0, 0, 0);
}

void
storage_boot(void)
{
	char switched[8];
	uint32_t old, check;
	long rc;

	if (syscall6(SYS_getpid, 0, 0, 0, 0, 0, 0) != 1 ||
	    !sysctl_string(SWITCH_ROOT, switched, sizeof(switched)) || !same(switched, "1")) {
		say("storage: missing system root switch\n");
		return;
	}
	say("storage: UFS root confirmed, running " INIT " as pid 1\n");
	rc = mount_data();
	if (rc < 0) {
		say_failed("storage", "mount Data", rc);
		return;
	}
	say("storage: APFS Data mounted read-write on " DATA "\n");
	rc = read_record(&old);
	if (rc < 0 || old == UINT32_MAX) {
		say_failed("storage", "previous record", rc < 0 ? rc : -22);
		unmount_data();
		return;
	}
	say("storage: verified previous generation ");
	say_number(old);
	say("\n");
	rc = save_record(old + 1);
	if (rc < 0) {
		say_failed("storage", "save record", rc);
		unmount_data();
		return;
	}
	if ((rc = unmount_data()) < 0 || (rc = mount_data()) < 0) {
		say_failed("storage", "remount Data", rc);
		return;
	}
	rc = read_record(&check);
	long final = unmount_data();
	if (rc < 0 || check != old + 1 || final < 0) {
		say_failed("storage", "readback or unmount", rc < 0 ? rc : final < 0 ? final : -5);
		return;
	}
	say("storage: verified 65536 bytes after remount, generation ");
	say_number(check);
	say(", Data unmounted\n");
}
#endif
#endif
