// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7675 DPU 9.x Display Backend for Xiaomi Pad 7 (uke, NT36532 3200x2136).
//
// Registers with GopFramebuffer's NativeDpuBackend.h interface and uses the shared
// SM8550 DPU 9.0 kit (Sm8550Dpu9Catalog/Planes/Color/Sync.h) to provide:
//   - 2-LM / 2-pipe (3048x2032, 1524 px/LM, DSC 1.1 762x16, splash 0xb8000000)
//   - Multi-layer SSPP allocation (VIG0..3 + DMA0..5) and SmartDMA v2.5 Multi-Rect
//   - QSEED4 v3.2 scaling, NV12/P010 CSC10, 10-bit l10r, FP16 RGhA
//   - UBWC 4.0 (MDSS+0x58 readback + FDT highest_bank_bit) and per-pipe error counters
//   - Same-layout FetchLayout fast-flip (address + CTL_FLUSH only)
//   - DSPP PCC/GC/IGC/Dither helpers and GPU<->DPU scanout sync (RecoveryDrain,
//     ProofCache, ScanoutWaitCoordinator, DeferredFenceQuery)
//   - VFP-scheduled DSI DCS (DSI_DMA_SCHEDULE_CTRL @ DSI + 0x100)
//
// All MMIO mappings align down to PAGE_SIZE so this driver works identically on
// 16 KiB CPU + 4 KiB GPU hybrid kernels and 4 KiB CPU kernels.

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "NativeDpuBackend.h"
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"
#include "dpu/Sm8550Dpu9Color.h"
#include "dpu/Sm8550Dpu9Sync.h"

#ifndef SHENG_DPU9_HOST_TEST
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#endif

namespace {

constexpr uint32_t kShengPanelWidth  = 3200u;
constexpr uint32_t kShengPanelHeight = 2136u;
constexpr uint8_t  kShengPanelMixers = 2u;
constexpr uint32_t kShengDscSliceW   = 800u;
constexpr uint32_t kShengDscSliceH   = 16u;
constexpr uint64_t kShengSplashBase  = 0xe3940000ull;
constexpr uint32_t kShengDefaultHz   = 120u;
constexpr uint32_t kDsiDmaSchedCtrl  = 0x0100u;

// NT36532E video-mode vertical timing constants (vertical sync + back porch).
constexpr uint32_t kNt36532eVpw = 2u;
constexpr uint32_t kNt36532eVbp = 14u;

// SM8550 DPU 9.0 / MDSS UBWC 4.0 register offsets & bitfields (aligned with
// ianchb/sm8550-mainline: drivers/gpu/drm/msm/registers/display/mdss.xml,
// drivers/gpu/drm/msm/msm_mdss.c, include/linux/soc/qcom/ubwc.h,
// drivers/soc/qcom/ubwc_config.c, drivers/gpu/drm/msm/disp/dpu1/dpu_hw_sspp.c).
constexpr uint32_t kMdssUbwcDecHwVer     = 0x0058u;
constexpr uint32_t kMdssUbwcStaticReg    = 0x0144u;
constexpr uint32_t kMdssUbwcCtrl2Reg     = 0x0150u;
constexpr uint32_t kMdssUbwcPredModeReg  = 0x0154u;
constexpr uint32_t kSsppSwPixExtC0Lr     = 0x0100u;
constexpr uint32_t kSsppSwPixExtC0Tb     = 0x0104u;
constexpr uint32_t kSsppSwPixExtC0Req    = 0x0108u;
constexpr uint32_t kSsppSwPixExtC1Lr     = 0x0110u;
constexpr uint32_t kSsppSwPixExtC1Tb     = 0x0114u;
constexpr uint32_t kSsppSwPixExtC1Req    = 0x0118u;
constexpr uint32_t kSsppSwPixExtC3Lr     = 0x0120u;
constexpr uint32_t kSsppSwPixExtC3Tb     = 0x0124u;
constexpr uint32_t kSsppSwPixExtC3Req    = 0x0128u;
constexpr uint32_t kDpuFetchCfgReset     = 0x00000087u;
constexpr uint32_t kMdpOpBwcEn           = 1u << 0;
constexpr uint32_t kMdpOpPeOverride      = 1u << 31;
constexpr uint32_t kUbwcFetchMode        = 2u << 30;
constexpr uint32_t kUbwcBgraUnpackWzyx   = 0x03010002u;
constexpr uint32_t kUbwcStaticCtrlRgb40  = 1u << 30;
constexpr uint32_t kUbwcErrClearBit      = 1u << 31;

// Mainline msm_mdss_6x_setup_ubwc() encoding for MDSS_UBWC_STATIC (0x144).
constexpr uint32_t encodeMainlineMdssUbwcStatic(uint32_t swizzle, uint32_t hbb,
                                                bool bankSpread, bool macrotile) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return (swizzle & 0x7u) |
           (bankSpread ? (1u << 3) : 0u) |
           ((hbbEnc & 0x7u) << 4) |
           (macrotile ? (1u << 12) : 0u);
}

// Mainline qcom_ubwc_version_tag() encoding for MDSS_UBWC_CTRL_2 (0x150).
// SM8550 uses UBWC 4.0 encoding (ubwc_config.c: ubwc_4_0_hbb16 -> tag 2),
// even though MDSS_UBWC_DEC_HW_VERSION reports a 4.3-capable decoder (0x40030001).
constexpr uint32_t mainlineUbwcCtrl2Tag(uint32_t decHwVer) {
    (void)decHwVer;
    return 2u; // UBWC 4.0
}

// Mainline dpu_hw_sspp.c SSPP_FETCH_CONFIG (0x48) encoding for UBWC fetch.
constexpr uint32_t encodeMainlineFetchConfig(uint32_t hbb) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return kDpuFetchCfgReset | (hbbEnc << 18);
}

extern "C" void syncUbwcDiag(void);
extern "C" void uke_dpu9_sync_pcc_diag(void);
extern "C" uint32_t uke_dpu9_apply_pending_pcc(void);
constexpr uint32_t kSsppRec1SrcSize   = 0x0160u;
constexpr uint32_t kSsppRec1OutSize   = 0x0164u;
constexpr uint32_t kSsppRec1SrcXy     = 0x0168u;
constexpr uint32_t kSsppRec1OutXy     = 0x016cu;
constexpr uint32_t kSsppMultirectOp   = 0x0158u;

// CTL flush bits for Layer Mixers 0..1.
// Note: BIT(31) in CTL_FLUSH is the CTL_INTF_FLUSH summary bit in DPU 9.0
// (dpu_hw_ctl.c); it only clears once CTL_INTF_FLUSH is also written and cleared.
// Setting it without programming CTL_INTF_FLUSH keeps CTL_FLUSH & pendingFlushMask
// permanently non-zero, forcing every direct flip into the 50 ms latch timeout (20 FPS).
constexpr uint32_t kCtlFlushLm0       = 1u << 6;
constexpr uint32_t kCtlFlushLm1       = 1u << 7;
constexpr uint32_t kCtlFlushCtl       = 1u << 17;
constexpr uint32_t kCtlLayerBorderOut = 1u << 24;
constexpr uint32_t kCtlLayerExt4Off   = 0x00b8u; // SM7675 CTL_LAYER_EXT4 (0x0b8..0x0c4); 0x0b0/0x0b4 is NOT LM0/LM1 EXT4!
constexpr uint32_t kSsppQosCtrl       = 0x006cu;
constexpr uint32_t kVbifPhysBase      = 0x0aeb0000u;
constexpr uint32_t kVbifRegionSize    = 0x00002008u;
constexpr uint32_t kVbifReadLimit     = 0x00b0u;
constexpr uint32_t kVbifHalt          = 0x0200u;
constexpr uint32_t kVbifQosRequest    = 0x0550u;
constexpr uint32_t kVbifQosLevel      = 0x0590u;

// MMIO abstraction (real IODeviceMemory in kernel, mock register bank in host tests).
struct MmioOps {
    void *cookie;
    uint32_t (*rdMdss)(void *cookie, uint32_t off);
    void     (*wrMdss)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdMdp)(void *cookie, uint32_t off);
    void     (*wrMdp)(void *cookie, uint32_t off, uint32_t val);
    uint32_t (*rdDsi)(void *cookie, unsigned dsiIdx, uint32_t off);
    void     (*wrDsi)(void *cookie, unsigned dsiIdx, uint32_t off, uint32_t val);
    uint64_t (*nowAbs)(void *cookie);
    uint32_t (*fdtHbb)(void *cookie);
    void     (*barrier)(void *cookie);
};

#ifndef SHENG_DPU9_HOST_TEST
struct MmioRegion {
    OSSharedPtr<IOMemoryMap> map;
    volatile uint8_t *va = nullptr;

    bool mapPhys(uint64_t phys, uint64_t bytes) {
        const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
        const uint64_t offset = phys & pageMask;
        const uint64_t span = (bytes + offset + pageMask) & ~pageMask;
        IODeviceMemory *mem = IODeviceMemory::withRange(phys - offset, span);
        if (!mem) return false;
        map = OSSharedPtr<IOMemoryMap>(mem->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
        mem->release();
        va = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress() + offset) : nullptr;
        return va != nullptr;
    }

    void unmap() {
        map.reset();
        va = nullptr;
    }

    uint32_t rd32(uint32_t off) const {
        return va ? *reinterpret_cast<const volatile uint32_t *>(va + off) : 0u;
    }

    void wr32(uint32_t off, uint32_t val) const {
        if (va) *reinterpret_cast<volatile uint32_t *>(va + off) = val;
    }
};

struct KernelMmio {
    MmioRegion mdss;
    MmioRegion mdp;
    MmioRegion dsi[2];
    MmioRegion vbif;

    bool mapAll() {
        const bool ok = mdss.mapPhys(sm8550_dpu9::kMdssPhysBase, sm8550_dpu9::kMdssRegionSize) &&
                        mdp.mapPhys(sm8550_dpu9::kMdpPhysBase, sm8550_dpu9::kMdpRegionSize) &&
                        dsi[0].mapPhys(sm8550_dpu9::kDsi0PhysBase, 0x1000u) &&
                        dsi[1].mapPhys(sm8550_dpu9::kDsi1PhysBase, 0x1000u);
        if (ok) (void)vbif.mapPhys(kVbifPhysBase, kVbifRegionSize);
        return ok;
    }

    void unmapAll() {
        vbif.unmap();
        dsi[1].unmap();
        dsi[0].unmap();
        mdp.unmap();
        mdss.unmap();
    }
};

KernelMmio gKernelMmio;

uint32_t kRdMdss(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdss.rd32(off); }
void     kWrMdss(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdss.wr32(off, v); }
uint32_t kRdMdp(void *c, uint32_t off) { return static_cast<KernelMmio *>(c)->mdp.rd32(off); }
void     kWrMdp(void *c, uint32_t off, uint32_t v) { static_cast<KernelMmio *>(c)->mdp.wr32(off, v); }
uint32_t kRdDsi(void *c, unsigned i, uint32_t off) { return i < 2u ? static_cast<KernelMmio *>(c)->dsi[i].rd32(off) : 0u; }
void     kWrDsi(void *c, unsigned i, uint32_t off, uint32_t v) { if (i < 2u) static_cast<KernelMmio *>(c)->dsi[i].wr32(off, v); }
uint64_t kNowAbs(void *) { return mach_absolute_time(); }
void     kBarrier(void *) { __asm__ volatile("dsb sy" ::: "memory"); }

uint32_t kFdtHbb(void *) {
    static const char *const kPaths[] = {
        "/soc@0/display-subsystem@ae00000",
        "/soc/display-subsystem@ae00000",
        "/chosen",
    };
    for (const char *path : kPaths) {
        IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
        if (!entry) continue;
        OSData *prop = OSDynamicCast(OSData, entry->getProperty("qcom,highest-bank-bit"));
        if (!prop) prop = OSDynamicCast(OSData, entry->getProperty("highest-bank-bit"));
        uint32_t hbb = 0u;
        if (prop && prop->getLength() == 4u) {
            memcpy(&hbb, prop->getBytesNoCopy(), 4u);
            // FDT cells are big-endian if raw; handle both little and big endian values in 14..16.
            if (hbb < 14u || hbb > 16u) {
                const uint32_t swapped = __builtin_bswap32(hbb);
                if (swapped >= 14u && swapped <= 16u) hbb = swapped;
            }
        }
        entry->release();
        if (hbb >= 14u && hbb <= 16u) return hbb;
    }
    return 0u;
}
#endif

struct Dpu9State {
    MmioOps io{};
    sm8550_dpu9::PanelTopology topo{kShengPanelWidth, kShengPanelHeight, kShengPanelMixers};
    sm8550_dpu9::UbwcConfig ubwc{};
    sm8550_dpu9::UbwcErrorCounters ubwcErrors{};
    sm8550_dpu9::RecoveryDrain recoveryDrain{};
    sm8550_dpu9::ProofCache proofCache{};
    sm8550_dpu9::ScanoutWaitCoordinator waitCoord{};
    sm8550_dpu9::DeferredFenceQuery deferredFence{};

    bool started = false;
    bool blanked = false;
    bool hasLayout = false;
    bool ubwcReady = false;
    uint32_t ubwcPipeMask = 0u;
    uint32_t ubwcDecVer = 0u;
    uint32_t ubwcMdss144 = 0u;
    uint32_t ubwcCtrl2 = 0u;
    uint32_t ubwcPred = 0u;
    uint32_t refreshHz = kShengDefaultHz;
    uint32_t defaultBgraFmt = 0x237ffu;
    uint32_t defaultBgraPat = 0x03020001u;
    uint32_t pendingFlushMask = 0u;
    uint64_t splashBase = kShengSplashBase;
    uint32_t dscSliceW = kShengDscSliceW;
    uint32_t dscSliceH = kShengDscSliceH;

