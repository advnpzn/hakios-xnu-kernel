// SPDX-License-Identifier: MIT
// Compile one observed, unlinked Metal pipeline for the A618. The input
// is the owner's library and the constants reported by the hardware check.
// No rendering, transport, Metal framework or phone connection is needed.
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/compiler.hpp"
#include "arcturus-engine/metallib.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string_view>

using namespace arcturus::engine;

namespace {
static_assert(a6xx::kChipId == 0x06010800 && sizeof(void*) == 8);
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);

[[noreturn]] void fail(const std::string& message) {
    std::fprintf(stderr, "stage-seed: %s\n", message.c_str());
    std::exit(1);
}

template<typename T>
T number(std::string_view s, int base) {
    T n = 0;
    auto result = std::from_chars(s.data(), s.data() + s.size(), n, base);
    if (result.ec != std::errc() || result.ptr != s.data() + s.size()) fail("bad number");
    return n;
}

// Each index=low[:more...] value contains one to four 64-bit hex
// words in increasing bit order. '-' means no constants.
FunctionConstants parse(std::string_view s) {
    FunctionConstants values;
    if (s == "-") return values;
    for (;;) {
        const auto entry = s.substr(0, s.find(','));
        const auto sep = entry.find('=');
        if (sep == s.npos || values.size() == 64) fail("bad constant list");
        const auto index = number<uint32_t>(entry.substr(0, sep), 10);
        if (index > 65535 || (!values.empty() && index <= values.back().index)) fail("bad constant index");
        FunctionConstant fc{index, 0};
        auto words = entry.substr(sep + 1);
        for (unsigned i = 0;; ++i) {
            if (i > 3) fail("constant exceeds 256 bits");
            const auto end = words.find(':');
            const auto word = number<uint64_t>(words.substr(0, end), 16);
            if (!i) fc.bits = word;
            else fc.more[i - 1] = word;
            if (end == words.npos) break;
            words.remove_prefix(end + 1);
        }
        values.push_back(fc);
        if (s.size() == entry.size()) return values;
        s.remove_prefix(entry.size() + 1);
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 7 || !std::getenv("ARCTURUS_ENGINE_CACHE"))
        fail("set ARCTURUS_ENGINE_CACHE and pass LIBRARY VS VS_CONSTANTS FS FS_CONSTANTS SAMPLES");
    unsetenv("ARCTURUS_ENGINE_CACHE_SEED");
    setenv("ARCTURUS_ENGINE_LISTING", "0", 1);
    const uint32_t samples = number<uint32_t>(argv[6], 10);
    if (samples != 1 && samples != 2 && samples != 4) fail("unsupported sample count");
    std::ifstream stream(argv[1], std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (length <= 0 || length > (32 << 20)) fail("missing or oversized library");
    std::vector<uint8_t> buffer(static_cast<size_t>(length));
    if (!stream.seekg(0).read(reinterpret_cast<char*>(buffer.data()), length)) fail("short library");
    MetalLibrary library;
    if (!library.parse(buffer.data(), buffer.size())) fail(library.why());
    uint32_t first = 0;
    std::printf("%s %08x", compilerBuild(), stageCacheGen());
    for (unsigned i = 0; i < 2; ++i) {
        const MetalFunction* f = library.find(argv[2 + i * 2]);
        const uint8_t* data = nullptr;
        uint64_t size = 0;
        if (!f || f->type != i || !library.bitcode(*f, &data, &size)) fail("missing or incorrect function");
        const auto values = parse(argv[3 + i * 2]);
        const unsigned count = i ? samples : 1;
        std::string why;
        auto stage = compileStage(data, size, &why, values, first, nullptr, count);
        if (!stage || stage->stage.kind != i) fail(why.empty() ? "wrong stage" : why);
        const auto name = stageCacheFileName(data, size, values, first, nullptr, count);
        if (name.empty() || !compileStageCached(data, size, values, first, nullptr, count)) fail("stage cache write failed");
        std::printf(" %s", name.c_str() + 1);
        first = stage->stage.k.numSsbos;
    }
    std::puts("");
}
