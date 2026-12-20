#pragma once
// Self-test for LumenCardsFast (render/lumen_cards_fast.cpp): verifies both loop sites inside
// UpdateLumenMeshCards and tests SSE PrimitiveGroup packing bit-for-bit against scalar reference.
#include <cstdint>
#include <cstring>
#include <random>

namespace lcards {

inline void RefPackGroup(const uint8_t* grp, int32_t idx, int32_t* scatterSlot, uint8_t* uploadSlot)
{
    const float* box = reinterpret_cast<const float*>(grp + 0x24);
    float cx = (box[3] + box[0]) * 0.5f;
    float cy = (box[4] + box[1]) * 0.5f;
    float cz = (box[5] + box[2]) * 0.5f;
    float ex = (box[3] - box[0]) * 0.5f;
    float ey = (box[4] - box[1]) * 0.5f;
    float ez = (box[5] - box[2]) * 0.5f;
    int32_t mc = *reinterpret_cast<const int32_t*>(grp + 0x1C);
    int32_t outMc = (mc >= 0) ? mc : -1;
    uint32_t flags = (grp[0x44] != 0 ? 1u : 0u) |
                     (grp[0x45] != 0 ? 2u : 0u) |
                     (grp[0x46] != 0 ? 4u : 0u) |
                     (grp[0x47] != 0 ? 8u : 0u);
    *scatterSlot = idx;
    memcpy(uploadSlot + 0, &cx, 4);
    memcpy(uploadSlot + 4, &cy, 4);
    memcpy(uploadSlot + 8, &cz, 4);
    memcpy(uploadSlot + 12, &outMc, 4);
    memcpy(uploadSlot + 16, &ex, 4);
    memcpy(uploadSlot + 20, &ey, 4);
    memcpy(uploadSlot + 24, &ez, 4);
    memcpy(uploadSlot + 28, &flags, 4);
}

inline void Run(const opf::GameModule& game)
{
    uint32_t mapRva = 0, groupRva = 0;
    const int found = opf::LumenCardsFastTestDiscover(game, &mapRva, &groupRva);
    Check(found == 1, "LumenCardsFast: mapping and primitive-group loops found");
    if (!found) return;
    Check(mapRva == 0x1F42820 && groupRva == 0x1F41EF0,
          "LumenCardsFast: sites at exe+0x1F42820 and exe+0x1F41EF0");

    std::mt19937 rng(20261221);
    std::uniform_real_distribution<float> fdist(-10000.0f, 10000.0f);
    std::uniform_int_distribution<int> idist(-5, 50000);
    int diffs = 0;
    for (int i = 0; i < 2000; ++i) {
        alignas(16) uint8_t grp[80] = {};
        float box[6] = {fdist(rng), fdist(rng), fdist(rng), fdist(rng), fdist(rng), fdist(rng)};
        memcpy(grp + 0x24, box, sizeof(box));
        int32_t mc = idist(rng);
        memcpy(grp + 0x1C, &mc, 4);
        grp[0x44] = static_cast<uint8_t>(rng() & 3);
        grp[0x45] = static_cast<uint8_t>(rng() & 1);
        grp[0x46] = static_cast<uint8_t>(rng() & 1);
        grp[0x47] = static_cast<uint8_t>(rng() & 1);
        int32_t idx = i;

        int32_t sExp = 0, sAct = 0;
        alignas(16) uint8_t uExp[32] = {}, uAct[32] = {};
        RefPackGroup(grp, idx, &sExp, uExp);
        opf::LumenCardsFastTestPackGroup(grp, idx, &sAct, uAct);
        if (sExp != sAct || memcmp(uExp, uAct, 32) != 0) ++diffs;
    }
    Check(diffs == 0, "LumenCardsFast: SSE group packing bit-identical on 2000 cases");
}

}  // namespace lcards