    native_dpu::FetchLayout lastLayout{};
    sm8550_dpu9::rm::Plan lastPlan{};
    native_dpu::SurfaceKey liveKeys[native_dpu::kMaxLayers]{};
    uint32_t liveKeyCount = 0u;
    native_dpu::SurfaceKey stagedKeys[native_dpu::kMaxLayers]{};
    uint32_t stagedKeyCount = 0u;

    // Telemetry counters for diagnostics.
    uint32_t presents = 0u;
    uint32_t fastFlips = 0u;
    uint32_t fullPrograms = 0u;
    uint32_t latches = 0u;
    uint32_t ubwcFlips = 0u;
    uint32_t vfpDcsCount = 0u;
    uint32_t lastDsiSched = 0u;
    uint32_t dmaVbifPrepared = 0u;
    uint32_t dmaVbifErrors = 0u;
    uint32_t lastFetchActive = 0x00030000u;
    uint32_t bootCtlB0 = 0u;
    uint32_t bootCtlB4 = 0u;
    uint32_t bootCtlE4 = 0u;
    uint32_t bootCtlE8 = 0u;
    uint32_t bootCtlF4 = 0u;
    uint32_t bootCtlTop = 0u;
    uint32_t bootCtl0[84]{};
    uint32_t bootCtl1[84]{};
    bool ctlFlushTestDone = false;
    int32_t lastCurMode = -1;
};

Dpu9State gDpu9;

extern "C" volatile int32_t native_dpu9_dma_test;
extern "C" volatile int32_t native_dpu9_cur_mode;
#ifndef SHENG_DPU9_HOST_TEST
extern "C" uint32_t native_ufs_dpu_live(unsigned reg) __attribute__((weak_import));
#endif

static void prepareDmaPipeVbif(Dpu9State &st, unsigned pipe) {
    if (sm8550_dpu9::rm::isVig(pipe) || pipe >= sm8550_dpu9::kPipeCount) return;
    const uint32_t bit = 1u << pipe;
    if (st.dmaVbifPrepared & bit) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gKernelMmio.vbif.va || !gKernelMmio.mdp.va) {
        st.dmaVbifErrors |= bit;
        return;
    }
    // SM7675 live.dts qcom,sde-sspp-xin-id: VIG0=0, VIG1=4, DMA0=1, DMA1=5, DMA2=9, DMA3=13, DMA4=14.
    static constexpr uint8_t kDmaXin[6] = {1u, 5u, 9u, 13u, 14u, 14u};
    const unsigned dmaIdx = pipe - sm8550_dpu9::kVigCount;
    const unsigned xin = kDmaXin[dmaIdx];
    const uint32_t xinBit = 1u << xin;
    const uint32_t ver = gKernelMmio.vbif.rd32(0u);
    const uint32_t halt = gKernelMmio.vbif.rd32(kVbifHalt);
    if (!ver || ver == ~0u || (halt & xinBit)) {
        st.dmaVbifErrors |= bit;
        return;
    }
    const uint32_t pipeBase = sm8550_dpu9::ssppBase(pipe);
    const uint32_t oldClk = gKernelMmio.mdp.rd32(pipeBase + 0x330u);
    gKernelMmio.mdp.wr32(pipeBase + 0x330u, oldClk | 1u);
    st.io.barrier(st.io.cookie);

    const uint32_t limReg = kVbifReadLimit + (xin / 4u) * 4u;
    const uint32_t limShift = (xin % 4u) * 8u;
    const uint32_t limMask = 0xffu << limShift;
    const uint32_t oldLim = gKernelMmio.vbif.rd32(limReg);
    if ((oldLim & limMask) != (0x28u << limShift)) {
        gKernelMmio.vbif.wr32(limReg, (oldLim & ~limMask) | (0x28u << limShift));
        gKernelMmio.vbif.wr32(kVbifHalt, gKernelMmio.vbif.rd32(kVbifHalt) | xinBit);
        st.io.barrier(st.io.cookie);
        bool halted = false;
        for (unsigned i = 0; i < 400u; ++i) {
            if (gKernelMmio.vbif.rd32(kVbifHalt + 4u) & (xinBit << 16)) {
                halted = true;
                break;
            }
            IODelay(10);
        }
        gKernelMmio.vbif.wr32(kVbifHalt, gKernelMmio.vbif.rd32(kVbifHalt) & ~xinBit);
        st.io.barrier(st.io.cookie);
        if (!halted) {
            gKernelMmio.vbif.wr32(limReg, oldLim);
            gKernelMmio.mdp.wr32(pipeBase + 0x330u, oldClk);
            st.dmaVbifErrors |= bit;
            return;
        }
    }
    static constexpr uint8_t kRtPrio[8] = {4u, 4u, 5u, 5u, 5u, 5u, 5u, 6u};
    const uint32_t qosShift = (xin % 8u) * 4u;
    const uint32_t qosMask = 7u << qosShift;
    const uint32_t qosWordOff = (xin >= 8u) ? 4u : 0u;
    static constexpr uint32_t kQosBases[2] = {kVbifQosRequest, kVbifQosLevel};
    for (uint32_t qbase : kQosBases) {
        for (unsigned p = 0; p < 8u; ++p) {
            const uint32_t reg = qbase + p * 8u + qosWordOff;
            const uint32_t cur = gKernelMmio.vbif.rd32(reg);
            gKernelMmio.vbif.wr32(reg, (cur & ~qosMask) | (uint32_t(kRtPrio[p]) << qosShift));
        }
    }
    st.io.barrier(st.io.cookie);
    gKernelMmio.mdp.wr32(pipeBase + 0x330u, oldClk);
    st.io.barrier(st.io.cookie);
    st.dmaVbifPrepared |= bit;
#else
    st.dmaVbifPrepared |= bit;
#endif
}

static void convertLayers(const native_dpu::LayerDesc *layers, uint32_t count,
                          bool active[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::Geometry geom[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::Video video[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::UbwcSurface ubwc[sm8550_dpu9::kMaxLayers],
                          sm8550_dpu9::rm::LayerCaps caps[sm8550_dpu9::kMaxLayers]) {
    const uint32_t n = count < sm8550_dpu9::kMaxLayers ? count : sm8550_dpu9::kMaxLayers;
    for (uint32_t i = 0; i < sm8550_dpu9::kMaxLayers; ++i) {
        active[i] = false;
        geom[i] = {};
        video[i] = {};
        ubwc[i] = {};
        caps[i] = {false};
    }
    for (uint32_t i = 0; i < n; ++i) {
        const auto &L = layers[i];
        active[i] = L.active;
        if (!L.active) continue;
        geom[i] = {L.geom.sx, L.geom.sy, L.geom.sw, L.geom.sh,
                   L.geom.dx, L.geom.dy, L.geom.dw, L.geom.dh};
        video[i] = {L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                    L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
        ubwc[i] = {L.ubwc.active, L.ubwc.pixelOffset, L.ubwc.pixelPitch, L.ubwc.flagPitch, L.ubwc.totalBytes};
        // Keep single-layer full-screen scanout (count == 1) on the same 2-pipe VIG0+VIG1
        // topology for both linear and UBWC 4.0 frames so linear<->UBWC transitions during
        // boot progress never tear down/rebuild SmartDMA pipes mid-stream.
        const bool isRgbSingle = (count > 1u) && !L.video.enabled() && L.format != native_dpu::kFmtRgba16f && !L.ubwc.active;
        caps[i] = {L.mrEligible && isRgbSingle && !geom[i].scaled()};
    }
}

static int findCursorLayerIdx(const native_dpu::LayerDesc *layers, uint32_t count) {
    if (!layers || count < 2u) return -1;
    for (int i = int(count) - 1; i >= 1; --i) {
        const auto &L = layers[i];
        if (!L.active || L.ubwc.active || L.video.enabled() || L.geom.scaled()) continue;
        if (L.geom.dw > 0u && L.geom.dh > 0u && L.geom.dw <= 512u && L.geom.dh <= 512u) {
            return i;
        }
    }
    return -1;
}

// SM7675 real hardware pipe inventory:
//   - VIG0 (0), VIG1 (1) only (NO VIG2/VIG3 on SM7675).
//   - DMA0 (4), DMA2 (6), DMA3 (7), DMA4 (8) (avoid DMA1/pipe 5 per r51; NO DMA5/pipe 9).
// Reserves DMA0 for unsplit Source-Split hardware cursor (curMode == 3) so a 3-layer frame
// deterministically maps Layer 0 -> VIG0+VIG1, Layer 1 Overlay -> DMA2(+DMA3), Cursor -> DMA0.
static bool sanitizeSm7675Plan(const native_dpu::LayerDesc *layers, uint32_t count,
                               int32_t curMode, int32_t dmaTest,
                               sm8550_dpu9::rm::Plan &plan, int *outCursorLayer) {
    const int curIdx = (dmaTest == 0) ? findCursorLayerIdx(layers, count) : -1;
    if (outCursorLayer) *outCursorLayer = curIdx;

    if (dmaTest == 0 && curMode == 3 && curIdx > 0) {
        unsigned firstCur = plan.count;
        for (unsigned i = 0; i < plan.count; ++i) {
            if (int(plan.items[i].layer) != curIdx) continue;
            if (firstCur == plan.count) {
                firstCur = i;
                plan.items[i].slice = 0u;
                plan.items[i].pipe = 4u; // DMA0
                plan.items[i].rect = 0u;
                plan.items[i].mrMode = sm8550_dpu9::rm::kSolo;
                plan.items[i].ox0 = uint16_t(layers[curIdx].geom.dx);
                plan.items[i].ox1 = uint16_t(layers[curIdx].geom.dx + layers[curIdx].geom.dw);
                plan.items[i].oy0 = uint16_t(layers[curIdx].geom.dy);
                plan.items[i].oy1 = uint16_t(layers[curIdx].geom.dy + layers[curIdx].geom.dh);
            } else {
                for (unsigned j = i + 1u; j < plan.count; ++j)
                    plan.items[j - 1u] = plan.items[j];
                --plan.count;
                --i;
            }
        }
    }

    // Reject non-existent SM7675 VIG2/VIG3 and UBWC on non-VIG pipes.
    uint32_t usedPipes = 0u;
    const bool reserveDma0ForCursor = (dmaTest == 0 && curMode == 3 && curIdx > 0);
    if (reserveDma0ForCursor) usedPipes |= (1u << 4u);

    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &a = plan.items[i];
        if (a.layer >= count || !layers[a.layer].active) return false;
        if (a.pipe == 2u || a.pipe == 3u) return false; // SM7675 has only VIG0/VIG1
        if (sm8550_dpu9::rm::isVig(a.pipe)) {
            if (a.rect == 0u) usedPipes |= (1u << a.pipe);
        } else {
            if (layers[a.layer].ubwc.active) return false; // UBWC stays strictly on VIG0/VIG1
        }
    }

    // Remap DMA pipes onto SM7675 safe DMA set {DMA0(4), DMA2(6), DMA3(7), DMA4(8)} (skip DMA1/DMA5).
    static constexpr uint8_t kSafeDmaOrder[4] = {4u, 6u, 7u, 8u};
    static constexpr uint8_t kSafeDmaNoCur[3] = {6u, 7u, 8u};
    uint8_t dmaMap[sm8550_dpu9::kPipeCount];
    for (unsigned p = 0; p < sm8550_dpu9::kPipeCount; ++p) dmaMap[p] = 0xffu;

    for (unsigned i = 0; i < plan.count; ++i) {
        auto &a = plan.items[i];
        if (sm8550_dpu9::rm::isVig(a.pipe)) continue;
        if (reserveDma0ForCursor && int(a.layer) == curIdx) {
            a.pipe = 4u;
            continue;
        }
        if (dmaTest != 0) continue; // preserve A/B lab pipe choices
        const uint8_t orig = a.pipe;
        if (orig < sm8550_dpu9::kPipeCount && dmaMap[orig] != 0xffu) {
            a.pipe = dmaMap[orig];
            continue;
        }
        const uint8_t *pool = reserveDma0ForCursor ? kSafeDmaNoCur : kSafeDmaOrder;
        const unsigned poolLen = reserveDma0ForCursor ? 3u : 4u;
        uint8_t chosen = 0xffu;
        // Prefer keeping original pipe if it is already in the safe pool and unused.
        for (unsigned k = 0; k < poolLen; ++k) {
            if (pool[k] == orig && !(usedPipes & (1u << orig))) {
                chosen = orig;
                break;
            }
        }
        if (chosen == 0xffu) {
            for (unsigned k = 0; k < poolLen; ++k) {
                if (!(usedPipes & (1u << pool[k]))) {
                    chosen = pool[k];
                    break;
                }
            }
        }
        if (chosen == 0xffu) return false;
        usedPipes |= (1u << chosen);
        if (orig < sm8550_dpu9::kPipeCount) dmaMap[orig] = chosen;
        a.pipe = chosen;
    }

    uint32_t finalMask = 0u;
    for (unsigned i = 0; i < plan.count; ++i) finalMask |= (1u << plan.items[i].pipe);
    plan.pipeMask = finalMask;
    return true;
}

static bool validateAndPlan(const Dpu9State &st, const native_dpu::LayerDesc *layers, uint32_t count,
                            sm8550_dpu9::rm::Plan &plan, int *outCursorLayer = nullptr) {
    if (!layers || !count || count > native_dpu::kMaxLayers) return false;
    bool active[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::Geometry geom[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::Video video[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::UbwcSurface ubwc[sm8550_dpu9::kMaxLayers];
    sm8550_dpu9::rm::LayerCaps caps[sm8550_dpu9::kMaxLayers];
    convertLayers(layers, count, active, geom, video, ubwc, caps);

    for (uint32_t i = 0; i < count; ++i) {
        if (!layers[i].active) continue;
        const auto &L = layers[i];
        if (!L.iova) return false;
        if (L.video.enabled()) {
            if (!sm8550_dpu9::isVideoFourcc(L.format)) return false;
            sm8550_dpu9::Qseed4Config qcfg{};
            if (!sm8550_dpu9::computeQseed4Config(L.geom.sw, L.geom.sh, L.geom.dw, L.geom.dh, true, qcfg))
                return false;
        } else {
            sm8550_dpu9::PixelFormat pf{};
            if (!sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf))
                return false;
            if (L.ubwc.active) {
                if (!sm8550_dpu9::ubwcCovers(L.ubwc.totalBytes, L.ubwc.pixelOffset, L.ubwc.pixelPitch,
                                             L.ubwc.flagPitch, uint64_t(L.geom.sx) + L.geom.sw,
                                             uint64_t(L.geom.sy) + L.geom.sh))
                    return false;
            } else if (!L.stride || L.stride < L.geom.sw * pf.bpp) {
                return false;
            }
            if (geom[i].scaled()) {
                sm8550_dpu9::Qseed4Config qcfg{};
                if (!sm8550_dpu9::computeQseed4Config(L.geom.sw, L.geom.sh, L.geom.dw, L.geom.dh, false, qcfg))
                    return false;
            }
        }
    }
    if (!sm8550_dpu9::rm::allocate(st.topo, active, geom, video, caps, true, true, plan))
        return false;
    const int32_t dmaTest = __atomic_load_n(&native_dpu9_dma_test, __ATOMIC_ACQUIRE);
    const int32_t curMode = __atomic_load_n(&native_dpu9_cur_mode, __ATOMIC_ACQUIRE);
    return sanitizeSm7675Plan(layers, count, curMode, dmaTest, plan, outCursorLayer);
}

static void programPipeAddresses(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                                 const native_dpu::LayerDesc &L) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    if (L.video.enabled()) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.video.yBase);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, L.iova + L.video.uvBase);
    } else if (L.ubwc.active) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
    } else {
        const uint32_t addrReg = (a.rect == 0u) ? sm8550_dpu9::kSsppSrc0Addr : sm8550_dpu9::kSsppSrc1Addr;
        st.io.wrMdp(st.io.cookie, base + addrReg, L.iova);
    }
}

