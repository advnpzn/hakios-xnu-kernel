/* PID 1 path handling against a small mock of the old and current layouts. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define VAR "/private/var"
#define length strlen
#define same(a,b) (!strcmp(a,b))
#define bytes_same(a,b,n) (!memcmp(a,b,n))
#define say(s) ((void)0)
#define ok(s,rc) ((rc) >= 0)
#define O_DIRECTORY 1
enum { SYS_close, SYS_open, SYS_readlink, SYS_symlink, SYS_rename, SYS_unlink };

#define HOME "/home/"
#define EXTRACT HOME "build/project/ios27/rootfs"
#define LOCATION "/System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex"
#define TELEPHONY "/System/Library/Frameworks/CoreTelephony.framework"
#define TZ "/usr/share/zoneinfo"
#define DB TZ ".default"
static const char *first = EXTRACT LOCATION, *second = EXTRACT TELEPHONY;
static const char *system_target = "var/db/timezone/zoneinfo", *data_target = TZ;
static int aliases, replacements, pending, fail_rename;
static int set(const char *name, const char *arg)
{
	static const char *paths[] = {
		"/home", HOME "build", HOME "build/project", HOME "build/project/ios27", EXTRACT,
		EXTRACT "/System=/System", "/usr/share/var", "/usr/share/var/db",
		"/usr/share/var/db/timezone", "/usr/share/var/db/timezone/zoneinfo=" DB,
	};
	assert(same(name, "kern.apfs_synthetic"));
	assert(aliases < (int)(sizeof(paths) / sizeof(paths[0])) && same(arg, paths[aliases]));
	aliases++;
	return 1;
}

static long syscall6(long nr, long a, long b, long c, long d, long e, long f)
{
	(void)d; (void)e; (void)f;
	const char *path = (const char *)a;
	if (nr == SYS_open || nr == SYS_close) return 0;
	if (nr == SYS_readlink) {
		const char *link = same(path, TZ) ? system_target :
		    same(path, VAR "/db/timezone/zoneinfo") ? data_target :
		    strstr(path, "MercuryPosterExtension") ? first : second;
		if (!link) return -22;
		assert((long)length(link) < c);
		memcpy((char *)b, link, length(link));
		return (long)length(link);
	}
	if (nr == SYS_symlink) {
		assert(same(path, DB) && same((const char *)b, VAR "/db/timezone/.gram-zoneinfo"));
		if (pending) return -17;
		pending = 1;
		return 0;
	}
	assert(pending && same(path, VAR "/db/timezone/.gram-zoneinfo"));
	if (nr == SYS_rename) {
		assert(same((const char *)b, VAR "/db/timezone/zoneinfo"));
		if (fail_rename) return -5;
		data_target = DB;
		replacements++;
	} else {
		assert(nr == SYS_unlink);
	}
	pending = 0;
	return 0;
}
#include "../tools/qemu-init/storage_links.h"

int main(void)
{
	assert(legacy_system_links() && aliases == 6);
	assert(timezone_links() && aliases == 10 && replacements == 1 && !pending);
	first = LOCATION;
	second = TELEPHONY;
	system_target = "/var/db/timezone/zoneinfo";
	assert(legacy_system_links() && timezone_links() && aliases == 10 && replacements == 1);
	data_target = NULL;
	assert(timezone_links() && !pending);
	data_target = "/custom";
	assert(timezone_links() && same(data_target, "/custom"));
	data_target = TZ;
	fail_rename = 1;
	assert(!timezone_links() && !pending && same(data_target, TZ));
	pending = 1;
	assert(!timezone_links() && pending && replacements == 1);
	first = EXTRACT LOCATION;
	assert(legacy_system_links() && aliases == 10);
	first = HOME "test/../rootfs" LOCATION;
	second = HOME "test/../rootfs" TELEPHONY;
	assert(legacy_system_links() && aliases == 10);
	first = HOME "a=b/rootfs" LOCATION;
	second = HOME "a=b/rootfs" TELEPHONY;
	assert(legacy_system_links() && aliases == 10);
	puts("Gram restore links ok");
	return 0;
}
