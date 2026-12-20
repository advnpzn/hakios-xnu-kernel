# arcturus-engine: the Metal driver's core, and its tests.
#
#   make test            build and run the tests on this machine (macOS or Linux, any C++17 compiler), against the
#                        fake GPU (include/arcturus-engine/fake_gpu.hpp), which runs the command streams it is given
#   make tsan            the same under ThreadSanitizer (out/host-thread/)
#   make asan            the same under AddressSanitizer (out/host-address/)
#   make check           the tests, then the Metal plug-in (plugin/) on this Mac twice: as hakios-xnu-kernel builds it without
#                        arcturus-engine, and with it (plugin/tests/arcturus-plugin-test.sh; macOS only)
#   make ios             the library and the probe for iOS 16.5 on the phone (needs the iPhoneOS 16.5 SDK; THEOS
#                        or SDK= says where), into $(IOSOUT)/ (make darwin: the same)
#   make clean

# Keep artifacts and Mesa cache identities separate when switching GPU generations.
CHIP      ?= 635
ifeq ($(CHIP),618)
CHIP_FLAGS = -DARCTURUS_ENGINE_A618=1
CHIP_DIR = -a618
else ifneq ($(CHIP),635)
$(error CHIP must be 635 or 618)
endif
IOSOUT = out/ios$(CHIP_DIR)

CXX       ?= c++
CXXFLAGS  ?= -O2 -g
# `override`: a CXXFLAGS given on the command line replaces the variable, and the flags below used to go with it
# (make test CXXFLAGS=-O1 then found no headers)
override CXXFLAGS += -std=c++17 -Wall -Wextra -Werror $(CHIP_FLAGS) -Iinclude
SAN       ?=
ifneq ($(SAN),)
override CXXFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif
HOSTOUT   = out/host$(CHIP_DIR)$(if $(SAN),-$(SAN))
.DEFAULT_GOAL := test

# The host tools that make shader kernels into fixtures (tools/kernels.mk), and the link of Mesa's compiler libraries
# (tools/compiler.mk). `make test MESA=1` puts the compiler into the test binary (against MESA_SRC/MESA_BUILD, a Mesa
# host build with hakios's AIR front end in it) and compiler_test compares it with the fixture; without MESA=1 the
# tests build on any C++17 and compileAir() is a refusal by name. Included here, before the rules, so that HOSTOUT and
# the flags are settled when the rules are read.
# the hakios tree (HAKIOS=) and what its builds put beside it (XNUDEPS=: the cross compiler, the Mesa builds), named
# before the fragments: compiler.mk reads the iOS Mesa build's -D set from $(XNUDEPS)/build/mesa at parse time, which
# an unset one would turn into a silent empty set. As components/metal/plugin/ of a tree with kernel/env.sh, that tree, and XNUDEPS as
# that file sets it (export it, or source kernel/env.sh first); as arcturus-engine/ of the older tree, that tree and its
# xnu-deps/; beside it, HAKIOS= or the workspace of old
HAKIOS    ?= $(if $(wildcard ../../kernel/env.sh),../..,$(if $(wildcard ../kernel/env.sh),..,$(if $(wildcard ../../../kernel/env.sh),../../..,$(if $(wildcard ../xnu/apply.sh),..,../workspace))))
XNUDEPS   ?= $(abspath $(HAKIOS))/xnu-deps
# arm64 for iOS 16.5; arm64e for iOS 26 and 27, whose processes load no other (darwin/userland/arcturus.sh)
IOS_ARCH  ?= arm64
-include tools/kernels.mk
-include tools/compiler.mk
ifneq ($(strip $(MESA)),)
override CXXFLAGS += -DARCTURUS_ENGINE_MESA $(ARCTURUS_ENGINE_MESA_CXXFLAGS)
HOSTLIBS  += $(ARCTURUS_ENGINE_MESA_LIBS)
HOSTOUT   = out/host-mesa$(CHIP_DIR)$(if $(SAN),-$(SAN))
endif
# the SDK: DARWIN_SDK (as kernel/build.sh takes it), or as hakios lays it out: theos, or on macOS xnu-deps/theos-mac
SDK       ?= $(abspath $(firstword $(wildcard $(DARWIN_SDK) $(THEOS)/sdks/iPhoneOS16.5.sdk $(HAKIOS)/xnu-deps/theos-mac/sdks/iPhoneOS16.5.sdk $(HOME)/theos/sdks/iPhoneOS16.5.sdk)))
ifeq ($(shell uname),Darwin)
IOS_CXX   ?= xcrun clang++ -arch $(IOS_ARCH) -isysroot $(SDK) -miphoneos-version-min=16.0
IOS_AR    ?= ar rcs
# (render_test's hakios_bench_mark is a weak import a sampler may give: Apple's linker wants it named as left undefined,
# where Linux's takes a weak symbol that is not there as it is)
HOSTLIBS  += -Wl,-U,_hakios_bench_mark
else
# On Linux the cross compiler is hakios's wrapper around clang and the cctools linker (xnu-deps/host/bin, laid out by
# xnu-deps/setup.sh), and the archive must be in the form Apple's ld reads: with GNU ar's symbol table the probe failed
# to link against every symbol of the library.
IOS_CXX   ?= $(XNUDEPS)/host/bin/xnu-clang++ -arch $(IOS_ARCH) -isysroot $(SDK) -miphoneos-version-min=16.0
IOS_AR    ?= llvm-ar --format=darwin rcs
endif

