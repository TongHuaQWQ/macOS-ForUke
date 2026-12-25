// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sysctl interface for SM7675 DPU 9.x UBWC 4.0 direct scanout (matches UniXNU-sheng BootDiagExport.c ABI):
//   - hw.unixnu_dpu_ubwc_scanout (RW int: 0=off, 1=apps, 2=all)
//   - kern.unixnu_dpu9_ubwc_diag (RD string: live MDSS UBWC 4.0 register & flip diagnostics)
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/kauth.h>
#include <libkern/libkern.h>
#include <stdint.h>
#include <stdbool.h>

extern volatile int32_t native_dpu9_ubwc_mode;
extern volatile int32_t native_dpu9_stats[16];
extern volatile uint32_t native_dpu9_ubwc_diag[10];
extern volatile uint32_t native_dpu9_pcc_diag[8];
extern volatile uint32_t native_dpu9_color_diag[8];
extern int uke_dpu9_apply_cct(uint32_t kelvin);
extern int uke_dpu9_set_truetone(int32_t enable);
extern int uke_dpu9_set_pcc_gamma(int32_t enable);
extern volatile int32_t native_dpu9_cct_k;
extern volatile int32_t native_dpu9_pcc_mask;
extern volatile int32_t native_dpu9_truetone;
extern volatile int32_t native_dpu9_pcc_gamma;
extern volatile int32_t native_dpu9_dma_test;
extern volatile int32_t native_dpu9_cur_mode;
extern void uke_dpu9_format_dma_diag(char *buf, size_t cap);
extern void uke_dpu9_format_ctl_dump(char *buf, size_t cap);
extern void uke_dpu9_format_pipe_dump(char *buf, size_t cap);
extern volatile int32_t native_gpu_dcvs_ext[8];
extern volatile uint32_t native_gpu_llcc[16];
extern volatile uint32_t native_cpufreq_sched_ext[12];
extern volatile uint32_t native_legacy_swap_accepted_count;
extern volatile uint32_t native_legacy_swap_rejected_count;
extern volatile uint32_t native_legacy_rej_reason;
extern volatile uint32_t native_legacy_rej_state[3];
extern volatile uint32_t native_legacy_rej_options[3];
extern volatile uint64_t native_legacy_rej_surfaces[4];
extern bool native_dpu_ubwc_ready(void);

static int uke_dpu_ubwc_scanout_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const bool ready = native_dpu_ubwc_ready();
    int value = ready ? (int)__atomic_load_n(&native_dpu9_ubwc_mode, __ATOMIC_ACQUIRE) : 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value < 0 || value > 2) return EINVAL;
    if (value && !ready) return ENOTSUP;
    __atomic_store_n(&native_dpu9_ubwc_mode, (int32_t)value, __ATOMIC_RELEASE);
    return 0;
}

SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu_ubwc_scanout_sysctl, "I",
            "Enable DPU UBWC 4.0 direct scanout (0=off, 1=apps, 2=all)");

static int uke_dpu9_ubwc_diag_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int n = snprintf(buf, sizeof(buf),
        "reg=%d ready=%u mode=%d dec=0x%08x mdss144=0x%08x ctrl2=0x%08x pred=0x%08x hbb=%u flips=%u errs=%u errmask=0x%x entries=%u",
        (int)native_dpu9_stats[0],
        native_dpu_ubwc_ready() ? 1u : 0u,
        (int)__atomic_load_n(&native_dpu9_ubwc_mode, __ATOMIC_ACQUIRE),
        native_dpu9_ubwc_diag[1],
        native_dpu9_ubwc_diag[2],
        native_dpu9_ubwc_diag[3],
        native_dpu9_ubwc_diag[4],
        native_dpu9_ubwc_diag[9],
        native_dpu9_ubwc_diag[5],
        native_dpu9_ubwc_diag[6],
        native_dpu9_ubwc_diag[7],
        native_dpu9_ubwc_diag[8]);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_ubwc_diag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_ubwc_diag_sysctl, "A",
            "SM7675 DPU 9.x UBWC 4.0 live diagnostics");