static void programPipeFull(Dpu9State &st, const sm8550_dpu9::rm::Assign &a,
                            const native_dpu::LayerDesc &L, bool useGlobalOutX = false) {
    const uint32_t base = sm8550_dpu9::ssppBase(a.pipe);
    const uint32_t sliceW = st.topo.sliceWidth();
    const uint32_t outW = uint32_t(a.ox1 - a.ox0);
    const uint32_t outH = uint32_t(a.oy1 - a.oy0);
    const uint32_t lmX = useGlobalOutX ? uint32_t(a.ox0) : (a.ox0 - uint32_t(a.slice) * sliceW);
    const uint32_t lmY = a.oy0;

    // Proportional source crop for multi-LM horizontal split.
    const uint32_t srcRelX = L.geom.dw ? uint32_t((uint64_t(a.ox0 - L.geom.dx) * L.geom.sw) / L.geom.dw) : 0u;
    const uint32_t srcW = L.geom.dw ? uint32_t((uint64_t(outW) * L.geom.sw) / L.geom.dw) : outW;
    const uint32_t srcH = L.geom.sh;
    const uint32_t srcX = L.geom.sx + srcRelX;
    const uint32_t srcY = L.geom.sy;

    if (a.rect == 0u) {
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcSize,    (srcH << 16) | srcW);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcImgSize, ((L.geom.sy + L.geom.sh) << 16) | (L.geom.sx + L.geom.sw));
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcXy,      (srcY << 16) | srcX);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutSize,    (outH << 16) | outW);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppOutXy,      (lmY << 16) | lmX);

        uint32_t opMode = 0u;
        if (L.video.enabled()) {
            const sm8550_dpu9::Video v{L.video.yBase, L.video.uvBase, L.video.yPitch, L.video.uvPitch,
                                       L.video.bytes, L.video.matrix, L.video.tenBit, L.video.fullRange, L.video.transfer};
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, (v.uvPitch << 16) | v.yPitch);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, sm8550_dpu9::encodeVideoSrcFormat(v));
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, 0x03020001u);

            const auto csc = sm8550_dpu9::encodeCsc10Regs(v);
            st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10Offset, csc.opMode);
            for (unsigned j = 0; j < 5u; ++j)
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppCsc10CoeffBase + j * 4u, csc.coeff[j]);
        } else {
            sm8550_dpu9::PixelFormat pf{};
            (void)sm8550_dpu9::decodePixelFormat(L.format, 0u, st.defaultBgraFmt, st.defaultBgraPat, pf);
            const uint32_t pBit = 1u << a.pipe;
            if (L.ubwc.active) {
                // Mainline dpu_hw_sspp.c (UBWC 4.0 RGB + WZYX unpack).
                const uint32_t reqSize = (srcH << 16) | srcW;
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc0Addr, L.iova + L.ubwc.pixelOffset);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, L.iova);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.ubwc.pixelPitch);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, L.ubwc.flagPitch);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat | kUbwcFetchMode);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, kUbwcBgraUnpackWzyx);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, kUbwcStaticCtrlRgb40);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig,
                            encodeMainlineFetchConfig(st.ubwc.highestBankBit));
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Req, reqSize);
                opMode |= kMdpOpBwcEn | kMdpOpPeOverride;
                st.ubwcPipeMask |= pBit;
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
            } else {
                prepareDmaPipeVbif(st, a.pipe);
                const uint32_t reqSize = (srcH << 16) | srcW;
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc1Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc2Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrc3Addr, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcStaticCtrl, 0u);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFetchConfig, kDpuFetchCfgReset);
                if (!sm8550_dpu9::rm::isVig(a.pipe)) {
                    // OEM SM7675 linear DMA QoS & non-secure solo setup (verified in UkeUsbBoard.cpp).
                    st.io.wrMdp(st.io.cookie, base + 0x040u, 0u);
                    st.io.wrMdp(st.io.cookie, base + 0x0b4u, 0u);
                    st.io.wrMdp(st.io.cookie, base + 0x134u, 0u);
                    st.io.wrMdp(st.io.cookie, base + 0x170u, 0u);
                    st.io.wrMdp(st.io.cookie, base + 0x060u, 0xffffu);
                    st.io.wrMdp(st.io.cookie, base + 0x064u, 0xfff0u);
                    st.io.wrMdp(st.io.cookie, base + kSsppQosCtrl, 1u);
                    st.io.wrMdp(st.io.cookie, base + 0x070u, st.io.rdMdp(st.io.cookie, base + 0x070u) & ~0xfu);
                    st.io.wrMdp(st.io.cookie, base + 0x074u, 0x44556666u);
                    st.io.wrMdp(st.io.cookie, base + 0x078u, 0x00112233u);
                } else {
                    st.io.wrMdp(st.io.cookie, base + kSsppQosCtrl, 1u);
                }
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcFormat, pf.srcFormat);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcUnpackPat, pf.unpackPattern);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride0, L.stride);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC0Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC1Req, reqSize);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Lr, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Tb, 0u);
                st.io.wrMdp(st.io.cookie, base + kSsppSwPixExtC3Req, reqSize);
                opMode |= kMdpOpPeOverride;
                if (st.ubwcPipeMask & pBit) {
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
                    st.ubwcPipeMask &= ~pBit;
                }
            }
            if (pf.isFp16) {
                const auto srcTr = static_cast<sm8550_dpu9::Transfer>(L.transfer);
                const uint32_t fpOp = sm8550_dpu9::fp16OpMode(srcTr, sm8550_dpu9::Transfer::Sdr);
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppFp16Rec0Offset, fpOp);
            }
        }
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcOpMode, opMode);

        // QSEED4 v3.2 programming on VIG pipes.
        if (sm8550_dpu9::rm::isVig(a.pipe)) {
            sm8550_dpu9::Qseed4Config qcfg{};
            if (sm8550_dpu9::computeQseed4Config(srcW, srcH, outW, outH, L.video.enabled(), qcfg)) {
                st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4OpMode, qcfg.opMode);
                if (qcfg.enabled) {
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x10u, qcfg.phaseStepX);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x14u, qcfg.phaseStepY);
                    st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppQseed4Offset + 0x20u, (qcfg.preloadY << 16) | qcfg.preloadX);
                }
            }
        }
        // SmartDMA Multi-Rect mode control.
        const uint32_t mrCtl = (a.mrMode == sm8550_dpu9::rm::kParallel) ? 0x1u :
                               (a.mrMode == sm8550_dpu9::rm::kTimeMx)   ? 0x3u : 0x0u;
        st.io.wrMdp(st.io.cookie, base + kSsppMultirectOp, mrCtl);
    } else {
        // SmartDMA REC1 secondary rectangle.
        st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcSize, (srcH << 16) | srcW);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1SrcXy,   (srcY << 16) | srcX);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1OutSize, (outH << 16) | outW);
        st.io.wrMdp(st.io.cookie, base + kSsppRec1OutXy,   (lmY << 16) | lmX);
        st.io.wrMdp(st.io.cookie, base + sm8550_dpu9::kSsppSrcYstride1, L.stride);
    }

    programPipeAddresses(st, a, L);
}

static void programCtl0Mixers(Dpu9State &st, const sm8550_dpu9::rm::Plan &plan, bool blank,
                              uint32_t extraFlushMask = 0u) {
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    uint32_t fetchActive = 0u;
    uint32_t flushMask = kCtlFlushLm0 | kCtlFlushLm1;

    // SM7675 dual-LM panel boots with LM1_OP_MODE BIT(31) = SPLIT_LEFT_RIGHT (Source Split).
    // In Source Split mode, UEFI programs the identical union of all pipes (e.g. 0x0100002d =
    // BORDER_OUT | VIG0@st5 | VIG1@st5) into BOTH CTL_LAYER0 and CTL_LAYER1; splitting them
    // into 0x01000005 / 0x01000028 blanks the right half as soon as BIT(17) CTL_FLUSH_CTL latches.
    const bool splitPair = (st.topo.mixers == 2u) &&
        ((st.io.rdMdp(st.io.cookie, sm8550_dpu9::lmBase(1u)) & 0x80000000u) != 0u);

    uint32_t unionExt[5] = {};
    unionExt[0] = kCtlLayerBorderOut;
    if (splitPair && !blank) {
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, unionExt);
        }
    }

    for (unsigned s = 0; s < st.topo.mixers; ++s) {
        uint32_t ext[5] = {};
        ext[0] = kCtlLayerBorderOut;
        // Always keep Layer Mixer border color pure black so format/pipe transitions never flash white.
        const uint32_t lm = sm8550_dpu9::lmBase(s);
        st.io.wrMdp(st.io.cookie, lm + sm8550_dpu9::kLmBorderColor0, 0u);
        st.io.wrMdp(st.io.cookie, lm + sm8550_dpu9::kLmBorderColor1, 0u);
        if (!blank) {
            for (unsigned i = 0; i < plan.count; ++i) {
                const auto &a = plan.items[i];
                if (splitPair) {
                    if (a.stage >= 2u && a.stage <= 12u) {
                        const uint32_t blendOff = 0x20u + uint32_t(a.stage - 2u) * 0x18u;
                        st.io.wrMdp(st.io.cookie, lm + blendOff, (a.layer == 0u) ? 0x00000400u : 0x00000600u);
                        st.io.wrMdp(st.io.cookie, lm + blendOff + 4u, 0x00ff0000u);
                    }
                    if (a.slice == s) {
                        fetchActive |= sm8550_dpu9::rm::fetchActiveBit(a.pipe);
                        flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
                    }
                } else {
                    if (a.slice != s) continue;
                    sm8550_dpu9::rm::encodeStage(a.pipe, a.rect, a.stage, ext);
                    // Configure Layer Mixer blend op for each active stage (stage 2..12 -> BLEND0..10 at +0x20 + idx*0x18).
                    // Base layer (layer 0) uses opaque overwrite (0x400); overlay/cursor layers (layer > 0) use
                    // premultiplied alpha over background (0x600, FG_ALPHA_CONST | BG_ALPHA_FG_PIXEL | BG_INV_ALPHA).
                    if (a.stage >= 2u && a.stage <= 12u) {
                        const uint32_t blendOff = 0x20u + uint32_t(a.stage - 2u) * 0x18u;
                        st.io.wrMdp(st.io.cookie, lm + blendOff, (a.layer == 0u) ? 0x00000400u : 0x00000600u);
                        st.io.wrMdp(st.io.cookie, lm + blendOff + 4u, 0x00ff0000u);
                    }
                    fetchActive |= sm8550_dpu9::rm::fetchActiveBit(a.pipe);
                    flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
                }
            }
        }
        const uint32_t *wext = splitPair ? unionExt : ext;
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayer0 + s * 4u,    wext[0]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt0 + s * 4u, wext[1]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt1 + s * 4u, wext[2]);
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlLayerExt2 + s * 4u, wext[3]);
        st.io.wrMdp(st.io.cookie, ctl + kCtlLayerExt4Off + s * 4u,           wext[4]);
    }

    if (fetchActive != st.lastFetchActive) {
        flushMask |= kCtlFlushCtl;
        st.lastFetchActive = fetchActive;
    }
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFetchPipeActive, fetchActive);
    st.io.barrier(st.io.cookie);
    st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlFlush, flushMask | extraFlushMask);
    st.io.barrier(st.io.cookie);
    st.pendingFlushMask = flushMask;
}

