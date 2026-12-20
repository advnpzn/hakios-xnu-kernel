/* Standalone PID 1 for an original restore tree on UFS. The local boot
 * volume holds only the mount points, directory list and file checks.
 * No network or desktop services are involved. */
#include "init.h"
#ifdef CONSOLE_DISK_DARWIN
#define SYS_chdir 12
#define SYS_unlink 10
#define SYS_rename 128
#define SYS_symlink 57
#define SYS_readlink 58
#define SYS_execve 59
#define SYS_dup2 90
#define SYS_fchown 123
#define SYS_fchmod 124
#define SYS_mkdir 136
#define SYS_sync 36
#define SYS_unmount 159
#define SYS_mount 167
#define O_NOFOLLOW 0x100
#define O_DIRECTORY 0x100000
#define O_CREAT 0x200
#define O_EXCL 0x800
#define MNT_RDONLY 1
#define EEXIST 17
#define DEVICE "/dev/ufs_darwin"
#define VIRT_DISK "/dev/rvblk0"
#define VAR "/private/var"
#define PREBOOT "/private/preboot"
#define LAUNCHD "/sbin/launchd"
#define CORE "/System/Library/CoreServices/"
#define CACHE "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e"
#ifdef CONSOLE_DISK_METAL
#define METAL_BUNDLE "/System/Library/Extensions/HakiosMetal.bundle"
#define ARCTURUS PREBOOT "/lib/ArcturusEngine.bundle"
#endif

void storage_boot(void);

static int
ok(const char *step, long rc)
{
	if (rc >= 0) return 1;
	say_failed("storage", step, rc);
	return 0;
}

static int
mount_volume(const char *path, const char *device, int flags)
{
	if (!ok(path, syscall6(SYS_mount, (long)"apfs", (long)path, flags, (long)device, 0, 0)))
		return 0;
	say("storage: mounted ");
	say(device);
	say(" on ");
	say(path);
	say(flags == MNT_RDONLY ? " read only\n" : " read-write\n");
	return 1;
}

static int
set(const char *key, const char *value)
{
	return ok(key, syscall6(SYS_sysctlbyname, (long)key, (long)length(key), 0, 0, (long)value, (long)length(value)));
}

/* Metadata made by storage.py. Each file has a fixed maximum size. */
static long
load(const char *name, void *buf, size_t capacity)
{
	long fd = syscall6(SYS_open, (long)name, O_NOFOLLOW, 0, 0, 0, 0);
	long n = 0;
	char byte;

	if (!ok(name, fd)) return -1;
	while ((size_t)n < capacity) {
		long got = syscall6(SYS_read, fd, (long)buf + n, (long)capacity - n, 0, 0, 0);
		if (got <= 0) {
			if (got < 0) n = -1;
			break;
		}
		n += got;
	}
	if (syscall6(SYS_read, fd, (long)&byte, 1, 0, 0, 0) != 0) n = -1;
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return n;
}

/* Check every link used to reach the two standalone OS libraries.
 * Only these two public paths are allowed to resolve a final symlink.
 * check_files still checks the bytes reached through each public name. */
static int
expected_link(const char *path, const char *expected)
{
	char target[128];
	long n = syscall6(SYS_readlink, (long)path, (long)target, sizeof(target), 0, 0, 0);
	if (n < 0 || (size_t)n != length(expected) || !bytes_same(target, expected, (size_t)n)) {
		say_failed("storage: unexpected link", path, n < 0 ? n : -22);
		return 0;
	}
	return 1;
}