static int uke_gpu_dcvs_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int32_t mc = native_gpu_dcvs_ext[5];
    const int n = (mc == (-2147483647 - 1))
        ? snprintf(buf, sizeof(buf),
            "lvl=%d mhz=%d busy=%d%% active_floor=%d eff_top=%d temp=na early_wakes=%d therm_caps=%d",
            native_gpu_dcvs_ext[0], native_gpu_dcvs_ext[1], native_gpu_dcvs_ext[2],
            native_gpu_dcvs_ext[3], native_gpu_dcvs_ext[4], native_gpu_dcvs_ext[6], native_gpu_dcvs_ext[7])
        : snprintf(buf, sizeof(buf),
            "lvl=%d mhz=%d busy=%d%% active_floor=%d eff_top=%d temp=%d.%dC early_wakes=%d therm_caps=%d",
            native_gpu_dcvs_ext[0], native_gpu_dcvs_ext[1], native_gpu_dcvs_ext[2],
            native_gpu_dcvs_ext[3], native_gpu_dcvs_ext[4], mc / 1000, (mc < 0 ? -mc : mc) % 1000 / 100,
            native_gpu_dcvs_ext[6], native_gpu_dcvs_ext[7]);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_gpu_dcvs,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_gpu_dcvs_sysctl, "A",
            "SM7675 Adreno 732 GPU DCVS & scheduler live diagnostics");

static int uke_gpu_llcc_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int n = snprintf(buf, sizeof(buf),
        "en=%u gpu_st=%u htw_st=%u reprog=%u ver=0x%x banks=%u gpu=0x%x->0x%x htw=0x%x->0x%x route=0x%x/0x%x fail=%u/0x%x/0x%x",
        native_gpu_llcc[0], native_gpu_llcc[1], native_gpu_llcc[2],
        native_gpu_llcc[3], native_gpu_llcc[4], native_gpu_llcc[5],
        native_gpu_llcc[6], native_gpu_llcc[7], native_gpu_llcc[8],
        native_gpu_llcc[9], native_gpu_llcc[10], native_gpu_llcc[11],
        native_gpu_llcc[12], native_gpu_llcc[13], native_gpu_llcc[14]);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_gpu_llcc,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_gpu_llcc_sysctl, "A",
            "SM7675 Adreno 732 GPU LLCC (SCID 9 Graphics + SCID 11 HTW) live diagnostics");

static int uke_disp_rej_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int n = snprintf(buf, sizeof(buf),
        "acc=%u rej=%u reason=%u upd=0x%x dis=0x%x bg=0x%x opt=0x%x,0x%x,0x%x s0=%u s1=%u s2=%u s3=%u",
        native_legacy_swap_accepted_count, native_legacy_swap_rejected_count,
        native_legacy_rej_reason,
        native_legacy_rej_state[0], native_legacy_rej_state[1], native_legacy_rej_state[2],
        native_legacy_rej_options[0], native_legacy_rej_options[1], native_legacy_rej_options[2],
        native_legacy_rej_surfaces[0] ? 1u : 0u, native_legacy_rej_surfaces[1] ? 1u : 0u,
        native_legacy_rej_surfaces[2] ? 1u : 0u, native_legacy_rej_surfaces[3] ? 1u : 0u);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_disp_rej,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_disp_rej_sysctl, "A",
            "SM7675 NativeLegacyDisplay swap acceptance & last rejection diagnostics");

static int uke_cpu_sched_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int n = snprintf(buf, sizeof(buf),
        "d0=%u/%uMHz d1=%u/%uMHz d2=%u/%uMHz l3=%u/%uMHz mem_tier=%u rec_mask=0x%02x rec_chg=%u d2_busy=%u",
        native_cpufreq_sched_ext[8], native_cpufreq_sched_ext[0],
        native_cpufreq_sched_ext[9], native_cpufreq_sched_ext[1],
        native_cpufreq_sched_ext[10], native_cpufreq_sched_ext[2],
        native_cpufreq_sched_ext[3], native_cpufreq_sched_ext[4],
        native_cpufreq_sched_ext[5], native_cpufreq_sched_ext[6],
        native_cpufreq_sched_ext[7], native_cpufreq_sched_ext[11]);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_cpu_sched,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_cpu_sched_sysctl, "A",
            "SM7675 big.LITTLE AMP scheduler, dynamic L3 and memory BCM live diagnostics");

static int uke_dpu9_cct_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = (int)__atomic_load_n(&native_dpu9_cct_k, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value != 0 && (value < 3000 || value > 8000)) return EINVAL;
    const int rc = uke_dpu9_apply_cct((uint32_t)value);
    if (rc != 0) return rc;
    return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_cct,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_cct_sysctl, "I",
            "SM7675 DPU 9.x DSPP PCC 4.0 color temperature (0=bypass, 3000..8000 K)");