static bool dpu9Start(void *ctx, uint32_t width, uint32_t height, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return false;
    if (!width) width = kShengPanelWidth;
    if (!height) height = kShengPanelHeight;
    const uint8_t mixers = (width >= 2048u && (width % 2u) == 0u) ? 2u : 1u;
    const sm8550_dpu9::PanelTopology topo{width, height, mixers};
    if (!topo.valid()) return false;

#ifndef SHENG_DPU9_HOST_TEST
    if (!st->io.rdMdp) {
        if (!gKernelMmio.mapAll()) return false;
        st->io = {&gKernelMmio, kRdMdss, kWrMdss, kRdMdp, kWrMdp, kRdDsi, kWrDsi, kNowAbs, kFdtHbb, kBarrier};
    }
#else
    if (!st->io.rdMdp) return false;
#endif

    st->topo = topo;
    st->refreshHz = (hz == 60u || hz == 90u || hz == 120u || hz == 144u) ? hz : kShengDefaultHz;
    const uint32_t decVer = st->io.rdMdss(st->io.cookie, kMdssUbwcDecHwVer);
    const uint32_t fdtHbb = st->io.fdtHbb ? st->io.fdtHbb(st->io.cookie) : 0u;
    // Match ianchb/sm8550-mainline ubwc_config.c (sm8550 = ubwc_4_0_hbb16) and GpuPowerProbe.cpp (hbb=16).
    const uint32_t hbb = (fdtHbb >= 14u && fdtHbb <= 16u) ? fdtHbb : sm8550_dpu9::kUbwcDefaultHbb;
    st->ubwc = {sm8550_dpu9::kUbwcVersion, hbb, sm8550_dpu9::kUbwcDefaultSwizzle, 1u, 1u, sm8550_dpu9::kUbwcMinAccLength};
    st->ubwcErrors.reset();
    st->ubwcReady = false;
    st->ubwcPipeMask = 0u;
    st->ubwcDecVer = decVer;
    st->ubwcMdss144 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
    st->ubwcCtrl2 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
    st->ubwcPred = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);

    // Configure global MDSS UBWC 4.0 decoder registers per mainline msm_mdss_6x_setup_ubwc()
    // with readback verification and rollback on mismatch.
    if ((decVer >> 24) == 0x40u) {
        const uint32_t bootRegs[3] = {st->ubwcMdss144, st->ubwcCtrl2, st->ubwcPred};
        const uint32_t targetRegs[3] = {
            encodeMainlineMdssUbwcStatic(st->ubwc.swizzle, hbb, true, true),
            mainlineUbwcCtrl2Tag(decVer),
            1u,
        };
        const bool alreadyOk = (bootRegs[0] == targetRegs[0] &&
                                bootRegs[1] == targetRegs[1] &&
                                bootRegs[2] == targetRegs[2]);
        if (alreadyOk) {
            st->ubwcReady = true;
        } else {
            st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, targetRegs[0]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, targetRegs[1]);
            st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, targetRegs[2]);
            st->io.barrier(st->io.cookie);
            const uint32_t rb0 = st->io.rdMdss(st->io.cookie, kMdssUbwcStaticReg);
            const uint32_t rb1 = st->io.rdMdss(st->io.cookie, kMdssUbwcCtrl2Reg);
            const uint32_t rb2 = st->io.rdMdss(st->io.cookie, kMdssUbwcPredModeReg);
            if (rb0 == targetRegs[0] && rb1 == targetRegs[1] && rb2 == targetRegs[2]) {
                st->ubwcMdss144 = rb0;
                st->ubwcCtrl2 = rb1;
                st->ubwcPred = rb2;
                st->ubwcReady = true;
            } else {
                st->io.wrMdss(st->io.cookie, kMdssUbwcStaticReg, bootRegs[0]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcCtrl2Reg, bootRegs[1]);
                st->io.wrMdss(st->io.cookie, kMdssUbwcPredModeReg, bootRegs[2]);
                st->io.barrier(st->io.cookie);
            }
        }
    }

    // Capture bootloader's live VIG0 BGRA format/unpack pattern if valid.
    const uint32_t liveFmt = st->io.rdMdp(st->io.cookie, sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcFormat);
    const uint32_t livePat = st->io.rdMdp(st->io.cookie, sm8550_dpu9::vigBase(0u) + sm8550_dpu9::kSsppSrcUnpackPat);
    if (liveFmt) st->defaultBgraFmt = liveFmt;
    if (livePat) st->defaultBgraPat = livePat;

    // Ensure LM border colors start pure black so first-frame UBWC/pipe transitions never flash white.
    for (unsigned s = 0; s < topo.mixers && s < 2u; ++s) {
        const uint32_t lm = sm8550_dpu9::lmBase(s);
        st->io.wrMdp(st->io.cookie, lm + sm8550_dpu9::kLmBorderColor0, 0u);
        st->io.wrMdp(st->io.cookie, lm + sm8550_dpu9::kLmBorderColor1, 0u);
    }

    // Record counters on every start/present/latch so BootLog always reflects live state.
    st->started = true;
    st->blanked = false;
    st->hasLayout = false;
    st->pendingFlushMask = 0u;
    st->dmaVbifPrepared = 0u;
    st->dmaVbifErrors = 0u;
    const uint32_t ctl0 = sm8550_dpu9::ctlBase(0u);
    st->lastFetchActive = st->io.rdMdp(st->io.cookie, ctl0 + sm8550_dpu9::kCtlFetchPipeActive);
    st->bootCtlTop = st->io.rdMdp(st->io.cookie, ctl0 + 0x014u);
    st->bootCtlB0  = st->io.rdMdp(st->io.cookie, ctl0 + 0x0b0u);
    st->bootCtlB4  = st->io.rdMdp(st->io.cookie, ctl0 + 0x0b4u);
    st->bootCtlE4  = st->io.rdMdp(st->io.cookie, ctl0 + 0x0e4u);
    st->bootCtlE8  = st->io.rdMdp(st->io.cookie, ctl0 + 0x0e8u);
    st->bootCtlF4  = st->io.rdMdp(st->io.cookie, ctl0 + 0x0f4u);
    for (unsigned i = 0; i < 84u; ++i) {
        st->bootCtl0[i] = st->io.rdMdp(st->io.cookie, 0x15000u + i * 4u);
        st->bootCtl1[i] = st->io.rdMdp(st->io.cookie, 0x16000u + i * 4u);
    }
    st->ctlFlushTestDone = false;
    syncUbwcDiag();
    uke_dpu9_sync_pcc_diag();
    return true;
}

static void dpu9Stop(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st) return;
    st->started = false;
    st->hasLayout = false;
    st->ubwcReady = false;
    st->ubwcPipeMask = 0u;
    st->pendingFlushMask = 0u;
    for (unsigned i = 0; i < native_dpu::kMaxLayers; ++i) st->waitCoord.setLiveSlot(i, 0u);
    st->liveKeyCount = 0u;
    st->stagedKeyCount = 0u;
#ifndef SHENG_DPU9_HOST_TEST
    if (st->io.cookie == &gKernelMmio) {
        gKernelMmio.unmapAll();
        st->io = {};
    }
#endif
}

static bool dpu9CanScanout(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    bool anyActive = false;
    for (uint32_t i = 0u; i < layerCount && layers; ++i) {
        if (layers[i].active) { anyActive = true; break; }
    }
    if (!anyActive) return true; // 0-layer solid-background frame supported via LM border color
    sm8550_dpu9::rm::Plan plan{};
    return validateAndPlan(*st, layers, layerCount, plan);
}

