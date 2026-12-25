/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

static inline bool ukeBacklightInitialReady(int32_t first, int32_t second) {
    return first >= 0 && first <= 2047 && second >= 0 && second <= 2047;
}
static inline uint32_t ukeBacklightLevelForNits(int32_t fixed) {
    // Zero or negative nits turns the LCD backlight completely off (sleep / display blanking).
    if (fixed <= 0) return 0;
    // Aligned with Xiaomi Pad 7 (uke) factory display_id_4630947039571902850.xml screenBrightnessMap shape.
    // CoreBrightness caps the manual SDR slider at DisplayServicesLinearBrightness = 0.667 (~534 nits on kMaxNits=800),
    // reserving 534..800 nits for EDR/outdoor headroom. Map [2..534 nits] -> [40..1750] (~85.5%) and [534..800] -> [1750..2047].
    struct Point { int32_t nits; uint16_t level; };
    static constexpr Point kCurve[] = {
        {   2,   40 },
        {   5,  115 },
        {  12,  260 },
        {  28,  406 },
        {  50,  552 },
        {  82,  699 },
        { 118,  845 },
        { 154,  992 },
        { 204, 1138 },
        { 266, 1285 },
        { 339, 1431 },
        { 423, 1578 },
        { 516, 1724 },
        { 534, 1750 },
        { 600, 1824 },
        { 680, 1914 },
        { 740, 1980 },
        { 800, 2047 },
    };
    const int64_t minF = (int64_t)kCurve[0].nits << 16;
    const int64_t maxF = (int64_t)kCurve[sizeof(kCurve) / sizeof(kCurve[0]) - 1].nits << 16;
    int64_t f = fixed;
    if (f <= minF) return kCurve[0].level;
    if (f >= maxF) return kCurve[sizeof(kCurve) / sizeof(kCurve[0]) - 1].level;
    for (unsigned i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); ++i) {
        const int64_t hiF = (int64_t)kCurve[i].nits << 16;
        if (f <= hiF) {
            const int64_t loF = (int64_t)kCurve[i - 1].nits << 16;
            const int64_t span = hiF - loF;
            const int64_t dLv = (int64_t)kCurve[i].level - (int64_t)kCurve[i - 1].level;
            return (uint32_t)((int64_t)kCurve[i - 1].level + ((f - loF) * dLv + span / 2) / span);
        }
    }
    return 2047u;
}

static inline bool ukeBacklightWakeReady(bool counted, uint32_t flips, uint32_t latches, uint64_t elapsedMs) {
    return counted ? flips >= 2 || latches >= 2 || elapsedMs >= 1500 : elapsedMs >= 600;
}