SYSCTL_INT(_kern, OID_AUTO, unixnu_dpu9_pcc_mask, CTLFLAG_RW | CTLFLAG_LOCKED,
           (int *)&native_dpu9_pcc_mask, 0,
           "DPU9 PCC DSPP mask (bit0=DSPP0@0x54000, bit1=DSPP1@0x56000)");

static int uke_dpu9_truetone_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = (int)__atomic_load_n(&native_dpu9_truetone, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value != 0 && value != 1) return EINVAL;
    return uke_dpu9_set_truetone((int32_t)value);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_truetone,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_truetone_sysctl, "I",
            "Fallback kernel auto True Tone (0=native macOS CoreBrightness, 1=kernel STK3BCX CCT)");

static int uke_dpu9_pcc_gamma_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = (int)__atomic_load_n(&native_dpu9_pcc_gamma, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value != 0 && value != 1) return EINVAL;
    return uke_dpu9_set_pcc_gamma((int32_t)value);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_pcc_gamma,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_pcc_gamma_sysctl, "I",
            "Linear->sRGB g^(1/2.2) PCC gamma correction for Apple color matrices (0=raw linear, 1=sRGB)");

static int uke_dpu9_pcc_diag_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    const int n = snprintf(buf, sizeof(buf),
        "cct=%d d0=0x%x d1=0x%x r0=0x%05x g0=0x%05x b0=0x%05x sm=%u sw=%u pf=%u loc=%u fn=%u rb=%u,%u rc=%u",
        (int)__atomic_load_n(&native_dpu9_cct_k, __ATOMIC_ACQUIRE),
        native_dpu9_pcc_diag[0], native_dpu9_pcc_diag[1],
        native_dpu9_pcc_diag[2], native_dpu9_pcc_diag[3], native_dpu9_pcc_diag[4],
        native_dpu9_color_diag[0], native_dpu9_color_diag[1], native_dpu9_color_diag[5],
        native_dpu9_color_diag[2], native_dpu9_color_diag[3],
        native_dpu9_color_diag[6], native_dpu9_color_diag[7],
        native_dpu9_pcc_diag[7]);
    if (n <= 0) return ENOTSUP;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_pcc_diag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_pcc_diag_sysctl, "A",
            "SM7675 DPU 9.x DSPP PCC 4.0 live diagnostics");

static int uke_dpu9_dma_test_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = (int)__atomic_load_n(&native_dpu9_dma_test, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value < 0 || value > 7) return EINVAL;
    __atomic_store_n(&native_dpu9_dma_test, (int32_t)value, __ATOMIC_RELEASE);
    return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_dma_test,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_dma_test_sysctl, "I",
            "DPU9 DMA lab r70 (0=off, 1..5=legacy, 6=DMA2+DMA3 midline, 7=3-layer VIG0/1+DMA2/3+DMA0)");

static int uke_dpu9_dma_diag_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[256];
    buf[0] = '\0';
    uke_dpu9_format_dma_diag(buf, sizeof(buf));
    const size_t len = strlen(buf);
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_dma_diag,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_dma_diag_sysctl, "A",
            "SM7675 DPU 9.x DMA0/DMA1 & VBIF live register diagnostics");

static int uke_dpu9_ctl_dump_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[1536];
    buf[0] = '\0';
    uke_dpu9_format_ctl_dump(buf, sizeof(buf));
    const size_t len = strlen(buf);
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_ctl_dump,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_ctl_dump_sysctl, "A",
            "SM7675 DPU 9.x CTL0 & CTL1 non-zero register dump");

static int uke_dpu9_cur_mode_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = (int)__atomic_load_n(&native_dpu9_cur_mode, __ATOMIC_ACQUIRE);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (kauth_cred_getuid(kauth_cred_get()) != 0) return EPERM;
    if (value < 0 || value > 4) return EINVAL;
    __atomic_store_n(&native_dpu9_cur_mode, (int32_t)value, __ATOMIC_RELEASE);
    return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_cur_mode,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_cur_mode_sysctl, "I",
            "DPU9 hw-cursor mode (0=DMA0+1, 1=DMA0+2, 2=DMA0+2 min4px, 3=DMA0 unsplit, 4=off)");

static int uke_dpu9_pipe_dump_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    char buf[1536];
    buf[0] = '\0';
    uke_dpu9_format_pipe_dump(buf, sizeof(buf));
    const size_t len = strlen(buf);
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, unixnu_dpu9_pipe_dump,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, uke_dpu9_pipe_dump_sysctl, "A",
            "SM7675 DPU 9.x VIG0/1 DMA0/1/2 LM0/1 & SMMU FSR live dump");

void uke_dpu9_sysctl_anchor(void) {}