static bool dpu9PresentImpl(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                            uint32_t backgroundArgb, bool fastFlip, uint64_t *outLatchHint) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;

    bool anyActive = false;
    for (uint32_t i = 0u; i < layerCount && layers; ++i) {
        if (layers[i].active) { anyActive = true; break; }
    }
    if (!anyActive) {
        uint32_t c0 = 0u, c1 = 0u;
        sm8550_dpu9::packBorderColor(backgroundArgb, c0, c1);
        for (unsigned s = 0u; s < st->topo.mixers && s < 2u; ++s) {
            const uint32_t lm = sm8550_dpu9::lmBase(s);
            st->io.wrMdp(st->io.cookie, lm + sm8550_dpu9::kLmBorderColor0, c0);
            st->io.wrMdp(st->io.cookie, lm + sm8550_dpu9::kLmBorderColor1, c1);
        }
        sm8550_dpu9::rm::Plan emptyPlan{};
        programCtl0Mixers(*st, emptyPlan, true);
        st->lastPlan = emptyPlan;
        st->lastLayout = native_dpu::FetchLayout::fromLayers(layers, layerCount, backgroundArgb);
        st->hasLayout = true;
        st->blanked = false;
        st->stagedKeyCount = 0u;
        ++st->presents;
        if (outLatchHint && st->io.nowAbs) *outLatchHint = st->io.nowAbs(st->io.cookie);
        syncUbwcDiag();
        return true;
    }

    native_dpu::LayerDesc synth[3]{};
    const int32_t dmaTest = __atomic_load_n(&native_dpu9_dma_test, __ATOMIC_ACQUIRE);
    const int32_t curMode = __atomic_load_n(&native_dpu9_cur_mode, __ATOMIC_ACQUIRE);
    if (dmaTest == 0) st->ctlFlushTestDone = false;
    if (dmaTest == 5 && !st->ctlFlushTestDone) {
        // Pure BIT(17) CTL_FLUSH_CTL probe without touching any DMA pipe.
        st->ctlFlushTestDone = true;
        st->hasLayout = false;
    }
    if (dmaTest == 0 && curMode == 4 && layerCount > 1u) {
        // Runtime kill-switch: disable hardware cursor overlay without reboot.
        const int curIdx = findCursorLayerIdx(layers, layerCount);
        if (curIdx > 0 && uint32_t(curIdx) + 1u == layerCount) {
            layerCount = uint32_t(curIdx);
        } else if (layerCount == 2u) {
            layerCount = 1u;
        }
    }
    if (dmaTest >= 1 && dmaTest <= 4 && layerCount == 1u && layers && layers[0].active && layers[0].iova) {
        synth[0] = layers[0];
        synth[1].active = true;
        synth[1].mrEligible = false;
        synth[1].format = native_dpu::kFmtBgra8;
        synth[1].stride = 128u * 4u;
        synth[1].iova = layers[0].ubwc.active ? (layers[0].iova + layers[0].ubwc.pixelOffset) : layers[0].iova;
        const uint32_t dx = (dmaTest == 1) ? 200u : ((dmaTest == 2 || dmaTest == 3) ? 2000u : 1536u);
        synth[1].geom = {0u, 0u, 128u, 128u, dx, 200u, 128u, 128u};
        synth[1].surface = layers[0].surface;
        layers = synth;
        layerCount = 2u;
    } else if (dmaTest == 6 && layerCount >= 1u && layers && layers[0].active && layers[0].iova) {
        // Live SM7675 DMA2 (left) + DMA3 (right) midline-spanning overlay probe (256x256 @ x=1472, y=300).
        synth[0] = layers[0];
        synth[1].active = true;
        synth[1].mrEligible = false;
        synth[1].format = native_dpu::kFmtBgra8;
        synth[1].stride = 256u * 4u;
        synth[1].iova = layers[0].ubwc.active ? (layers[0].iova + layers[0].ubwc.pixelOffset) : layers[0].iova;
        synth[1].geom = {0u, 0u, 256u, 256u, 1472u, 300u, 256u, 256u};
        synth[1].surface = layers[0].surface;
        layers = synth;
        layerCount = 2u;
    } else if (dmaTest == 7 && layerCount >= 1u && layers && layers[0].active && layers[0].iova) {
        // Live SM7675 3-layer hardware composition probe:
        //   Layer 0 = Desktop (VIG0+VIG1), Layer 1 = 256x256 midline Overlay (DMA2+DMA3),
        //   Layer 2 = Live HW Cursor (DMA0, if active).
        synth[0] = layers[0];
        synth[1].active = true;
        synth[1].mrEligible = false;
        synth[1].format = native_dpu::kFmtBgra8;
        synth[1].stride = 256u * 4u;
        synth[1].iova = layers[0].ubwc.active ? (layers[0].iova + layers[0].ubwc.pixelOffset) : layers[0].iova;
        synth[1].geom = {0u, 0u, 256u, 256u, 1472u, 300u, 256u, 256u};
        synth[1].surface = layers[0].surface;
        if (layerCount >= 2u && layers[1].active && layers[1].iova) {
            synth[2] = layers[1];
            layerCount = 3u;
        } else {
            layerCount = 2u;
        }
        layers = synth;
    }

    const native_dpu::FetchLayout nextLayout = native_dpu::FetchLayout::fromLayers(layers, layerCount, backgroundArgb);
    const bool curModeChanged = (curMode != st->lastCurMode);
    const bool reusePlan = fastFlip && !curModeChanged && st->hasLayout && !st->blanked && st->lastLayout.matches(nextLayout);

    if (reusePlan) {
        uint32_t flushMask = 0u;
        for (unsigned i = 0; i < st->lastPlan.count; ++i) {
            const auto &a = st->lastPlan.items[i];
            programPipeAddresses(*st, a, layers[a.layer]);
            flushMask |= sm8550_dpu9::rm::ctlFlushBit(a.pipe);
        }
        const uint32_t pccFlush = uke_dpu9_apply_pending_pcc();
        st->io.barrier(st->io.cookie);
        st->io.wrMdp(st->io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush, flushMask | pccFlush);
        st->io.barrier(st->io.cookie);
        st->pendingFlushMask = flushMask;
        ++st->fastFlips;
    } else {
        sm8550_dpu9::rm::Plan plan{};
        int cursorLayerIdx = -1;
        if (!validateAndPlan(*st, layers, layerCount, plan, &cursorLayerIdx)) return false;
        // A/B lab pipe remap to isolate DMA1 (pipe 5) vs LM1:
        // mode=2: right-half LM1 uses proven DMA0 (pipe 4)
        // mode=3/4: right-half LM1 uses DMA2 (pipe 6, XIN 9) instead of DMA1 (pipe 5, XIN 5)
        if (dmaTest == 2 || dmaTest == 3 || dmaTest == 4) {
            for (unsigned i = 0; i < plan.count; ++i) {
                if (plan.items[i].layer == 1u && plan.items[i].pipe == 5u) {
                    plan.items[i].pipe = (dmaTest == 2) ? 4u : 6u;
                }
            }
        } else if (dmaTest == 6 || dmaTest == 7) {
            // Force DMA2 (pipe 6) on LM0 left slice and DMA3 (pipe 7) on LM1 right slice for overlay layer 1.
            // For dmaTest == 7 with live cursor at layer 2, collapse cursor onto unsplit DMA0 (pipe 4).
            for (unsigned i = 0; i < plan.count; ++i) {
                if (plan.items[i].layer == 1u) {
                    plan.items[i].pipe = (plan.items[i].slice == 0u) ? 6u : 7u;
                }
            }
            if (dmaTest == 7 && layerCount == 3u && layers[2].active) {
                unsigned firstCur = plan.count;
                for (unsigned i = 0; i < plan.count; ++i) {
                    if (plan.items[i].layer != 2u) continue;
                    if (firstCur == plan.count) {
                        firstCur = i;
                        plan.items[i].slice = 0u;
                        plan.items[i].pipe = 4u; // DMA0
                        plan.items[i].rect = 0u;
                        plan.items[i].mrMode = sm8550_dpu9::rm::kSolo;
                        plan.items[i].ox0 = uint16_t(layers[2].geom.dx);
                        plan.items[i].ox1 = uint16_t(layers[2].geom.dx + layers[2].geom.dw);
                        plan.items[i].oy0 = uint16_t(layers[2].geom.dy);
                        plan.items[i].oy1 = uint16_t(layers[2].geom.dy + layers[2].geom.dh);
                    } else {
                        for (unsigned j = i + 1u; j < plan.count; ++j)
                            plan.items[j - 1u] = plan.items[j];
                        --plan.count;
                        --i;
                    }
                }
                cursorLayerIdx = 2;
            }
        } else if (dmaTest == 0 && curMode == 2 && cursorLayerIdx > 0) {
            // Drop any <4px cursor sliver across the midline to avoid SSPP narrow-fetch stalls.
            unsigned lIdx = plan.count, rIdx = plan.count;
            for (unsigned i = 0; i < plan.count; ++i) {
                if (int(plan.items[i].layer) != cursorLayerIdx) continue;
                if (plan.items[i].slice == 0u) lIdx = i;
                else if (plan.items[i].slice == 1u) rIdx = i;
            }
            if (lIdx < plan.count && rIdx < plan.count) {
                const uint32_t lw = uint32_t(plan.items[lIdx].ox1 - plan.items[lIdx].ox0);
                const uint32_t rw = uint32_t(plan.items[rIdx].ox1 - plan.items[rIdx].ox0);
                const unsigned drop = (lw < 4u) ? lIdx : ((rw < 4u) ? rIdx : plan.count);
                if (drop < plan.count) {
                    for (unsigned j = drop + 1u; j < plan.count; ++j)
                        plan.items[j - 1u] = plan.items[j];
                    --plan.count;
                }
            }
        }
        for (unsigned i = 0; i < plan.count; ++i) {
            const auto &a = plan.items[i];
            const bool globalOutX = ((dmaTest == 0 || dmaTest == 7) && curMode == 3 && int(a.layer) == cursorLayerIdx);
            programPipeFull(*st, a, layers[a.layer], globalOutX);
        }
        const uint32_t pccFlush = uke_dpu9_apply_pending_pcc();
        const uint32_t testCtlFlush = (dmaTest == 5) ? kCtlFlushCtl : 0u;
        programCtl0Mixers(*st, plan, false, pccFlush | testCtlFlush);
        st->lastPlan = plan;
        st->lastLayout = nextLayout;
        st->lastCurMode = curMode;
        st->hasLayout = true;
        st->blanked = false;
        ++st->fullPrograms;
    }

    // Track staged surface keys so pollLatched promotes them to live scanout keys.
    st->stagedKeyCount = 0u;
    for (uint32_t i = 0; i < layerCount && st->stagedKeyCount < native_dpu::kMaxLayers; ++i) {
        if (!layers[i].active) continue;
        st->stagedKeys[st->stagedKeyCount++] = layers[i].surface;
        const uint64_t key = layers[i].surface.first ? layers[i].surface.first : layers[i].iova;
        st->waitCoord.setLiveSlot(st->stagedKeyCount - 1u, key);
    }
    for (uint32_t i = st->stagedKeyCount; i < native_dpu::kMaxLayers; ++i)
        st->waitCoord.setLiveSlot(i, 0u);

    // Observe & W1C clear per-pipe UBWC error status on active pipes.
    for (unsigned i = 0; i < st->lastPlan.count; ++i) {
        const unsigned p = st->lastPlan.items[i].pipe;
        const uint32_t err = st->io.rdMdp(st->io.cookie, sm8550_dpu9::ssppBase(p) + sm8550_dpu9::kSsppUbwcErrorStatus);
        if (err) {
            st->ubwcErrors.observe(p, err);
            st->io.wrMdp(st->io.cookie, sm8550_dpu9::ssppBase(p) + sm8550_dpu9::kSsppUbwcErrorStatus, kUbwcErrClearBit);
        }
    }

    for (uint32_t i = 0; i < layerCount; ++i) {
        if (layers[i].active && layers[i].ubwc.active) {
            ++st->ubwcFlips;
            break;
        }
    }
    ++st->presents;
    if (outLatchHint && st->io.nowAbs) *outLatchHint = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    return true;
}

static bool dpu9Present(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                        bool fastFlip, uint64_t *outLatchHint) {
    return dpu9PresentImpl(ctx, layers, layerCount, 0u, fastFlip, outLatchHint);
}

static bool dpu9PresentWithBackground(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                                      uint32_t backgroundArgb, bool fastFlip, uint64_t *outLatchHint) {
    return dpu9PresentImpl(ctx, layers, layerCount, backgroundArgb, fastFlip, outLatchHint);
}

static void dpu9ReserveScanout(void *ctx, const native_dpu::SurfaceKey *keys, uint32_t count) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !keys) return;
    const uint32_t n = count < native_dpu::kMaxLayers ? count : native_dpu::kMaxLayers;
    for (uint32_t i = 0u; i < n; ++i) {
        if (keys[i].first) st->waitCoord.setLiveSlot(i, keys[i].first);
    }
}

static bool dpu9Blank(void *ctx, bool blankOn) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    if (blankOn) {
        programCtl0Mixers(*st, st->lastPlan, true);
        st->blanked = true;
        for (unsigned i = 0; i < native_dpu::kMaxLayers; ++i) st->waitCoord.setLiveSlot(i, 0u);
        st->liveKeyCount = 0u;
        st->stagedKeyCount = 0u;
    } else {
        st->blanked = false;
        st->hasLayout = false; // force full re-program on next present
    }
    return true;
}

static bool dpu9PollLatched(void *ctx, uint64_t *outConfirmAbs) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    const uint32_t pending = st->io.rdMdp(st->io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush);
    if ((pending & st->pendingFlushMask) != 0u) return false;

    st->pendingFlushMask = 0u;
    for (uint32_t i = 0; i < st->stagedKeyCount; ++i) st->liveKeys[i] = st->stagedKeys[i];
    st->liveKeyCount = st->stagedKeyCount;
    ++st->latches;
    if (outConfirmAbs && st->io.nowAbs) *outConfirmAbs = st->io.nowAbs(st->io.cookie);
    syncUbwcDiag();
    if (st->waitCoord.scanoutReleased()) {
#ifndef SHENG_DPU9_HOST_TEST
        if (&native_dpu_scanout_released) native_dpu_scanout_released();
#endif
    }
    return true;
}

static bool dpu9ScanoutBusy(void *ctx, uint64_t surfaceKey) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st ? st->waitCoord.scanoutBusy(surfaceKey) : false;
}

static void dpu9ScanoutReleased(void *ctx) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (st) (void)st->waitCoord.scanoutReleased();
}

static uint32_t dpu9ActiveScanoutKeys(void *ctx, native_dpu::SurfaceKey *outKeys, uint32_t maxKeys) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    if (!st || !outKeys || !maxKeys) return 0u;
    const uint32_t n = st->liveKeyCount < maxKeys ? st->liveKeyCount : maxKeys;
    for (uint32_t i = 0; i < n; ++i) outKeys[i] = st->liveKeys[i];
    return n;
}

static bool dpu9SetRefreshRate(void *ctx, uint32_t hz) {
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started) return false;
    if (hz != 60u && hz != 90u && hz != 120u && hz != 144u) return false;
    st->refreshHz = hz;
    return true;
}

static uint32_t dpu9GetRefreshRate(void *ctx) {
    auto *st = static_cast<const Dpu9State *>(ctx);
    return st ? st->refreshHz : kShengDefaultHz;
}

static bool dpu9ScheduleVfpDcs(void *ctx, const uint8_t *packet, uint32_t length, uint32_t flags) {
    (void)flags;
    auto *st = static_cast<Dpu9State *>(ctx);
    if (!st || !st->started || !packet || !length || length > 256u) return false;
    const uint32_t sched = sm8550_dpu9::computeVfpDcsSchedule(kNt36532eVpw, kNt36532eVbp,
                                                              st->topo.height, !st->blanked);
    if (!sched) return false;
    for (unsigned d = 0; d < st->topo.mixers && d < 2u; ++d) {
        st->io.wrDsi(st->io.cookie, d, kDsiDmaSchedCtrl, sched);
    }
    st->io.barrier(st->io.cookie);
    st->lastDsiSched = sched;
    ++st->vfpDcsCount;
    return true;
}

const NativeDpuBackendOps gShengDpu9Ops = {
    native_dpu::kBackendAbiVersionV2,
    sizeof(NativeDpuBackendOps),
    native_dpu::kCapMultiLayer |
        native_dpu::kCapSmartDma |
        native_dpu::kCapQseed4 |
        native_dpu::kCapYuvNv12P010 |
        native_dpu::kCap10BitL10r |
        native_dpu::kCapFp16Rgha |
        native_dpu::kCapUbwcDirect |
        native_dpu::kCapFastFlip |
        native_dpu::kCapSmmuLeafAudit |
        native_dpu::kCapDynamicRefresh |
        native_dpu::kCapVfpDcs |
        native_dpu::kCapDefaultMultiLayer,
    "sm7675-dpu9-uke",
    &gDpu9,
    dpu9Start,
    dpu9Stop,
    dpu9CanScanout,
    dpu9Present,
    dpu9Blank,
    dpu9PollLatched,
    // Delegate per-surface producer fence waiting to NativeLegacyDisplay's OPT-E1
    // native_adreno_surface_fence() path (with lock-free ring-done fallback and IRQ wakes).
    nullptr,
    dpu9ScanoutBusy,
    dpu9ScanoutReleased,
    dpu9ActiveScanoutKeys,
    dpu9SetRefreshRate,
    dpu9GetRefreshRate,
    dpu9ScheduleVfpDcs,
    dpu9PresentWithBackground,
    nullptr, // video-mode panel: CTL_FLUSH clears at VSync
    dpu9ReserveScanout,
    native_dpu::kDefaultSlotMaskMultiDpSafe, // 0x0f0fU: 8 slots (0..3, 8..11) inside 12-slot non-contiguous SMMU
    3u, // SM7675 2xVIG + 5xDMA: Layer 0 desktop (VIG0/1), Layer 1 CursorPlane=1 (DMA0), Layer 2 overlay (DMA2/3)
};

} // namespace