static int
system_layout(void)
{
	if (!expected_link("/System/Volumes/Preboot", "../../private/preboot") ||
	    !expected_link("/System/Volumes/Data", "../../private/var") ||
	    !expected_link("/System/Cryptexes/OS", "../../private/preboot/Cryptexes/OS") ||
	    !expected_link("/System/Cryptexes/App", "../../private/preboot/Cryptexes/App") ||
	    !expected_link("/usr/lib/libobjc-trampolines.dylib", "/System/Cryptexes/OS/usr/lib/libobjc-trampolines.dylib") ||
	    !expected_link("/usr/lib/libffi-trampolines.dylib", "/System/Cryptexes/OS/usr/lib/libffi-trampolines.dylib")) {
		return 0;
	}
	say("storage: System volume and cryptex links matched\n");
	return 1;
}

/* Verify the files as served by the phone's APFS reader, including
 * transparent decompression. CRC here checks transport only. */
static int
check_files(void)
{
	struct check { uint32_t bytes, crc; };
	static const char *const paths[] = {
		LAUNCHD, "/usr/lib/dyld", CORE "SpringBoard.app/SpringBoard",
		PREBOOT "/Cryptexes/OS" CACHE, "/usr/lib/libobjc-trampolines.dylib",
		"/usr/lib/libffi-trampolines.dylib", CORE "SystemVersion.plist",
#ifdef CONSOLE_DISK_METAL
		METAL_BUNDLE "/ArcturusEngine", METAL_BUNDLE "/Info.plist",
		"/System/Library/Frameworks/QuartzCore.framework/default.metallib",
#endif
	};
	struct check checks[sizeof(paths) / sizeof(paths[0])];
	static uint8_t buf[16384];
	if (load(PREBOOT "/etc/stock-files", checks, sizeof(checks)) != sizeof(checks)) return 0;
	for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
		int flags = same(paths[i], "/usr/lib/libobjc-trampolines.dylib") ||
		    same(paths[i], "/usr/lib/libffi-trampolines.dylib") ? 0 : O_NOFOLLOW;
		long fd = syscall6(SYS_open, (long)paths[i], flags, 0, 0, 0, 0);
		uint32_t sum = ~0U, bytes = 0;
		if (!ok(paths[i], fd)) return 0;
		long got;
		while ((got = syscall6(SYS_read, fd, (long)buf, sizeof(buf), 0, 0, 0)) > 0) {
			if ((uint64_t)bytes + got > checks[i].bytes) break;
			bytes += (uint32_t)got;
			for (long j = 0; j < got; ++j) {
				sum ^= buf[j];
				for (int b = 0; b < 8; b++) sum = (sum >> 1) ^ (0xedb88320U & (0U - (sum & 1)));
			}
		}
		syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
		if (got != 0 || bytes != checks[i].bytes || ~sum != checks[i].crc) {
			say_failed("storage", paths[i], got < 0 ? got : -5);
			return 0;
		}
		say("storage: source size and CRC matched ");
		say(paths[i]);
		say("\n");
	}
	return 1;
}

static char *
field(char **cursor, char end)
{
	char *start = *cursor, *p = start;
	while (*p && *p != end) p++;
	if (!*p) return NULL;
	*p = 0;
	*cursor = p + 1;
	return start;
}

static unsigned
number(const char *p, unsigned base)
{
	unsigned n = 0;
	for (; *p; p++) n = n * base + (unsigned)(*p - '0');
	return n;
}

static char metadata[16385];

/* A second name on the same read-only volume, before /private/var is
 * covered. As in init/init.c this keeps staged apps available. */
static int
applications(void)
{
	static const char to[] = "/flash/Applications/", from[] = "=/flash/private/var/staged_system_apps/";
	long n = load("/etc/stock-apps", metadata, sizeof(metadata) - 1);
	unsigned count = 0;
	if (n < 0) return 0;
	metadata[n] = 0;
	char *p = metadata;
	while (*p) {
		char *name = field(&p, '\n'), alias[512];
		if (!name || length(name) < 5 || length(name) >= 200 || !same(name + length(name) - 4, ".app")) return 0;
		for (const char *s = name; *s; ++s) if (*s == '/' || *s == '=') return 0;
		size_t len = length(name), pos = sizeof(to) - 1;
		copy_bytes(alias, to, pos);
		copy_bytes(alias + pos, name, len);
		pos += len;
		copy_bytes(alias + pos, from, sizeof(from) - 1);
		copy_bytes(alias + pos + sizeof(from) - 1, name, len + 1);
		if (!set("kern.apfs_synthetic", alias)) return 0;
		count++;
	}
	say("storage: staged applications ");
	say_number(count);
	say("\n");
	return 1;
}