CORE      = src/pm4.cpp src/gpu.cpp src/command.cpp src/compute.cpp src/texture.cpp src/render.cpp src/link.cpp src/compiler.cpp src/metallib.cpp src/c_api.cpp
HOST      = $(CORE) src/fake_gpu.cpp
TESTS     = $(wildcard validation/*_test.cpp) validation/main.cpp

# Exercise the real IOKit transport without a device. Keep mock headers out of the library.
.PHONY: check-iokit
check-iokit: $(HOSTOUT)/iokit-tests
	$<

IOKIT_TEST = src/iokit_transport.cpp src/gpu.cpp validation/iokit/transport_test.cpp validation/main.cpp
$(HOSTOUT)/iokit-tests: $(IOKIT_TEST) $(wildcard include/arcturus-engine/*.hpp) validation/test.hpp $(wildcard validation/iokit/*/*.h)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Ivalidation/iokit -Ivalidation -pthread -o $@ $(IOKIT_TEST)

# Build the fixed fixture encoder without invoking the generator or a test.
ifeq ($(CHIP),618)
.PHONY: a618-draw a618-check a618-qemu
a618-draw: $(HOSTOUT)/a618_draw

a618-check: $(HOSTOUT)/a618_draw
	python3 validation/check_a618.py $<

# Exercise the same encoder and command-stream model on AArch64 Linux.
# No physical GPU, Apple binaries or device connection are involved.
AARCH64_CXX ?= aarch64-linux-gnu-g++
QEMU_AARCH64 ?= qemu-aarch64
A618_QEMU_OUT = out/qemu-a618
a618-qemu:
	$(MAKE) CHIP=618 MESA= SAN= CXX="$(AARCH64_CXX)" HOSTOUT=$(A618_QEMU_OUT) \
		HOSTLIBS=-static $(A618_QEMU_OUT)/a618_draw $(A618_QEMU_OUT)/tests
	python3 validation/check_a618.py --qemu "$(QEMU_AARCH64)" $(A618_QEMU_OUT)/a618_draw
	$(QEMU_AARCH64) -cpu cortex-a76 $(A618_QEMU_OUT)/tests

ifneq ($(strip $(MESA)),)
# The checked-in compute fixtures target the A635. Run the separate Mesa
# command-line compiler for the A618 and compare its output word for word
# with the in-process compiler. Never overwrite the other chip's references.
A618_COMPUTE = argbuf_res fill_id ptr_phi tex_copy tex_fill tex_fill_h tex_sample_gid tex_size_h tg_arg
A618_REFS = $(addprefix $(HOSTOUT)/fixtures/,$(addsuffix _air.hpp,$(A618_COMPUTE)))
$(HOSTOUT)/fixtures/%_air.hpp: out/host/kernels/%.bc tools/kernels/%.ll $(IR3_COMPILER) $(MESA_BUILD)/src/compiler/air/libair.a
	@mkdir -p $(dir $@)
	$(IR3_COMPILER) --chip-id 0x06010800 -o $@ -s tools/kernels/$*.ll -n $*_air $< > $(HOSTOUT)/fixtures/$*.listing
endif

