/* Standalone QEMU check of the native plug-in against the owner's Darwin restore.
 * No IOKit service is invented. Exercise dyld, Objective-C, AIR and the compiler. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <objc/runtime.h>
#include "arcturus-engine/arcturus_engine.h"
#define REQUIRE(test) do { if (!(test)) { dprintf(2, "metal-check: failed %s at line %d\n", #test, __LINE__); return 1; } } while (0)
#define LOAD(name) __typeof__(&arcturus_engine_##name) name = dlsym(handle, "arcturus_engine_" #name); REQUIRE(name)
int main(void)
{
    dprintf(2, "metal-check: running on Darwin\n");
    void *handle = dlopen("/System/Library/Extensions/HakiosMetal.bundle/ArcturusEngine", RTLD_LOCAL | RTLD_NOW);
    if (!handle) { dprintf(2, "metal-check: dlopen failed: %s\n", dlerror()); return 2; }
    dprintf(2, "metal-check: loaded ArcturusEngine\n");
    REQUIRE(!dlsym(handle, "arcturus_engine_open_fake"));
    LOAD(chip_known);
    LOAD(has_compiler);
    LOAD(library_open);
    LOAD(library_count);
    LOAD(library_name);
    LOAD(library_type);
    LOAD(library_free);
    LOAD(kernel_compile);
    LOAD(kernel_free);
    LOAD(program_new);
    LOAD(program_free);
    LOAD(error);
    REQUIRE(chip_known(0x06010800) && !chip_known(0) && !chip_known(0x06030500));
    Class device = objc_getClass("ArcturusDevice");
    REQUIRE(device && class_getSuperclass(device) == objc_getClass("_MTLDevice"));
    REQUIRE(class_getInstanceMethod(device, sel_registerName("initWithAcceleratorPort:")));
    REQUIRE(has_compiler());
    dprintf(2, "metal-check: native A618 class and compiler ready\n");
    int fd = open("/System/Library/Frameworks/QuartzCore.framework/default.metallib", O_RDONLY);
    struct stat sb;
    REQUIRE(fd >= 0 && !fstat(fd, &sb) && sb.st_size > 0 && sb.st_size < 32 << 20);
    void *data = mmap(NULL, sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    REQUIRE(data != MAP_FAILED);
    arcturus_engine_library *lib = library_open(data, sb.st_size);
    munmap(data, sb.st_size);
    if (!lib) { dprintf(2, "metal-check: %s\n", error()); return 3; }
    unsigned count = library_count(lib), vertex = 0, fragment = 0, kernels = 0, compiled = 0, tiles = 0, blocks = 0;
    dprintf(2, "metal-check: QuartzCore has %u functions\n", count);
    for (unsigned j = 0; j < count; ++j) {
        int kind = library_type(lib, j);
        if (kind == ARCTURUS_ENGINE_FUNCTION_VERTEX) { vertex++; continue; }
        if (kind == ARCTURUS_ENGINE_FUNCTION_FRAGMENT) { fragment++; continue; }
        REQUIRE(kind == ARCTURUS_ENGINE_FUNCTION_KERNEL);
        kernels++;
        const char *name = library_name(lib, j);
        arcturus_engine_kernel *program = kernel_compile(lib, name);
        if (program) {
            dprintf(2, "metal-check: compiled %s\n", name);
            ++compiled;
            kernel_free(program);
        } else if (strstr(error(), "interface: implicit imageblock requires")) {
            tiles++;
        } else if (strstr(error(), "interface: explicit imageblock requires")) {
            blocks++;
        } else {
            dprintf(2, "metal-check: %s refused: %s\n", name, error());
        }
    }
    const char *pairs[][2] = {
        { "upsample_vert_lpf", "upsample_frag_lpf" },
        { "asg_vert_lpf", "asg_frag_lpf" },
        { "upsample_vert_lph", "upsample_frag_lph" },
    };
    unsigned linked = 0;
    for (size_t j = 0; j < sizeof(pairs) / sizeof(pairs[0]); j++) {
        arcturus_engine_program *program = program_new(lib, pairs[j][0], lib, pairs[j][1], 80);
        if (program) {
            dprintf(2, "metal-check: linked %s and %s\n", pairs[j][0], pairs[j][1]);
            program_free(program);
            ++linked;
        } else {
            dprintf(2, "metal-check: %s refused: %s\n", pairs[j][0], error());
        }
    }
    REQUIRE(linked == 3);
    library_free(lib);
    dprintf(2, "metal-check: %u vertex, %u fragment, %u kernels (%u compiled, %u explicit imageblock, %u implicit tile)\n",
        vertex, fragment, kernels, compiled, blocks, tiles);
    REQUIRE(vertex == 39 && fragment == 156 && kernels == 54 && compiled >= 9 &&
            blocks <= 32 && tiles <= 13 && compiled + blocks + tiles == kernels);
    dprintf(2, "metal-check: PASS (compiler only, no GPU submissions)\n");
    return 0;
}