/* Older Linux restore exports retained the extraction prefix on 190
 * absolute links. The System mount is immutable. Recreate only the
 * missing directory chain and alias its System child for this mount.
 * Both independent probes must agree. Never log the host pathname. */
#include "storage_links.h"

/* The owner supplied this restore's var.skel. Create missing directories
 * and links only. Never truncate a user file or reformat a volume. */
static int
populate_data(void)
{
	long n = load(PREBOOT "/etc/var.skel", metadata, sizeof(metadata) - 1);
	if (n <= 0) return 0;
	metadata[n] = 0;
	char *p = metadata;
	unsigned dirs = 0, links = 0;
	while (*p) {
		char *line = field(&p, '\n');
		if (!line) return 0;
		char *kind = field(&line, '\t'), *value = field(&line, '\t');
		if (!kind || !value) return 0;
		int dir = same(kind, "d");
		char *uid = dir ? field(&line, '\t') : NULL, *gid = dir ? field(&line, '\t') : NULL;
		if (length(line) <= sizeof(VAR) || !bytes_same(line, VAR "/", sizeof(VAR))) return 0;
		if (dir && uid && gid) {
			unsigned mode = number(value, 8);
			long rc = syscall6(SYS_mkdir, (long)line, mode, 0, 0, 0, 0);
			if (rc < 0 && rc != -EEXIST) return ok(line, rc);
			long fd = syscall6(SYS_open, (long)line, O_DIRECTORY | O_NOFOLLOW, 0, 0, 0, 0);
			if (!ok(line, fd)) return 0;
			int done = rc == -EEXIST ||
			    (ok("directory owner", syscall6(SYS_fchown, fd, number(uid, 10), number(gid, 10), 0, 0, 0)) &&
			    ok("directory mode", syscall6(SYS_fchmod, fd, mode, 0, 0, 0, 0)));
			syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
			if (!done) return 0;
			if (same(line, VAR "/mobile/Library/CoreDuet") ||
			    same(line, VAR "/mobile/Library/CoreDuet/Knowledge")) {
				say(rc == -EEXIST ? "storage: existing " : "storage: created ");
				say(line);
				say("\n");
			}
			dirs++;
		} else if (same(kind, "l")) {
			if (same(line, VAR "/db/timezone/zoneinfo") && same(value, "/usr/share/zoneinfo"))
				value = "/usr/share/zoneinfo.default";
			long rc = syscall6(SYS_symlink, (long)value, (long)line, 0, 0, 0, 0);
			if (rc != -EEXIST && !ok(line, rc)) return 0;
			links++;
		} else return 0;
	}
	syscall6(SYS_sync, 0, 0, 0, 0, 0, 0);
	say("storage: Data template directories ");
	say_number(dirs);
	say(", links ");
	say_number(links);
	say("\n");
	return 1;
}


/* Runtime state an iPhone's restore leaves in /private/var; the unpacked
 * IPSW does not carry it. Create only files that are not there yet. */
static int
ensure_dir(const char *path, unsigned mode, unsigned uid, unsigned gid)
{
	long rc = syscall6(SYS_mkdir, (long)path, mode, 0, 0, 0, 0);

	if (rc == -EEXIST) {
		return 1;
	}
	if (rc < 0) {
		return ok(path, rc);
	}
	/* Newly made by this boot: set the owner and mode even under a restrictive umask. */
	long fd = syscall6(SYS_open, (long)path, O_DIRECTORY | O_NOFOLLOW, 0, 0, 0, 0);
	if (!ok(path, fd)) {
		return 0;
	}
	int done = ok("directory owner", syscall6(SYS_fchown, fd, uid, gid, 0, 0, 0)) &&
	    ok("directory mode", syscall6(SYS_fchmod, fd, mode, 0, 0, 0, 0));
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return done;
}