$(HOSTOUT)/a618_draw: validation/a618_draw.cpp $(HOST) $(wildcard include/arcturus-engine/*.hpp) $(wildcard validation/fixtures/tri_*_air.hpp)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -pthread -o $@ $(HOST) $< $(HOSTLIBS)
endif

.PHONY: test tsan asan check ios darwin clean sweep helper helper-test

# (and the front end's archive: a test binary linked before the front end changed passed or failed for the old one)
$(HOSTOUT)/tests: $(HOST) $(TESTS) $(A618_REFS) $(wildcard include/arcturus-engine/*.hpp) $(wildcard validation/fixtures/*.hpp) validation/test.hpp runtime/ca_paths.c runtime/ca_paths.h \
		$(if $(strip $(MESA)),$(MESA_BUILD)/src/compiler/air/libair.a)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -I$(HOSTOUT) -Ivalidation -pthread -o $@ $(HOST) $(TESTS) $(HOSTLIBS)

# the metallib sweep (tools/sweep.cpp): every function of the libraries given through the compiler, the refusals counted;
# `make sweep MESA=1` builds $(HOSTOUT)/sweep, then run it on the libraries where they lie (relinked when the front end's
# archive changes, as the tests are: a sweep of the old front end reports refusals the new one does not make)
$(HOSTOUT)/sweep: tools/sweep.cpp $(HOST) $(wildcard include/arcturus-engine/*.hpp) \
		$(if $(strip $(MESA)),$(MESA_BUILD)/src/compiler/air/libair.a)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -pthread -o $@ tools/sweep.cpp $(HOST) $(HOSTLIBS)

sweep: $(HOSTOUT)/sweep

# (with the compiler in, compiler_test compiles every tools/kernels/*.ll against its fixture: their bitcode must be there)
test: $(HOSTOUT)/tests $(if $(strip $(MESA)),$(KERNEL_BC))
	$(HOSTOUT)/tests

tsan:
	$(MAKE) test SAN=thread

asan:
	$(MAKE) test SAN=address

check: test
	runtime/validation/arcturus-plugin-test.sh
	GPU=1 runtime/validation/arcturus-plugin-test.sh

# (the probe compiles in the fixtures as they are in the repository; a host build of Mesa is needed only to make them again)
ios: $(IOSOUT)/libarcturus-engine.a $(IOSOUT)/arcturus-engine-probe

darwin: ios

# with MESA=1 the compiler goes to the phone too, against the iOS build of Mesa's libraries (IOS_MESA_BUILD, tools/compiler.mk)
IOS_CXXFLAGS = $(CHIP_FLAGS) -std=c++17 -O2 -Wall -Wextra -Werror
IOS_LIBS     =
ifneq ($(strip $(MESA)),)
IOS_CXXFLAGS += -DARCTURUS_ENGINE_MESA $(ARCTURUS_ENGINE_IOS_MESA_CXXFLAGS)
IOS_LIBS     += $(ARCTURUS_ENGINE_IOS_MESA_LIBS)
# the compiled-stage cache's key (src/compiler.cpp: kCacheBuild): what the compiler is made of -- its source, the
# driver's headers and the Mesa archives linked in -- and not when it was built, so that a cache kept on the phone
# across boots (var_store) outlives a rebuild of the plug-in that changed nothing of the compiler
# (not the headers the compiler does not use: command.hpp, gpu.hpp, pm4.hpp, fake_gpu.hpp and metallib.hpp are the
# command buffers', the device's and the library reader's, and an edit of a pass's bookkeeping in command.hpp emptied
# the window server's cache as a compiler change would: 361 stages compiled again on the next boot)
IOS_CACHE_HEADERS := $(filter-out %/command.hpp %/gpu.hpp %/pm4.hpp %/fake_gpu.hpp %/metallib.hpp,$(wildcard include/arcturus-engine/*.hpp))
IOS_CACHE_BUILD := $(shell cat src/compiler.cpp $(IOS_CACHE_HEADERS) $(wildcard $(filter %.a,$(ARCTURUS_ENGINE_IOS_MESA_LIBS))) 2>/dev/null \
	| (sha256sum 2>/dev/null || shasum -a 256) | cut -c1-24)
ifneq ($(strip $(IOS_CACHE_BUILD)),)
IOS_CXXFLAGS += -DARCTURUS_ENGINE_CACHE_BUILD='"$(IOS_CACHE_BUILD)$(CHIP_DIR)"'
endif
endif

IOS_SOURCES = $(CORE) src/iokit_transport.cpp
ifeq ($(IOKIT_ONLY),1)
IOS_CXXFLAGS += -DARCTURUS_ENGINE_IOKIT_ONLY=1
else
IOS_SOURCES += src/fake_gpu.cpp
endif

# Compile AIR for the phone without a transport. Use the same target, stage
# layout and compiler generation as the native bundle. Both Mesa builds are
# needed: the host libraries run the compiler, the iOS archives identify it.
ifeq ($(CHIP)-$(MESA)-$(IOS_ARCH),618-1-arm64e)
.PHONY: a618-stage-seed
a618-stage-seed: $(HOSTOUT)/stage-seed
$(HOSTOUT)/stage-seed: tools/stage-seed.cpp src/compiler.cpp src/metallib.cpp src/texture.cpp \
		$(wildcard include/arcturus-engine/*.hpp) $(filter %.a,$(ARCTURUS_ENGINE_MESA_LIBS) $(ARCTURUS_ENGINE_IOS_MESA_LIBS)) Makefile
	@test -n "$(IOS_CACHE_BUILD)"
	@diff -qr $(MESA_SRC)/src/compiler/air $(IOS_MESA_SRC)/src/compiler/air
	@diff -qr $(MESA_SRC)/src/compiler/nir $(IOS_MESA_SRC)/src/compiler/nir
	@diff -qr -x ir3_disk_cache.c $(MESA_SRC)/src/freedreno/ir3 $(IOS_MESA_SRC)/src/freedreno/ir3
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DARCTURUS_ENGINE_CACHE_BUILD='"$(IOS_CACHE_BUILD)$(CHIP_DIR)"' \
		-ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ $(filter %.cpp,$^) $(HOSTLIBS)
endif

$(IOSOUT)/libarcturus-engine.a: $(IOS_SOURCES) $(wildcard include/arcturus-engine/*.hpp)
	@mkdir -p $(IOSOUT)/obj
	cd $(IOSOUT)/obj && for f in $(IOS_SOURCES); do \
		$(IOS_CXX) $(IOS_CXXFLAGS) -I../../../include -c ../../../$$f || exit 1; done
	rm -f $@ && $(IOS_AR) $@ $(patsubst src/%.cpp,$(IOSOUT)/obj/%.o,$(IOS_SOURCES))

# (and the front end's archive, as the host tests: a probe linked before the front end changed tests the old one)
$(IOSOUT)/arcturus-engine-probe: tools/probe.cpp $(IOSOUT)/libarcturus-engine.a $(wildcard validation/fixtures/*.hpp) \
		$(if $(strip $(MESA)),$(IOS_MESA_BUILD)/src/compiler/air/libair.a)
	$(IOS_CXX) $(IOS_CXXFLAGS) -Iinclude -o $@ tools/probe.cpp $(IOSOUT)/libarcturus-engine.a $(IOS_LIBS) \
		-framework IOKit -framework CoreFoundation -framework IOSurface

# render_test on the phone, the fake GPU as on the host: the same encoding timed on both processors
# (ARCTURUS_ENGINE_BENCH=N $(IOSOUT)/arcturus-engine-tests the_cost_of_a_draw; hakios_bench_mark, the bracket a sampler may give
# the timed loop, left undefined: a weak import)
$(IOSOUT)/arcturus-engine-tests: validation/main.cpp validation/render_test.cpp validation/test.hpp $(IOSOUT)/libarcturus-engine.a $(wildcard validation/fixtures/*.hpp)
	$(IOS_CXX) $(IOS_CXXFLAGS) -Iinclude -Ivalidation -o $@ validation/main.cpp validation/render_test.cpp $(IOSOUT)/libarcturus-engine.a $(IOS_LIBS) \
		-framework IOKit -framework CoreFoundation -framework IOSurface -Wl,-U,_hakios_bench_mark

# a kernel's bitcode as a header, for a probe that compiles it on the phone (our own kernels only: tools/kernels/*.ll)
ifneq ($(filter validation/fixtures/%,$(MAKECMDGOALS)),)
validation/fixtures/%_bc.hpp: out/host/kernels/%.bc tools/bc-header.py
	python3 -I tools/bc-header.py $< $* > $@
endif

CARGO     ?= $(or $(shell command -v cargo 2>/dev/null),$(firstword $(wildcard $(HOME)/.rustup/toolchains/*/bin/cargo)))
RUSTC     ?= $(or $(shell command -v rustc 2>/dev/null),$(patsubst %/cargo,%/rustc,$(CARGO)))

helper:
	@test -n "$(CARGO)" || { echo "arcturus: cargo not found on PATH or ~/.rustup" >&2; exit 1; }
	PATH="$(dir $(CARGO)):$(PATH)" RUSTC="$(RUSTC)" $(CARGO) build --manifest-path helper/Cargo.toml --release

helper-test:
	@test -n "$(CARGO)" || { echo "arcturus: cargo not found on PATH or ~/.rustup" >&2; exit 1; }
	PATH="$(dir $(CARGO)):$(PATH)" RUSTC="$(RUSTC)" $(CARGO) test --manifest-path helper/Cargo.toml

clean:
	rm -rf out helper/target