// Fixed-size UBWC surface/companion registry (mirrors PadDpuUbwc.h: never evicts
// an active entry mid-stream; direct entries are refcounted; companion descriptors
// are unique and retained while registered).
namespace {
constexpr unsigned kUbwcMaxEntries = 64u;
constexpr unsigned kScanoutMaxSlots = native_dpu::kMaxDirectSlots;

struct UbwcRegistryEntry {
    uint64_t physical = 0u;
    void *compDesc = nullptr;
    uint32_t totalBytes = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelPitch = 0u;
    uint32_t flagPitch = 0u;
    uint32_t users = 0u;
};

UbwcRegistryEntry gUbwcEntries[kUbwcMaxEntries];
uint64_t gScanoutSlotPa[kScanoutMaxSlots];
uint32_t gUbwcEntryCount = 0u;
#ifndef SHENG_DPU9_HOST_TEST
IOLock *gUbwcLock = nullptr;

void ubwcLock() {
    if (!gUbwcLock) return;
    IOLockLock(gUbwcLock);
}
void ubwcUnlock() {
    if (!gUbwcLock) return;
    IOLockUnlock(gUbwcLock);
}
#else
void ubwcLock() {}
void ubwcUnlock() {}
#endif

bool ubwcStoreEntry(uint64_t physical, void *compDesc, uint32_t totalBytes,
                    uint32_t pixelOffset, uint32_t pixelPitch, uint32_t flagPitch) {
    if (!physical || (physical & 4095u) ||
        !sm8550_dpu9::ubwcCovers(totalBytes, pixelOffset, pixelPitch, flagPitch, pixelPitch / 4u, 1u))
        return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool ok = false;
    bool addedComp = false;
    ubwcLock();
    int emptyIdx = -1;
    bool matched = false;
    for (unsigned i = 0; i < kUbwcMaxEntries; ++i) {
        auto &e = gUbwcEntries[i];
        if (!e.physical) {
            if (emptyIdx < 0) emptyIdx = int(i);
            continue;
        }
        if (e.physical != physical) {
            if (compDesc && e.compDesc == compDesc) { matched = true; break; }
            continue;
        }
        matched = true;
        if (e.compDesc == compDesc && e.totalBytes == totalBytes &&
            e.pixelOffset == pixelOffset && e.pixelPitch == pixelPitch &&
            e.flagPitch == flagPitch && e.users != UINT32_MAX) {
            if (!e.compDesc) ++e.users;
            ok = true;
        }
        break;
    }
    if (!matched && emptyIdx >= 0) {
        auto &e = gUbwcEntries[emptyIdx];
        e = {physical, compDesc, totalBytes, pixelOffset, pixelPitch, flagPitch, 1u};
        ++gUbwcEntryCount;
        addedComp = (compDesc != nullptr);
        ok = true;
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (addedComp && compDesc) static_cast<IOMemoryDescriptor *>(compDesc)->retain();
#endif
    (void)addedComp;
    return ok;
}

} // namespace

extern "C" {
// [0] registered (1=yes, 0=off, -1=failed), [1] presents, [2] fastFlips, [3] fullPrograms,
// [4] latches, [5] ubwcHbb, [6] ubwcErrorEvents, [7] vfpDcsCount
volatile int32_t native_dpu9_stats[8];
// [0] ready, [1] decVer, [2] mdss144, [3] ctrl2, [4] pred,
// [5] ubwcFlips, [6] uerrEvents, [7] lastErr, [8] regEntries, [9] hbb
volatile uint32_t native_dpu9_ubwc_diag[10];
volatile int32_t native_dpu9_ubwc_mode = 0;
volatile uint32_t native_dpu9_pcc_diag[8];
volatile uint32_t native_dpu9_color_diag[8]; // [0]=set_mat, [1]=swap_mat, [2]=last_loc, [3]=last_fn, [4]=last_flags, [5]=pcc_flushes, [6]=r_10k, [7]=b_10k
volatile int32_t native_dpu9_cct_k = 0;
volatile int32_t native_dpu9_pcc_mask = 3; // bit0=DSPP0(0x54000), bit1=DSPP1(0x56000) — both verified on r34
volatile int32_t native_dpu9_truetone = 0; // 0=native macOS CoreBrightness (default), 1=kernel fallback auto CCT
volatile int32_t native_dpu9_pcc_gamma = 1; // 1=apply Linear->sRGB g^(1/2.2) to Apple matrices (prevents red Night Shift)
static int32_t gTrueToneSmoothK = 0;
static int32_t gTrueToneAppliedK = 0;

// Lock-free seqlock staging for DSPP PCC 4.0 (all MMIO writes happen strictly inside dpu9Present).
static volatile uint32_t gPccSeq = 0u;
static volatile uint32_t gPccPending = 0u;
static uint32_t gAppliedPccSeq = 0u;
static sm8550_dpu9::PccRegs gStagedPcc{};
static constexpr unsigned kMaxMatrixLocs = 16u;
static sm8550_dpu9::AffineMatrix gLocAffine[kMaxMatrixLocs] = {
    sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine,
    sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine,
    sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine,
    sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine, sm8550_dpu9::kUnityAffine,
};
static sm8550_dpu9::AffineMatrix gSwapAffine = sm8550_dpu9::kUnityAffine;
static sm8550_dpu9::AffineMatrix gManualCctAffine = sm8550_dpu9::kUnityAffine;

// SM7675 (cliffs) DPU 9.x DSPP stride is 0x2000 (DSPP0=0x54000, DSPP1=0x56000, DSPP2=0x58000).
static inline uint32_t ukeDsppBase(unsigned n) {
    return sm8550_dpu9::kDsppBase + n * 0x2000u;
}

// Convert a Q32.32 linear-light gain g in [0, 1] to sRGB-encoded gain g^(1/2.2)
// so multiplying directly on sRGB pixels via DSPP PCC 4.0 produces accurate warm tones
// instead of over-crushing green/blue (red shift in warm Night Shift).
static int64_t linearGainToSrgbQ32(int64_t q) {
    if (q <= 0) return 0;
    if (q >= sm8550_dpu9::kQ32One) return q;
    static constexpr uint32_t kLut[65] = {
            0u,  9897u, 13562u, 16307u, 18585u, 20569u, 22346u, 23968u,
        25467u, 26868u, 28186u, 29434u, 30621u, 31756u, 32844u, 33890u,
        34899u, 35874u, 36819u, 37735u, 38625u, 39491u, 40335u, 41158u,
        41962u, 42748u, 43517u, 44270u, 45008u, 45731u, 46442u, 47139u,
        47824u, 48498u, 49160u, 49812u, 50454u, 51087u, 51710u, 52324u,
        52930u, 53527u, 54116u, 54698u, 55273u, 55840u, 56401u, 56955u,
        57503u, 58044u, 58580u, 59110u, 59634u, 60152u, 60665u, 61173u,
        61677u, 62175u, 62668u, 63157u, 63641u, 64121u, 64597u, 65069u,
        65536u,
    };
    const uint64_t pos = static_cast<uint64_t>(q) >> 10; // [0 .. 64<<16]
    unsigned idx = static_cast<unsigned>(pos >> 16);
    if (idx >= 64u) return sm8550_dpu9::kQ32One;
    const uint32_t frac = static_cast<uint32_t>(pos & 0xffffu);
    const uint64_t v = (static_cast<uint64_t>(kLut[idx]) * (65536u - frac) +
                        static_cast<uint64_t>(kLut[idx + 1u]) * frac) >> 16;
    return static_cast<int64_t>(v << 16);
}

static void convertLinearAffineToSrgb(sm8550_dpu9::AffineMatrix &aff) {
    if (sm8550_dpu9::isUnityAffine(aff)) return;
    // Scale each entire row proportionally by (rowSum^(1/2.2) / rowSum) so off-diagonal
    // chromatic-adaptation terms stay balanced and white-point rowSum=1.0 never overflows.
    for (unsigned row = 0u; row < 3u; ++row) {
        const int64_t rowSum = aff.m.q[row * 3u + 0u] + aff.m.q[row * 3u + 1u] + aff.m.q[row * 3u + 2u];
        if (rowSum <= 0 || rowSum >= sm8550_dpu9::kQ32One) continue;
        const int64_t targetSum = linearGainToSrgbQ32(rowSum);
        const int64_t denomQ16 = rowSum >> 16;
        if (denomQ16 <= 0) continue;
        // Pure 64-bit Q16 ratio (targetSum / rowSum), avoids __divti3 in freestanding kernel.
        const int64_t ratioQ16 = ((targetSum >> 16) << 16) / denomQ16;
        for (unsigned col = 0u; col < 3u; ++col) {
            aff.m.q[row * 3u + col] = (aff.m.q[row * 3u + col] >> 16) * ratioQ16;
        }
    }
}

static void stagePccRegs(const sm8550_dpu9::PccRegs &regs) {
    uint32_t seq = __atomic_load_n(&gPccSeq, __ATOMIC_RELAXED);
    __atomic_store_n(&gPccSeq, seq + 1u, __ATOMIC_RELEASE); // odd = writing
    gStagedPcc = regs;
    __atomic_store_n(&gPccSeq, seq + 2u, __ATOMIC_RELEASE); // even = stable
    __atomic_store_n(&gPccPending, 1u, __ATOMIC_RELEASE);
}

static int recomposeAndStagePcc(void) {
    sm8550_dpu9::AffineMatrix acc = sm8550_dpu9::kUnityAffine;
    for (unsigned i = 0u; i < kMaxMatrixLocs; ++i) {
        if (!sm8550_dpu9::isUnityAffine(gLocAffine[i])) {
            sm8550_dpu9::AffineMatrix next{};
            if (sm8550_dpu9::combineAffine(gLocAffine[i], acc, next)) acc = next;
        }
    }
    if (!sm8550_dpu9::isUnityAffine(gSwapAffine)) {
        sm8550_dpu9::AffineMatrix next{};
        if (sm8550_dpu9::combineAffine(gSwapAffine, acc, next)) acc = next;
    }
    if (__atomic_load_n(&native_dpu9_pcc_gamma, __ATOMIC_ACQUIRE) != 0) {
        convertLinearAffineToSrgb(acc);
    }
    if (__atomic_load_n(&native_dpu9_cct_k, __ATOMIC_ACQUIRE) != 0 &&
        !sm8550_dpu9::isUnityAffine(gManualCctAffine)) {
        sm8550_dpu9::AffineMatrix next{};
        if (sm8550_dpu9::combineAffine(gManualCctAffine, acc, next)) acc = next;
    }
    native_dpu9_color_diag[6] = (uint32_t)((acc.m.q[0] * 10000LL) >> 32);
    native_dpu9_color_diag[7] = (uint32_t)((acc.m.q[8] * 10000LL) >> 32);
    sm8550_dpu9::PccRegs regs{};
    if (!sm8550_dpu9::encodePccRegs(acc, regs)) {
        native_dpu9_pcc_diag[7] = 2u;
        return 22; // EINVAL
    }
    stagePccRegs(regs);
    native_dpu9_pcc_diag[7] = 0u;
    return 0;
}

void uke_dpu9_sync_pcc_diag(void) {
    if (!gDpu9.io.rdMdp) return;
    const uint32_t p0 = ukeDsppBase(0u) + sm8550_dpu9::kDsppPccOffset;
    native_dpu9_pcc_diag[0] = gDpu9.io.rdMdp(gDpu9.io.cookie, p0);
    // Only read DSPP1 (0x56000+0x1700) when explicitly opted in via pcc_mask bit 1.
    if (__atomic_load_n(&native_dpu9_pcc_mask, __ATOMIC_ACQUIRE) & 2) {
        const uint32_t p1 = ukeDsppBase(1u) + sm8550_dpu9::kDsppPccOffset;
        native_dpu9_pcc_diag[1] = gDpu9.io.rdMdp(gDpu9.io.cookie, p1);
    } else {
        native_dpu9_pcc_diag[1] = 0u;
    }
    native_dpu9_pcc_diag[2] = gDpu9.io.rdMdp(gDpu9.io.cookie, p0 + 0x10u);
    native_dpu9_pcc_diag[3] = gDpu9.io.rdMdp(gDpu9.io.cookie, p0 + 0x1cu + 4u);
    native_dpu9_pcc_diag[4] = gDpu9.io.rdMdp(gDpu9.io.cookie, p0 + 0x28u + 8u);
    native_dpu9_pcc_diag[5] = gDpu9.io.rdMdp(gDpu9.io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlDsppFlushBase);
    native_dpu9_pcc_diag[6] = gDpu9.io.rdMdp(gDpu9.io.cookie, sm8550_dpu9::ctlBase(0u) + sm8550_dpu9::kCtlFlush);
}

int uke_dpu9_set_matrix(uint32_t loc, const void *mat72) {
    __atomic_fetch_add(&native_dpu9_color_diag[0], 1u, __ATOMIC_RELAXED);
    native_dpu9_color_diag[2] = loc;
    const unsigned slot = (loc < kMaxMatrixLocs) ? loc : (kMaxMatrixLocs - 1u);
    if (!mat72) {
        gLocAffine[slot] = sm8550_dpu9::kUnityAffine;
    } else {
        sm8550_dpu9::Matrix m{};
        memcpy(&m, mat72, sizeof(m));
        if (!sm8550_dpu9::validMatrix(m)) return 22;
        gLocAffine[slot] = {m, {0, 0, 0}};
    }
    return recomposeAndStagePcc();
}

int uke_dpu9_get_matrix(uint32_t loc, void *mat72) {
    if (!mat72) return 22;
    const unsigned slot = (loc < kMaxMatrixLocs) ? loc : (kMaxMatrixLocs - 1u);
    memcpy(mat72, &gLocAffine[slot].m, sizeof(sm8550_dpu9::Matrix));
    return 0;
}

int uke_dpu9_set_pcc_gamma(int32_t enable) {
    __atomic_store_n(&native_dpu9_pcc_gamma, enable ? 1 : 0, __ATOMIC_RELEASE);
    return recomposeAndStagePcc();
}

int uke_dpu9_set_swap_matrix(const void *swapMat120, uint32_t func, uint32_t flags) {
    __atomic_fetch_add(&native_dpu9_color_diag[1], 1u, __ATOMIC_RELAXED);
    native_dpu9_color_diag[3] = func;
    native_dpu9_color_diag[4] = flags;
    if (!swapMat120) {
        gSwapAffine = sm8550_dpu9::kUnityAffine;
    } else {
        sm8550_dpu9::SwapMatrix sm{};
        memcpy(&sm, swapMat120, sizeof(sm));
        sm8550_dpu9::AffineMatrix aff{};
        if (!sm8550_dpu9::swapToAffine(sm, aff)) return 22;
        gSwapAffine = aff;
    }
    return recomposeAndStagePcc();
}

int uke_dpu9_apply_cct(uint32_t kelvin) {
    if (!gDpu9.started || !gDpu9.io.wrMdp || !gDpu9.io.rdMdp) {
        native_dpu9_pcc_diag[7] = 1u;
        return 19; // ENODEV
    }
    // Interpolated white-point RGB gains (scale 10000) for Xiaomi Pad 7 (o82) 3000K..8000K.
    struct CctPoint { uint16_t k; uint16_t r, g, b; };
    static constexpr CctPoint kTable[] = {
        { 3000, 10000, 5622, 2045 },
        { 3500, 10000, 6489, 3022 },
        { 4000, 10000, 7151, 4046 },
        { 4500, 10000, 7747, 5105 },
        { 5000, 10000, 8217, 6112 },
        { 5500, 10000, 8568, 7067 },
        { 6000, 10000, 8831, 7943 },
        { 6500, 10000, 9135, 8880 },
        { 7000, 10000, 9350, 9666 },
        { 7500,  9576, 9076, 10000 },
        { 8000,  8962, 8626, 10000 },
    };
    sm8550_dpu9::AffineMatrix aff = sm8550_dpu9::kUnityAffine;
    if (kelvin != 0u) {
        uint32_t r = 10000u, g = 10000u, b = 10000u;
        const unsigned count = sizeof(kTable) / sizeof(kTable[0]);
        if (kelvin <= kTable[0].k) {
            r = kTable[0].r; g = kTable[0].g; b = kTable[0].b;
        } else if (kelvin >= kTable[count - 1u].k) {
            r = kTable[count - 1u].r; g = kTable[count - 1u].g; b = kTable[count - 1u].b;
        } else {
            for (unsigned i = 1u; i < count; ++i) {
                if (kelvin <= kTable[i].k) {
                    const uint32_t lo = kTable[i - 1u].k;
                    const uint32_t span = kTable[i].k - lo;
                    const uint32_t d = kelvin - lo;
                    r = kTable[i - 1u].r + (uint32_t)(((int32_t)kTable[i].r - (int32_t)kTable[i - 1u].r) * (int32_t)d / (int32_t)span);
                    g = kTable[i - 1u].g + (uint32_t)(((int32_t)kTable[i].g - (int32_t)kTable[i - 1u].g) * (int32_t)d / (int32_t)span);
                    b = kTable[i - 1u].b + (uint32_t)(((int32_t)kTable[i].b - (int32_t)kTable[i - 1u].b) * (int32_t)d / (int32_t)span);
                    break;
                }
            }
        }
        aff.m.q[0] = ((int64_t)r * sm8550_dpu9::kQ32One) / 10000LL;
        aff.m.q[4] = ((int64_t)g * sm8550_dpu9::kQ32One) / 10000LL;
        aff.m.q[8] = ((int64_t)b * sm8550_dpu9::kQ32One) / 10000LL;
    }
    gManualCctAffine = aff;
    __atomic_store_n(&native_dpu9_cct_k, (int32_t)kelvin, __ATOMIC_RELEASE);
    return recomposeAndStagePcc();
}

int uke_dpu9_set_truetone(int32_t enable) {
    const int32_t en = enable ? 1 : 0;
    __atomic_store_n(&native_dpu9_truetone, en, __ATOMIC_RELEASE);
    if (!en) {
        gTrueToneSmoothK = 0;
        gTrueToneAppliedK = 0;
        gManualCctAffine = sm8550_dpu9::kUnityAffine;
        __atomic_store_n(&native_dpu9_cct_k, 0, __ATOMIC_RELEASE);
        return recomposeAndStagePcc();
    }
    return 0;
}

void uke_dpu9_truetone_tick(uint32_t cct_k) {
    if (!__atomic_load_n(&native_dpu9_truetone, __ATOMIC_ACQUIRE)) return;
    if (!gDpu9.started || cct_k == 0u) return;
    int32_t clamped = (int32_t)cct_k;
    if (clamped < 3800) clamped = 3800;
    if (clamped > 7500) clamped = 7500;
    if (gTrueToneSmoothK == 0) {
        gTrueToneSmoothK = clamped;
    } else {
        // Gentle EMA smoothing (7/8 prev + 1/8 sample) to avoid jarring shifts.
        gTrueToneSmoothK = (gTrueToneSmoothK * 7 + clamped + 4) / 8;
    }
    int32_t diff = gTrueToneSmoothK - gTrueToneAppliedK;
    if (diff < 0) diff = -diff;
    if (gTrueToneAppliedK == 0 || diff >= 80) {
        if (uke_dpu9_apply_cct((uint32_t)gTrueToneSmoothK) == 0) {
            gTrueToneAppliedK = gTrueToneSmoothK;
        }
    }
}

uint32_t uke_dpu9_apply_pending_pcc(void) {
    Dpu9State &st = gDpu9;
    if (!__atomic_load_n(&gPccPending, __ATOMIC_ACQUIRE)) return 0u;
    if (!st.started || st.blanked || !st.io.wrMdp || !st.io.rdMdp) return 0u;
    const uint32_t s1 = __atomic_load_n(&gPccSeq, __ATOMIC_ACQUIRE);
    if (s1 & 1u) return 0u; // writer active, retry on next present
    const sm8550_dpu9::PccRegs regs = gStagedPcc;
    const uint32_t s2 = __atomic_load_n(&gPccSeq, __ATOMIC_ACQUIRE);
    if (s1 != s2) return 0u; // writer raced, retry on next present
    if (s1 == gAppliedPccSeq) {
        __atomic_store_n(&gPccPending, 0u, __ATOMIC_RELEASE);
        return 0u;
    }
    const unsigned mixers = (st.topo.mixers > 0u && st.topo.mixers <= 2u) ? st.topo.mixers : 2u;
    const uint32_t mask = (uint32_t)__atomic_load_n(&native_dpu9_pcc_mask, __ATOMIC_ACQUIRE);
    for (unsigned s = 0u; s < mixers; ++s) {
        if (!(mask & (1u << s))) continue;
        const uint32_t base = ukeDsppBase(s) + sm8550_dpu9::kDsppPccOffset;
        st.io.wrMdp(st.io.cookie, base, regs.opMode);
        if (regs.opMode) {
            for (unsigned w = 0u; w < 33u; ++w) {
                st.io.wrMdp(st.io.cookie, base + 4u + w * 4u, regs.words[w]);
            }
        }
    }
    st.io.barrier(st.io.cookie);
    const uint32_t ctl = sm8550_dpu9::ctlBase(0u);
    for (unsigned s = 0u; s < mixers; ++s) {
        if (!(mask & (1u << s))) continue;
        st.io.wrMdp(st.io.cookie, ctl + sm8550_dpu9::kCtlDsppFlushBase + s * 4u, (1u << 4));
    }
    gAppliedPccSeq = s1;
    __atomic_fetch_add(&native_dpu9_color_diag[5], 1u, __ATOMIC_RELAXED);
    if (__atomic_load_n(&gPccSeq, __ATOMIC_ACQUIRE) == s1) {
        __atomic_store_n(&gPccPending, 0u, __ATOMIC_RELEASE);
    }
    uke_dpu9_sync_pcc_diag();
    return (1u << 29); // DSPP_FLUSH_MASK merged into frame's CTL_FLUSH
}

void syncUbwcDiag(void) {
    native_dpu9_stats[1] = int32_t(gDpu9.presents);
    native_dpu9_stats[2] = int32_t(gDpu9.fastFlips);
    native_dpu9_stats[3] = int32_t(gDpu9.fullPrograms);
    native_dpu9_stats[4] = int32_t(gDpu9.latches);
    native_dpu9_stats[5] = int32_t(gDpu9.ubwc.highestBankBit);
    native_dpu9_stats[6] = int32_t(gDpu9.ubwcErrors.totalEvents);
    native_dpu9_stats[7] = int32_t(gDpu9.vfpDcsCount);
    native_dpu9_ubwc_diag[0] = gDpu9.ubwcReady ? 1u : 0u;
    native_dpu9_ubwc_diag[1] = gDpu9.ubwcDecVer;
    native_dpu9_ubwc_diag[2] = gDpu9.ubwcMdss144;
    native_dpu9_ubwc_diag[3] = gDpu9.ubwcCtrl2;
    native_dpu9_ubwc_diag[4] = gDpu9.ubwcPred;
    native_dpu9_ubwc_diag[5] = gDpu9.ubwcFlips;
    native_dpu9_ubwc_diag[6] = gDpu9.ubwcErrors.totalEvents;
    native_dpu9_ubwc_diag[7] = gDpu9.ubwcErrors.lastMask;
    native_dpu9_ubwc_diag[8] = __atomic_load_n(&gUbwcEntryCount, __ATOMIC_RELAXED);
    native_dpu9_ubwc_diag[9] = gDpu9.ubwc.highestBankBit;
}

bool native_dpu_ubwc_ready(void) {
    return __atomic_load_n(&gDpu9.ubwcReady, __ATOMIC_ACQUIRE);
}

bool native_adreno_dpu_ubwc_ready(void) {
    return native_dpu_ubwc_ready();
}

void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical) {
    if (slot < kScanoutMaxSlots) __atomic_store_n(&gScanoutSlotPa[slot], physical, __ATOMIC_RELEASE);
}

bool native_adreno_is_dpu_scanout_surface(uint64_t first_pa) {
    if (!first_pa) return false;
    for (unsigned i = 0; i < kScanoutMaxSlots; ++i) {
        if (__atomic_load_n(&gScanoutSlotPa[i], __ATOMIC_ACQUIRE) == first_pa) return true;
    }
    return false;
}

bool native_adreno_note_ubwc_surface(uint64_t first_pa, uint32_t bytes,
                                     uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = ubwcStoreEntry(first_pa, nullptr, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

bool native_adreno_note_ubwc_companion(uint64_t anchor_pa, void *companion_desc,
                                       uint32_t bytes, uint32_t m0, uint32_t m1, uint32_t m2) {
    const bool ok = companion_desc && ubwcStoreEntry(anchor_pa, companion_desc, bytes, m0, m1, m2);
    syncUbwcDiag();
    return ok;
}

void native_adreno_clear_ubwc_surface(uint64_t first_pa) {
    if (!first_pa) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.physical == first_pa && !e.compDesc && e.users) {
            if (!--e.users) { e = {}; if (gUbwcEntryCount) --gUbwcEntryCount; }
            break;
        }
    }
    ubwcUnlock();
    syncUbwcDiag();
}

void native_adreno_clear_ubwc_by_companion(void *companion_desc) {
    if (!companion_desc) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return;
#endif
    bool found = false;
    ubwcLock();
    for (auto &e : gUbwcEntries) {
        if (e.compDesc == companion_desc) {
            e = {};
            if (gUbwcEntryCount) --gUbwcEntryCount;
            found = true;
            break;
        }
    }
    ubwcUnlock();
#ifndef SHENG_DPU9_HOST_TEST
    if (found) static_cast<IOMemoryDescriptor *>(companion_desc)->release();
#endif
    (void)found;
    syncUbwcDiag();
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, IOMemoryDescriptor **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (out_comp) *out_comp = nullptr;
#else
bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, void **out_comp,
                                      uint32_t *out_total_bytes, uint32_t *out_pixel_offset,
                                      uint32_t *out_pixel_pitch, uint32_t *out_flag_pitch) {
    if (out_comp) *out_comp = nullptr;
#endif
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    void *comp = nullptr;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            comp = e.compDesc;
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
#ifndef SHENG_DPU9_HOST_TEST
            if (comp) static_cast<IOMemoryDescriptor *>(comp)->retain();
#endif
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (comp) {
        auto *md = static_cast<IOMemoryDescriptor *>(comp);
        if (md->prepare() != kIOReturnSuccess) {
            md->release();
            return false;
        }
    }
#endif
#ifndef SHENG_DPU9_HOST_TEST
    if (out_comp) *out_comp = static_cast<IOMemoryDescriptor *>(comp);
#else
    if (out_comp) *out_comp = comp;
#endif
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    syncUbwcDiag();
    return true;
}

#ifndef SHENG_DPU9_HOST_TEST
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const IOMemoryDescriptor *comp_desc, bool cur_active) {
#else
bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active) {
#endif
    if (!anchor_pa) return !cur_active;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return !cur_active;
#endif
    bool found = false;
    const void *cur = nullptr;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            found = true;
            cur = e.compDesc;
            break;
        }
    }
    ubwcUnlock();
    return (found == cur_active) && (!found || cur == comp_desc);
}