static int
create_var_file(const char *path, const char *text, unsigned mode, unsigned uid, unsigned gid)
{
	long fd = syscall6(SYS_open, (long)path, O_WRONLY | O_CREAT | O_EXCL, mode, 0, 0, 0);
	long len = (long)length(text), wrote;
	int done;

	if (fd == -EEXIST) return 1;
	if (!ok(path, fd)) return 0;
	wrote = syscall6(SYS_write, fd, (long)text, len, 0, 0, 0);
	done = wrote == len &&
	    ok("file owner", syscall6(SYS_fchown, fd, uid, gid, 0, 0, 0)) &&
	    ok("file mode", syscall6(SYS_fchmod, fd, mode, 0, 0, 0, 0));
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return done;
}

static const char persona_plist[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"<key>UsePersonaManifestVersion</key><integer>1</integer>\n"
	"<key>UsePersonaGenerationID</key><integer>1</integer>\n"
	"<key>UserPersonaDictionary</key><dict/>\n"
	"</dict></plist>\n";

static const char migration_plist[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"<key>LastSystemVersion</key><string>24B119</string>\n"
	"<key>DMLastMigrationResults</key><dict>\n"
	"<key>success</key><true/>\n"
	"<key>buildVersion</key><string>24B119</string>\n"
	"</dict></dict></plist>\n";

static const char purplebuddy_plist[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"<key>SetupDone</key><true/>\n"
	"<key>SetupVersion</key><integer>99</integer>\n"
	"<key>SetupFinishedAllSteps</key><true/>\n"
	"<key>SetupState</key><string>SetupUsingAssistant</string>\n"
	"<key>ForceNoBuddy</key><true/>\n"
	"</dict></plist>\n";

static const char springboard_plist[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"<key>BKNoWatchdogs</key><true/>\n"
	"<key>FBLaunchWatchdogScale</key><real>20</real>\n"
	"<key>SBAutoLockTime</key><integer>-1</integer>\n"
#ifndef CONSOLE_GRAM_DISPLAY
	/* Gram supplies live QG telemetry but has no capacity estimator yet.
	 * Leave percentage display at the OS default on a new Data volume. */
	"<key>SBShowBatteryPercentage</key><true/>\n"
#endif
	"</dict></plist>\n";

static const char frontboard_plist[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"<key>FBLaunchWatchdogScale</key><real>20</real>\n"
	"</dict></plist>\n";

static int
seed_var(void)
{

	if (!ensure_dir("/private/var/keybags", 0700, 0, 0) ||
	    !ensure_dir("/private/var/mobile/Library", 0755, 501, 501) ||
	    !ensure_dir("/private/var/mobile/Library/Preferences", 0755, 501, 501) ||
	    !ensure_dir("/private/var/mobile/Library/Preferences/ByHost", 0755, 501, 501) ||
	    !ensure_dir("/private/var/root", 0755, 0, 0) ||
	    !ensure_dir("/private/var/root/Library", 0755, 0, 0) ||
	    !ensure_dir("/private/var/root/Library/Preferences", 0755, 0, 0) ||
	    !ensure_dir("/private/var/root/Library/Preferences/ByHost", 0755, 0, 0) ||
	    !create_var_file("/private/var/keybags/persona.kb", persona_plist, 0600, 0, 0) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist", purplebuddy_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/com.apple.migration.plist", migration_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/com.apple.DataMigration.plist", migration_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/ByHost/com.apple.migration..plist", migration_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/ByHost/com.apple.migration.plist", migration_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/com.apple.springboard.plist", springboard_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/mobile/Library/Preferences/com.apple.frontboard.plist", frontboard_plist, 0644, 501, 501) ||
	    !create_var_file("/private/var/root/Library/Preferences/com.apple.migration.plist", migration_plist, 0644, 0, 0) ||
	    !create_var_file("/private/var/root/Library/Preferences/com.apple.DataMigration.plist", migration_plist, 0644, 0, 0) ||
	    !create_var_file("/private/var/root/Library/Preferences/ByHost/com.apple.migration..plist", migration_plist, 0644, 0, 0) ||
	    !create_var_file("/private/var/root/Library/Preferences/ByHost/com.apple.migration.plist", migration_plist, 0644, 0, 0)) {
		return 0;
	}
	syscall6(SYS_sync, 0, 0, 0, 0, 0, 0);
	say("storage: Data metadata ready, existing preferences preserved\n");
	return 1;
}

#ifdef CONSOLE_DISK_METAL
/* Mount only the single plug-in directory. A synthetic mount point cannot
 * replace an entry on the read-only System volume. */
static int
mount_metal(void)
{
	return set("kern.apfs_synthetic", METAL_BUNDLE) &&
	       ok("bind ArcturusEngine", syscall6(SYS_mount, (long)"bindfs", (long)METAL_BUNDLE,
	           MNT_RDONLY, (long)ARCTURUS, 0, 0));
}

#ifdef CONSOLE_GRAM_DISPLAY
/* Match root26-darwin.sh's display clients. The small read-only image
 * stays mounted at PREBOOT after the System volume takes over. */
static int
gram_display(void)
{
	static const char key[] = "kern.exec_inject";
	static const char display[] =
#ifdef CONSOLE_GRAM_THERMAL
	    PREBOOT "/lib/libhakios-thermal.dylib thermalmonitord;"
#endif
	    PREBOOT "/lib/libhakios-input.dylib backboardd;"
	    PREBOOT "/lib/libhakios-backlight.dylib SpringBoard;"
	    PREBOOT "/lib/libhakios-brightness.dylib SpringBoard backboardd Preferences";
#ifdef CONSOLE_GRAM_THERMAL
	if (!ok("bind local temperature profile", syscall6(SYS_mount, (long)"bindfs",
	    (long)"/System/Library/ThermalMonitor", MNT_RDONLY, (long)PREBOOT "/ThermalMonitor", 0, 0))) return 0;
	say("storage: Gram temperature profile mounted read only\n");
#endif
	if (!ok("display configuration", syscall6(SYS_sysctlbyname, (long)key, sizeof(key) - 1,
	    0, 0, (long)display, sizeof(display)))) return 0;
	say("storage: Gram display mode and brightness clients configured\n");
	say("storage: Gram input client configured for backboardd\n");
	return 1;
}
#endif

/* Firmware, a real offscreen draw and the IOKit service must all succeed.
 * A late GPU must never change Metal discovery after launchd has started. */
static void
enable_metal(void)
{
	static const char name[] = "kern.a618_metal";
	uint64_t state;
	for (unsigned i = 0; i < 200; i++) {
		if (!sysctl_number(name, &state)) break;
		if (state == 1) {
			const int enable = 1;
			if (ok("enable A618", syscall6(SYS_sysctlbyname, (long)name, sizeof(name) - 1,
			    0, 0, (long)&enable, sizeof(enable)))) {
				say("storage: A618 ready, Metal discovery enabled\n");
				return;
			}
			break;
		}
		if (state != 0) {
			say("storage: A618 unavailable, leaving Metal discovery off\n");
			return;
		}
		sleep_us(100000);
	}
	const int cancel = 0;
	ok("cancel late A618", syscall6(SYS_sysctlbyname, (long)name, sizeof(name) - 1,
	    0, 0, (long)&cancel, sizeof(cancel)));
	say("storage: A618 startup not confirmed, leaving Metal discovery off\n");
}
#endif

void
storage_boot(void)
{
	const char *argv[] = { LAUNCHD, NULL };
	const char *env[] = { "PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL };
	/* QEMU uses the same kernel and md0 as the phone, with the three
	 * read-only containers starting at block zero and ephemeral Data.
	 * A real board never falls back to volatile storage on a UFS error. */
	char board[64] = { 0 };
	int virt = sysctl_string("hw.board.name", board, sizeof(board)) && same(board, "qemu-virt");
#ifdef CONSOLE_METAL_PROBE
	if (!virt) {
		say("storage: the Metal test root requires QEMU virt\n");
		return;
	}
#endif
	if (syscall6(SYS_getpid, 0, 0, 0, 0, 0, 0) != 1 ||
	    !mount_volume("/flash", virt ? VIRT_DISK ",c=0" : DEVICE ",c=1", MNT_RDONLY) || !applications() ||
	    !set("kern.hakios_switch_root", "/flash private/preboot") ||
	    !ok("chdir", syscall6(SYS_chdir, (long)"/", 0, 0, 0, 0, 0)) ||
	    !mount_volume(PREBOOT "/Cryptexes/OS", virt ? VIRT_DISK ",c=1" : DEVICE ",c=2", MNT_RDONLY) ||
	    !mount_volume(PREBOOT "/Cryptexes/App", virt ? VIRT_DISK ",c=2" : DEVICE ",c=3", MNT_RDONLY) ||
#ifdef CONSOLE_DISK_XPC
	    !ok("bind signed job caches", syscall6(SYS_mount, (long)"bindfs", (long)"/System/Library/xpc",
	        MNT_RDONLY, (long)PREBOOT "/xpc", 0, 0)) ||
#endif
#ifdef CONSOLE_DISK_METAL
	    !mount_metal() ||
#endif
	    !system_layout() || !check_files() || !(virt ? ok("volatile Data", syscall6(SYS_mount, (long)"ramfs", (long)VAR, 0, 0, 0, 0)) :
	        mount_volume(VAR, DEVICE "_var,rw", 0))) {
		say("storage: firmware preflight stopped\n");
		return;
	}
	if (virt) say("storage: QEMU, read-only virtio disk and volatile Data\n");
	if (populate_data() && (virt || (legacy_system_links() && timezone_links() && seed_var()))) {
#ifdef CONSOLE_GRAM_DISPLAY
		if (virt || !same(board, "gram") || !gram_display()) {
			say("storage: firmware preflight stopped\n");
			return;
		}
#endif
#ifdef CONSOLE_DISK_METAL
		enable_metal();
#endif
		for (long i = 0; i < 3; i++) {
			if (console != i) syscall6(SYS_dup2, console, i, 0, 0, 0, 0);
		}
#ifdef CONSOLE_METAL_HARDWARE
		if (!virt && same(board, "gram")) {
			char *check[] = { "fork", PREBOOT "/sbin/metal_hardware", NULL };
			command_fork(2, check);
		}
#endif
#ifdef CONSOLE_METAL_PROBE
		/* Dyld loads the actual product bundle in one process. The independent
		 * packet interpreter has its own address space and no IOKit service. */
		char *check[] = { "fork", PREBOOT "/sbin/metal_probe", NULL };
		command_fork(2, check);
		check[1] = PREBOOT "/sbin/metal_model";
		command_fork(2, check);
		say("storage: QEMU Metal probes finished\n");
		return;
#endif
		say("storage: executing the restore volume's /sbin/launchd as PID 1\n");
		long rc = syscall6(SYS_execve, (long)LAUNCHD, (long)argv, (long)env, 0, 0, 0);
		say_failed("storage", "exec " LAUNCHD, rc);
	} else {
		say("storage: Data initialization stopped\n");
	}
	ok("unmount Data", syscall6(SYS_unmount, (long)VAR, 0, 0, 0, 0, 0));
}
#endif
