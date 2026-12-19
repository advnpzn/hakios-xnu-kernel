/* Recognize the pair of legacy targets without embedding a host directory.
 * Success shortens first in place. Its original suffix is longer than the
 * "/System=/System" alias subsequently appended by the caller. */
static int
restore_prefix(char *first, const char *second)
{
	static const char a[] = "/System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex";
	static const char b[] = "/System/Library/Frameworks/CoreTelephony.framework";
	static const char root[] = "/rootfs";
	size_t n = length(first), m = length(second);
	if (n <= sizeof(a) || m <= sizeof(b)) return 0;
	size_t end = n - (sizeof(a) - 1);
	if (end < 14 || end != m - (sizeof(b) - 1) || !bytes_same(first, second, end) ||
	    !same(first + end, a) || !same(second + end, b) ||
	    !bytes_same(first + end - (sizeof(root) - 1), root, sizeof(root) - 1) ||
	    !bytes_same(first, "/home/", 6)) return 0;
	unsigned parts = 0, size = 0;
	for (size_t i = 1; i <= end; ++i) {
		char c = first[i];
		if (c == '/') {
			if (!size || size > 95 || ++parts > 16 || first[i - size] == '.') return 0;
			size = 0;
		} else {
			if (!(('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') ||
			    ('0' <= c && c <= '9') || c == '_' || c == '-' || c == '.')) return 0;
			++size;
		}
	}
	first[end] = 0;
	return 1;
}

static int
open_probe(const char *path, int flags)
{
	long fd = syscall6(SYS_open, (long)path, flags, 0, 0, 0, 0);
	if (fd < 0) return 0;
	syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
	return 1;
}

static int
legacy_system_links(void)
{
	const char *a = "/System/Library/LocationBundles/MercuryPosterExtension.appex";
	const char *b = "/System/Library/LocationBundles/CoreTelephony.framework";
	char first[512], second[512];
	long n = syscall6(SYS_readlink, (long)a, (long)first, sizeof(first), 0, 0, 0);
	long m = syscall6(SYS_readlink, (long)b, (long)second, sizeof(second), 0, 0, 0);
	if (n <= 0 || n >= (long)sizeof(first) || m <= 0 || m >= (long)sizeof(second)) return 1;
	first[n] = second[m] = 0;
	if (!restore_prefix(first, second)) return 1;
	for (unsigned i = 1; ; ++i) {
		if (first[i] && first[i] != '/') continue;
		char c = first[i];
		first[i] = 0;
		if (!set("kern.apfs_synthetic", first)) return 0;
		if (!c) {
			static const char alias[] = "/System=/System";
			for (unsigned j = 0; j < sizeof(alias); ++j) first[i + j] = alias[j];
			break;
		}
		first[i] = c;
	}
	if (!set("kern.apfs_synthetic", first)) return 0;
	if (!open_probe("/System/Library/LocationBundles/MercuryPosterExtension.appex/Info.plist", 0) ||
	    !open_probe("/System/Library/LocationBundles/CoreTelephony.framework/Info.plist", 0)) {
		say("storage: legacy LocationBundles probe failed\n");
		return 0;
	}
	say("storage: legacy System aliases verified through two LocationBundles\n");
	return 1;
}

/* Replace only the unmodified, circular link from the stock skeleton.
 * Bootstrap runs before launchd, with directory parents checked above.
 * Existing files and custom destinations stay untouched. */
static int
timezone_links(void)
{
	static const char dst[] = VAR "/db/timezone/zoneinfo";
	static const char tmp[] = VAR "/db/timezone/.gram-zoneinfo";
	static const char old[] = "/usr/share/zoneinfo", db[] = "/usr/share/zoneinfo.default";
	static const char relative[] = "var/db/timezone/zoneinfo";
	char buf[128];
	if (!open_probe("/usr/share/zoneinfo.default/UTC", 0)) return 1;
	long n = syscall6(SYS_readlink, (long)old, (long)buf, sizeof(buf), 0, 0, 0);
	if (n == (long)sizeof(relative) - 1 && bytes_same(buf, relative, sizeof(relative) - 1)) {
		/* Old System images resolve this relative to /usr/share. */
		if (!set("kern.apfs_synthetic", "/usr/share/var") ||
		    !set("kern.apfs_synthetic", "/usr/share/var/db") ||
		    !set("kern.apfs_synthetic", "/usr/share/var/db/timezone") ||
		    !set("kern.apfs_synthetic", "/usr/share/var/db/timezone/zoneinfo=/usr/share/zoneinfo.default")) return 0;
	}
	n = syscall6(SYS_readlink, (long)dst, (long)buf, sizeof(buf), 0, 0, 0);
	if (n == (long)sizeof(old) - 1 && bytes_same(buf, old, sizeof(old) - 1)) {
		if (!ok("stage zoneinfo", syscall6(SYS_symlink, (long)db, (long)tmp, 0, 0, 0, 0))) return 0;
		long rc = syscall6(SYS_rename, (long)tmp, (long)dst, 0, 0, 0, 0);
		if (rc < 0) {
			syscall6(SYS_unlink, (long)tmp, 0, 0, 0, 0, 0);
			return ok("replace legacy zoneinfo", rc);
		}
		say("storage: repaired legacy Data timezone link\n");
	} else if (n != (long)sizeof(db) - 1 || !bytes_same(buf, db, sizeof(db) - 1)) {
		return 1;
	}
	if (!open_probe("/usr/share/zoneinfo/UTC", 0) || !open_probe(VAR "/db/timezone/zoneinfo/UTC", 0)) return 0;
	say("storage: System and Data timezone database paths verified\n");
	return 1;
}
