#pragma once
// Self-test for LumenBufferKeep (render/lumen_buffer_keep.cpp): verifies all 4 buffer resize
// call sites inside UpdateLumenMeshCards and tests capacity keep / relief / growth logic.
#include <cstdint>
#include <cstring>

namespace lbuf {

struct FakePooledBuf {
    uint8_t pad[0x10];
    uint32_t bpe;
    uint32_t num;
};

inline void Run(const opf::GameModule& game)
{
    uint32_t sites[4] = {}, targets[2] = {};
    const int found = opf::LumenBufferKeepTestDiscover(game, sites, targets);
    Check(found == 1, "LumenBufferKeep: all 4 resize call sites found");
    if (!found) return;
    Check(sites[0] == 0x1F41E03 && sites[1] == 0x1F420C8 && sites[2] == 0x1F42449 && sites[3] == 0x1F426E7 &&
              targets[0] == 0x270CB10 && targets[1] == 0x270C9A0,
          "LumenBufferKeep: sites at exe+0x1F41E03/20C8/2449/26E7, targets 270CB10/270C9A0");

    opf::LumenBufferKeepTestResetPeaks();
    FakePooledBuf b16{};
    b16.bpe = 16; b16.num = 4096;  // 65536 bytes
    void* p = &b16;
    Check(opf::LumenBufferKeepTestChoose(&p, 16, 16384, true) == 65536, "LumenBufferKeep: keeps larger existing capacity");
    Check(opf::LumenBufferKeepTestChoose(&p, 16, 131072, true) == 131072, "LumenBufferKeep: allows growth and records peak");
    Check(opf::LumenBufferKeepTestChoose(&p, 16, 16384, false) == 16384, "LumenBufferKeep: releases under relief");
    Check(opf::LumenBufferKeepTestChoose(&p, 4, 16384, true) == 16384, "LumenBufferKeep: ignores mismatched stride");
    void* np = nullptr;
    Check(opf::LumenBufferKeepTestChoose(&np, 16, 32768, true) == 131072, "LumenBufferKeep: jumps recreated world buffer to peak");
    Check(opf::LumenBufferKeepTestChoose(&np, 16, 4096, true) == 4096, "LumenBufferKeep: leaves tiny/preview buffer unexpanded");
    opf::LumenBufferKeepTestResetPeaks();
    Check(opf::LumenBufferKeepTestChoose(&np, 16, 16384, true) == 16384, "LumenBufferKeep: handles null existing buffer");
}

}  // namespace lbuf
