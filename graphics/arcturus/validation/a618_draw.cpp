// Host-only. Use the repo's own tiny triangle and public A618 encoder.
// No IOKit, external programs, user buffers or command input.
#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/command.hpp"
#include "arcturus-engine/fake_gpu.hpp"
#include "arcturus-engine/pm4.hpp"
#include "arcturus-engine/render.hpp"
#include "arcturus-engine/texture.hpp"
#include "fixtures/tri_flat_vs_air.hpp"
#include "fixtures/tri_flat_fs_air.hpp"
#include "fixtures/tri_color_vs_air.hpp"
#include "fixtures/tri_color_fs_air.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

using namespace arcturus::engine;
static_assert(a6xx::kA618 && a6xx::kChipId == 0x06010800);
class Capture : public FakeGpu {
  public:
    Capture() : FakeGpu(false, 0, true, AddressBase::Low32) {}
    struct Image {
        uint64_t address;
        uint32_t flags;
        std::vector<uint32_t> data;
    };
    std::vector<Image> images;
    std::vector<std::pair<uint64_t, uint32_t>> runs;
    std::map<uint32_t, uint64_t> sizes;

    int call(uint32_t request, void* data, size_t size) override {
        if (request == kGemSubmit) {
            auto& s = *static_cast<MsmGemSubmit*>(data);
            assert(size == sizeof(s) && images.empty() && s.nr_bos <= 32 && s.nr_cmds <= 8);
            const auto *bos = reinterpret_cast<const MsmSubmitBo*>(uintptr_t(s.bos));
            const auto *cmd = reinterpret_cast<const MsmSubmitCmd*>(uintptr_t(s.cmds));
            for (unsigned i = 0; i < s.nr_bos; i++) {
                const auto& b = bos[i];
                uint64_t bytes = sizes.at(b.handle);
                assert(bytes > 0 && bytes <= (16u << 20) && bytes % 4 == 0);
                assert(b.presumed >= 0x20000000 && b.presumed + bytes <= 0x40000000 && !(b.presumed & 0xffff));
                auto raw = memory(b.presumed, bytes);
                assert(raw.size() == bytes);
                Image im{b.presumed, b.flags, std::vector<uint32_t>(bytes / 4)};
                std::memcpy(im.data.data(), raw.data(), bytes);
                images.push_back(std::move(im));
            }
            for (unsigned i = 0; i < s.nr_cmds; i++) {
                const auto& c = cmd[i];
                assert(c.type == kSubmitCmdBuf && c.submit_idx == 0 && !c.nr_relocs && !(c.submit_offset % 4));
                assert(c.size && !(c.size % 4) && uint64_t(c.submit_offset) + c.size <= sizes.at(bos[0].handle));
                runs.push_back({bos[0].presumed + c.submit_offset, c.size / 4});
            }
        }
        int err = FakeGpu::call(request, data, size);
        if (!err && request == kGemNew) {
            const auto &b = *static_cast<const MsmGemNew*>(data);
            sizes[b.handle] = b.size;
        }
        return err;
    }
};