bool native_dpu_query_ubwc_surface(uint64_t anchor_pa, uint32_t *out_total_bytes,
                                   uint32_t *out_pixel_offset, uint32_t *out_pixel_pitch,
                                   uint32_t *out_flag_pitch) {
    if (!anchor_pa) return false;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gUbwcLock) return false;
#endif
    bool found = false;
    uint32_t total = 0u, off = 0u, pitch = 0u, flag = 0u;
    ubwcLock();
    for (const auto &e : gUbwcEntries) {
        if (e.physical == anchor_pa) {
            total = e.totalBytes;
            off = e.pixelOffset;
            pitch = e.pixelPitch;
            flag = e.flagPitch;
            found = true;
            break;
        }
    }
    ubwcUnlock();
    if (!found) return false;
    if (out_total_bytes) *out_total_bytes = total;
    if (out_pixel_offset) *out_pixel_offset = off;
    if (out_pixel_pitch) *out_pixel_pitch = pitch;
    if (out_flag_pitch) *out_flag_pitch = flag;
    return true;
}

volatile int32_t native_dpu9_dma_test = 0;
volatile int32_t native_dpu9_cur_mode = 3; // default: single DMA0 unsplit with global OUT_XY.x (verified smooth across midline)

#ifndef SHENG_DPU9_HOST_TEST
static IOMemoryMap *gVblankMdpMap = nullptr;
static volatile uint32_t *gVblankMdpVa = nullptr;
static void (*gVblankCb)(void *) = nullptr;
static void *gVblankCtx = nullptr;
static volatile uint64_t gVblankLastAbs = 0u;
static volatile uint32_t gVblankIrqs = 0u;
static volatile uint32_t gVblankArmed = 0u;
static bool gVblankAttached = false;

