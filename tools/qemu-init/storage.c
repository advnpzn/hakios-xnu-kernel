/* The storage stage opens only the system volume and fixed, public paths.
 * Distinguish the console's own PID 1 from a Darwin system on the phone. */
#include "init.h"
#ifdef CONSOLE_STORAGE
#define STRING_(s) #s
#define STRING(s) STRING_(s)
#define SYS_mount 167
#define MNT_RDONLY 1
#define STORAGE_DEVICE "/dev/ufs_" STRING(CONSOLE_STORAGE)

void storage_status(void);

static int
present(const char *path, const char *start)
{
	char head[64];
	long fd = syscall6(SYS_open, (long)path, 0, 0, 0, 0, 0);
	if (fd < 0) return 0;
	long got = syscall6(SYS_read, fd, (long)head, sizeof(head), 0, 0, 0);
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return got >= (long)length(start) && bytes_same(head, start, length(start));
}

void
storage_status(void)
{
	long rc = syscall6(SYS_mount, (long)"apfs", (long)"/mnt", MNT_RDONLY, (long)STORAGE_DEVICE, 0, 0);
	if (rc < 0) {
		say("storage: mount failed, errno ");
		say_number((uint64_t)-rc);
		say("\n");
		return;
	}
	say("storage: " STORAGE_DEVICE " APFS mounted read only\n");
	if (present("/mnt/GRAM.TXT", "Gram open XNU data volume v1\n"))
		say("storage: original development volume marker verified\n");
	if (present("/mnt/etc/hakios-storage", "HakiOS storage v1\n") &&
	    present("/mnt/sbin/gram-init", "\xcf\xfa\xed\xfe")) {
		say("storage: recovery APFS identified\n");
		rc = syscall6(SYS_mount, (long)"apfs", (long)"/flash", MNT_RDONLY,
		    (long)STORAGE_DEVICE ",c=1", 0, 0);
		if (rc < 0) {
			say_failed("storage", "mount additional System container", rc);
			return;
		}
		say(present("/flash/sbin/launchd", "\xcf\xfa\xed\xfe") ?
		    "storage: System launchd present\n" : "storage: no System launchd\n");
		say(present("/flash/System/Library/CoreServices/SpringBoard.app/SpringBoard", "\xcf\xfa\xed\xfe") ?
		    "storage: SpringBoard executable present\n" : "storage: no SpringBoard executable\n");
		return;
	}
	say(present("/mnt/sbin/launchd", "\xcf\xfa\xed\xfe") ?
	    "storage: system entry present\n" : "storage: no system entry\n");
	say(present("/mnt/sbin/launchd.darwin", "\xcf\xfa\xed\xfe") ?
	    "storage: Darwin launchd present\n" : "storage: no Darwin launchd\n");
	say(present("/mnt/System/Library/CoreServices/SpringBoard.app/SpringBoard", "\xcf\xfa\xed\xfe") ?
	    "storage: SpringBoard executable present\n" : "storage: no SpringBoard executable\n");
}
#endif