int main(int argc, char** argv) {
    bool color = argc > 1 && std::strcmp(argv[1], "--color") == 0;
    if (color) { --argc; ++argv; }
    auto recorder = std::make_unique<Capture>();
    Capture* host = recorder.get();
    Gpu gpu(std::move(recorder));
    std::string why;
    auto queue = CommandQueue::make(gpu, &why);
    assert(queue);
    TextureDesc desc;
    desc.format = PixelFormat::kRGBA8Unorm;
    desc.width = desc.height = 64;
    desc.usage = kTextureUsageRenderTarget | kTextureUsageRead;
    auto t = Texture::make(gpu, desc, &why);
    assert(t && t->bytesPerRow() == 256 && t->contents());
    std::memset(t->contents(), 0xa5, 64 * 256);
    const auto& vs = color ? kernels::tri_color_vs_air : kernels::tri_flat_vs_air;
    const auto& fs = color ? kernels::tri_color_fs_air : kernels::tri_flat_fs_air;
    const Program program{vs, fs, Linkage{}, color ? "tri_color" : "tri_flat"};
    RenderPass pass;
    pass.color0 = t.get();
    Draw draw;
    draw.vertexCount = color ? 6 : 3;
    draw.viewport = Viewport{0, 0, 64, 64, 0, 1};
    auto cb = queue->commandBuffer();
    assert(cb->draw(program, pass, draw, Bindings{}, Bindings{}, render::Options{}));
    cb->commit();
    cb->waitUntilCompleted();
    auto stats = host->stats();
    if (!stats.lastFault.empty()) std::fprintf(stderr, "%s\n", stats.lastFault.c_str());
    assert(cb->status() == CommandBuffer::kCompleted && stats.submits == 1 && stats.draws == 1 && stats.faults == 0);
    assert(stats.lastDraw.numIndices == draw.vertexCount && stats.lastDraw.numInstances == 1 && stats.lastDraw.primType == 4);
    // Reject a different draw or buffer layout before producing data for the kernel.
    const uint32_t addresses[] = {0x20070000,0x20010000,0x20020000,0x20030000,0x20000000};
    const uint32_t sizes[] = {16384,4096,4096,65536,4096};
    assert(t->gpuAddress() == addresses[4] && stats.lastDraw.vsProgram == addresses[1] &&
           stats.lastDraw.fsProgram == addresses[2] && host->images.size() == 5);
    for (size_t i = 0; i < 5; i++) {
        const auto& im = host->images[i];
        assert(im.address == addresses[i] && im.data.size() == sizes[i]);
        assert(im.flags == (i < 3 ? kSubmitBoRead : kSubmitBoWrite));
    }
    const auto &top = host->images[0].data, &scratch = host->images[3].data;
    assert(host->runs.size() == 1 && host->runs.front().first == addresses[0] && host->runs.front().second == 362);
    for (unsigned i = 0; i < scratch.size(); ++i) {
        if ((i < 2048 || i >= 2162) && (i < 4096 || i >= 4096+322)) assert(!scratch[i]);
    }
    for (auto v : host->images[4].data) assert(v == 0xa5a5a5a5);
    for (size_t i = 1; i <= 2; ++i) {
        const auto &k = i == 1 ? vs.k : fs.k;
        const auto &data = host->images[i].data;
        assert(k.numWords == (i == 1 ? (color ? 96u : 64u) : 32u) && k.instrlen == (i == 1 && color ? 2u : 1u));
        assert(!k.numSsbos && !k.numIbos && !k.numSamp && !k.pvtmemSize);
        assert(std::equal(k.words, k.words + k.numWords, data.begin()));
        for (unsigned j = k.numWords; j < data.size(); ++j) assert(data[j] == 0);
    }
    std::map<uint32_t, unsigned> commands;
    std::set<uint32_t> regs;
    const std::set<uint32_t> opcodes{0x10,0x12,0x14,0x1d,0x26,0x32,0x34,0x38,0x3c,0x3f,0x43,0x46,0x63,0x64,0x65};
    auto validate = [&](const uint32_t *w, unsigned length, bool nested) {
        for (unsigned i = 0; i < length;) {
            auto h = pm4::decode(w[i]);
            assert(i + 1 + h.count <= length);
            if (h.kind == pm4::Header::kRegisters) {
                for (unsigned j = 0; j < h.count; j++) regs.insert(h.reg+j);
            } else {
                assert(h.kind == pm4::Header::kCommand && opcodes.count(h.opcode));
                commands[h.opcode]++;
                auto a = &w[i+1];
                switch (h.opcode) {
                case 0x3f: // one inline draw buffer in read-only mapped pages
                    assert(!nested && h.count == 3 && a[0] == 0x20034000 && !a[1] && a[2] == 322);
                    break;
                case 0x38:
                    assert(nested && h.count == 3 && a[0] == 0x84 && a[1] == 1 && a[2] == draw.vertexCount);
                    break;
                case 0x46:
                    if (h.count == 1) break;
                    assert(h.count == 4 && !a[2] && (a[1] == 0x20032000 || a[1] == 0x20032004 || a[1] == 0x20032048));
                    break;
                case 0x3c:
                    assert(h.count == 6 && a[0] == 0x13 && !a[2] && (a[1] == 0x20032000 || a[1] == 0x20032048));
                    break;
                case 0x14:
                    assert(h.count == 4 && !a[0] && a[1] == 0x20032004 && !a[2]);
                    break;
                }
            }
            i += 1 + h.count;
        }
    };
    validate(top.data(), 362, false);
    validate(&scratch[4096], 322, true);
    assert(commands[0x38] == 1 && commands[0x3f] == 1 && regs.size() == 299);
    if (argc == 2 && std::strcmp(argv[1], "--registers") == 0) {
        for (auto r : regs) std::printf("%#x\n", r);
        return 0;
    }
    assert(argc == 1);
    std::printf("/* SPDX-License-Identifier: MIT\n"
              " * Generated from the open %s fixtures and the A618 encoder in\n"
              " * graphics/arcturus. One fixed 64x64 draw. No firmware data.\n"
              " * Check with graphics/arcturus/validation/a618_draw.cpp on the Linux host.\n */\n", color ? "tri_color" : "tri_flat");
    auto emit = [color](const char *name, const uint32_t *w, unsigned n) {
        std::printf("static const uint32_t a618_%s_%s[%u] = {\n", color ? "rgb" : "tri", name,n);
        for (unsigned i = 0; i < n; ++i) {
            if (!(i % 8)) std::putchar('\t');
            std::printf("0x%08x,%c", w[i], (i%8 == 7 || i+1 == n) ? '\n' : ' ');
        }
        std::puts("};");
    };
    emit("vs", host->images[1].data.data(), vs.k.numWords);
    emit("fs", host->images[2].data.data(), 32);
    emit("setup", &scratch[2048], 114);
    emit("draw", &scratch[4096], 322);
    emit("commands", top.data(), 362);
}