extern "C" int armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                 uint32_t *counter, uint64_t *last_abs) __attribute__((weak_import));

static constexpr uint32_t kDpu9VblankIntid = 32u + 0x53u; // GIC SPI 0x53 (83) -> INTID 115 (level-high)
static constexpr uint32_t kMdpTop0IntrEn    = 0x0010u;
static constexpr uint32_t kMdpTop0IntrStat  = 0x0014u;
static constexpr uint32_t kMdpTop0IntrClear = 0x0018u;
static constexpr uint32_t kIntf1VsyncBit    = 1u << 27;    // DPU 9.0 INTF_1 (DSI0 master) video-mode VSync

static inline uint32_t vbRd32(uint32_t off) {
    return gVblankMdpVa ? gVblankMdpVa[off >> 2] : 0u;
}
static inline void vbWr32(uint32_t off, uint32_t val) {
    if (gVblankMdpVa) {
        gVblankMdpVa[off >> 2] = val;
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static void ukeDpu9VblankIrq(void *) {
    if (!gVblankMdpVa) return;
    const uint32_t st = vbRd32(kMdpTop0IntrStat);
    const uint32_t en = vbRd32(kMdpTop0IntrEn);
    const uint32_t active = st & en;
    if (active & kIntf1VsyncBit) {
        vbWr32(kMdpTop0IntrClear, kIntf1VsyncBit);
        __atomic_store_n(&gVblankLastAbs, mach_absolute_time(), __ATOMIC_RELEASE);
        __atomic_fetch_add(&gVblankIrqs, 1u, __ATOMIC_RELAXED);
        auto cb = __atomic_load_n(&gVblankCb, __ATOMIC_ACQUIRE);
        auto ctx = __atomic_load_n(&gVblankCtx, __ATOMIC_ACQUIRE);
        if (cb) cb(ctx);
    }
    const uint32_t stray = active & ~kIntf1VsyncBit;
    if (stray) {
        vbWr32(kMdpTop0IntrEn, en & ~stray);
        vbWr32(kMdpTop0IntrClear, stray);
    }
}
#endif

void uke_dpu9_format_dma_diag(char *buf, size_t cap) {
    if (!buf || !cap) return;
#ifndef SHENG_DPU9_HOST_TEST
    const uint32_t d0clk = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x24334u) : 0u;
    const uint32_t d1clk = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x26334u) : 0u;
    const uint32_t d2clk = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x28334u) : 0u;
    const uint32_t fa = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x150fcu) : 0u;
    const uint32_t fl = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15018u) : 0u;
    const uint32_t l0 = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15000u) : 0u;
    const uint32_t l1 = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15004u) : 0u;
    const uint32_t i1f = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x350acu) : 0u;
    const uint32_t i2f = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x360acu) : 0u;
    const uint32_t pa  = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x1512cu) : 0u;
    const uint32_t la  = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15130u) : 0u;
    const uint32_t im  = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15134u) : 0u;
    const uint32_t pf  = gKernelMmio.mdp.va ? gKernelMmio.mdp.rd32(0x15128u) : 0u;
    snprintf(buf, cap,
        "m=%d p=0x%x dc=%x/%x/%x fa=0x%x fl=0x%x l0=0x%x l1=0x%x pa=%x la=%x im=%x pf=%x f=%u/%u vb=%u/%u",
        (int)__atomic_load_n(&native_dpu9_dma_test, __ATOMIC_ACQUIRE),
        gDpu9.dmaVbifPrepared,
        d0clk, d1clk, d2clk, fa, fl, l0, l1,
        pa, la, im, pf,
        i1f, i2f,
        __atomic_load_n(&gVblankIrqs, __ATOMIC_RELAXED),
        __atomic_load_n(&gVblankArmed, __ATOMIC_RELAXED));
#else
    buf[0] = '\0';
#endif
}

void uke_dpu9_format_ctl_dump(char *buf, size_t cap) {
    if (!buf || !cap) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gKernelMmio.mdp.va) { buf[0] = '\0'; return; }
    size_t pos = 0;
    auto appendStr = [&](const char *s) {
        if (pos + 2 >= cap) return;
        const int n = snprintf(buf + pos, cap - pos, "%s", s);
        if (n > 0) pos += (size_t)n < (cap - pos) ? (size_t)n : (cap - pos - 1);
    };
    auto append2 = [&](const char *fmt, uint32_t a, uint32_t b) {
        if (pos + 24 >= cap) return;
        const int n = snprintf(buf + pos, cap - pos, fmt, a, b);
        if (n > 0) pos += (size_t)n < (cap - pos) ? (size_t)n : (cap - pos - 1);
    };
    auto append3 = [&](const char *fmt, uint32_t a, uint32_t b, uint32_t c) {
        if (pos + 32 >= cap) return;
        const int n = snprintf(buf + pos, cap - pos, fmt, a, b, c);
        if (n > 0) pos += (size_t)n < (cap - pos) ? (size_t)n : (cap - pos - 1);
    };
    appendStr("BOOT0:");
    for (unsigned i = 0; i < 84u; ++i) {
        if (gDpu9.bootCtl0[i]) append2(" %x=%x", i * 4u, gDpu9.bootCtl0[i]);
    }
    appendStr(" | DIFF0:");
    for (unsigned i = 0; i < 84u; ++i) {
        const uint32_t v = gKernelMmio.mdp.rd32(0x15000u + i * 4u);
        if (v != gDpu9.bootCtl0[i]) append3(" %x:%x->%x", i * 4u, gDpu9.bootCtl0[i], v);
    }
    appendStr(" | BOOT1:");
    for (unsigned i = 0; i < 84u; ++i) {
        if (gDpu9.bootCtl1[i]) append2(" %x=%x", i * 4u, gDpu9.bootCtl1[i]);
    }
    appendStr(" | DIFF1:");
    for (unsigned i = 0; i < 84u; ++i) {
        const uint32_t v = gKernelMmio.mdp.rd32(0x16000u + i * 4u);
        if (v != gDpu9.bootCtl1[i]) append3(" %x:%x->%x", i * 4u, gDpu9.bootCtl1[i], v);
    }
#else
    buf[0] = '\0';
#endif
}

void uke_dpu9_format_pipe_dump(char *buf, size_t cap) {
    if (!buf || !cap) return;
#ifndef SHENG_DPU9_HOST_TEST
    if (!gKernelMmio.mdp.va) { buf[0] = '\0'; return; }
    static constexpr struct { const char *name; uint32_t base; } kPipes[] = {
        {"V0", 0x4000u}, {"V1", 0x6000u},
        {"D0", 0x24000u}, {"D1", 0x26000u}, {"D2", 0x28000u},
        {"D3", 0x2a000u}, {"D4", 0x2c000u},
    };
    size_t pos = 0;
    const uint32_t smmuFsr = (&native_ufs_dpu_live != nullptr) ? native_ufs_dpu_live(1u) : 0xffffffffu;
    const int n0 = snprintf(buf, cap,
        "cm=%d fsr=%x LM0[op=%x b3=%x b4=%x] LM1[op=%x b3=%x b4=%x]",
        (int)__atomic_load_n(&native_dpu9_cur_mode, __ATOMIC_ACQUIRE), smmuFsr,
        gKernelMmio.mdp.rd32(0x44000u), gKernelMmio.mdp.rd32(0x44068u), gKernelMmio.mdp.rd32(0x44080u),
        gKernelMmio.mdp.rd32(0x45000u), gKernelMmio.mdp.rd32(0x45068u), gKernelMmio.mdp.rd32(0x45080u));
    if (n0 > 0) pos += (size_t)n0 < cap ? (size_t)n0 : (cap - 1);
    for (const auto &p : kPipes) {
        if (pos + 2 >= cap) break;
        const uint32_t b = p.base;
        const int n = snprintf(buf + pos, cap - pos,
            " %s[sz=%x xy=%x osz=%x oxy=%x a0=%x st=%x fmt=%x op=%x clk=%x]",
            p.name,
            gKernelMmio.mdp.rd32(b + 0x00u),
            gKernelMmio.mdp.rd32(b + 0x08u),
            gKernelMmio.mdp.rd32(b + 0x0cu),
            gKernelMmio.mdp.rd32(b + 0x10u),
            gKernelMmio.mdp.rd32(b + 0x14u),
            gKernelMmio.mdp.rd32(b + 0x24u),
            gKernelMmio.mdp.rd32(b + 0x30u),
            gKernelMmio.mdp.rd32(b + 0x38u),
            gKernelMmio.mdp.rd32(b + 0x334u));
        if (n > 0) pos += (size_t)n < (cap - pos) ? (size_t)n : (cap - pos - 1);
    }
#else
    buf[0] = '\0';
#endif
}

void uke_dpu9_backend_probe(void) {
#ifndef SHENG_DPU9_HOST_TEST
    extern void uke_dpu9_sysctl_anchor(void);
    uke_dpu9_sysctl_anchor();
    unsigned enabled = 1u;
    if (PE_parse_boot_argn("dpu9", &enabled, sizeof(enabled)) && enabled == 0u) return;
    unsigned scanout = 0u;
    if (!PE_parse_boot_argn("dpu-scanout", &scanout, sizeof(scanout)) || scanout < 2u) return;
    if (!gUbwcLock) gUbwcLock = IOLockAlloc();
    unsigned ubwcMode = 0u;
    if (PE_parse_boot_argn("dpu-ubwc", &ubwcMode, sizeof(ubwcMode)) && ubwcMode <= 2u) {
        __atomic_store_n(&native_dpu9_ubwc_mode, int32_t(ubwcMode), __ATOMIC_RELEASE);
    }
    if (!native_dpu_register_backend) {
        native_dpu9_stats[0] = -1;
        return;
    }
    const int rc = native_dpu_register_backend(&gShengDpu9Ops);
    native_dpu9_stats[0] = (rc == 0) ? 1 : -2;
#endif
}

const NativeDpuBackendOps *sheng_dpu9_backend_ops(void) {
    return &gShengDpu9Ops;
}

#ifndef SHENG_DPU9_HOST_TEST
// Strong no-op stubs for optional backlight hooks in official GopFramebuffer@379eaa8
// (on arm64e static XNU, __attribute__((weak)) produces LC_DYLD_CHAINED_FIXUPS imports_cnt>0;
// planar IOSurface bindings are now resolved directly to 26C5035r IOSurface kext symbols).
int32_t qcom_dsi_backlight_set_level(int32_t) { return -536870201; }
int32_t sheng_backlight_set_level(int32_t) { return -536870201; }
int32_t qcom_dsi_backlight_set_nits(int32_t) { return -536870201; }

int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    if (!cb || !&armcpu_spi_attach) return -1;
    if (!gVblankMdpVa) {
        IODeviceMemory *mem = IODeviceMemory::withRange(0xae01000ULL, 0x1000ULL);
        if (!mem) return -1;
        gVblankMdpMap = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
        mem->release();
        if (!gVblankMdpMap) return -1;
        gVblankMdpVa = reinterpret_cast<volatile uint32_t *>(gVblankMdpMap->getVirtualAddress());
    }
    __atomic_store_n(&gVblankCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVblankCb, cb, __ATOMIC_RELEASE);
    if (!gVblankAttached) {
        // Mask and clear all MDP_SSPP_TOP0_INTR bits before attaching level-high SPI 0x53.
        vbWr32(kMdpTop0IntrEn, 0u);
        vbWr32(kMdpTop0IntrClear, 0xffffffffu);
        if (armcpu_spi_attach(kDpu9VblankIntid, false, ukeDpu9VblankIrq, nullptr, nullptr, nullptr) != 0) {
            return -1;
        }
        gVblankAttached = true;
    }
    return 0;
}

void sheng_dpu_vblank_arm(bool enable) {
    if (!gVblankAttached || !gVblankMdpVa) return;
    if (enable) {
        // Never clear kIntf1VsyncBit when already armed: per-frame flipLayers/kickOnceMultiLayer
        // calls re-arm on every submit and clearing a pending VSync bit drops genuine HW VBlank IRQs.
        if (__atomic_load_n(&gVblankArmed, __ATOMIC_ACQUIRE)) return;
        vbWr32(kMdpTop0IntrClear, kIntf1VsyncBit);
        vbWr32(kMdpTop0IntrEn, kIntf1VsyncBit);
        __atomic_store_n(&gVblankArmed, 1u, __ATOMIC_RELEASE);
    } else {
        if (!__atomic_load_n(&gVblankArmed, __ATOMIC_ACQUIRE)) return;
        vbWr32(kMdpTop0IntrEn, 0u);
        vbWr32(kMdpTop0IntrClear, kIntf1VsyncBit);
        __atomic_store_n(&gVblankArmed, 0u, __ATOMIC_RELEASE);
    }
}

uint64_t sheng_dpu_vblank_last_abs(void) {
    return __atomic_load_n(&gVblankLastAbs, __ATOMIC_ACQUIRE);
}
#endif
}
