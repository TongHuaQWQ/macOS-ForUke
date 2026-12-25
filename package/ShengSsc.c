/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal SM7675 ADSP SSC (SNS_CLIENT_SVC, QMI service 0x190) accelerometer client over ShengQrtr.
 * Queries the "accel" SUID when 0x190 appears on QRTR, enables a 10 Hz stream if available,
 * feeds SensorsOrient for 4-way orientation edges, and publishes diagnostics in native_ssc_text. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "QcomQrtr.h"
#include "SensorsPb.h"
#include "SensorsSsc.h"
#include "SensorsFixed.h"
#include "SensorsOrient.h"

/* [0] stage (0 init, 1 bound, 2 suid_sent, 3 suid_rx, 4 stream_sent, 5 streaming),
 * [1] suid_count, [2] sample_count, [3] orient_state (SNO_*), [4] orient_seq,
 * [5] mx (milli m/s^2), [6] my, [7] mz */
volatile int32_t native_ssc_stats[8];
char native_ssc_text[160];

/* [0] als_stage (0 init, 1 suid_sent, 2 suid_rx, 3 stream_sent, 4 streaming),
 * [1] als_samples, [2] lux_milli, [3] cct_kelvin_est (from RGB),
 * [4] rgb_stage, [5] rgb_samples, [6] rgb_c_or_r_milli, [7] rgb_g_milli */
volatile int32_t native_als_stats[8];
/* [0]=R_milli, [1]=G_milli, [2]=B_milli, [3]=CCT_K (estimated from STK3BCX raw[3..5]) */
volatile int32_t native_als_rgb[4];
char native_als_text[192];
static int32_t gAlsRawCnt = 0;
static int32_t gAlsRawData[6];

static int32_t estimateCctKelvin(int32_t r_m, int32_t g_m, int32_t b_m)
{
    if (r_m <= 0 && g_m <= 0 && b_m <= 0) return 0;
    /* Integer-safe sRGB -> CIE XYZ (scaled by 1000) and McCamy CCT approximation. */
    const int64_t r = r_m > 0 ? r_m : 0;
    const int64_t g = g_m > 0 ? g_m : 0;
    const int64_t b = b_m > 0 ? b_m : 0;
    const int64_t X = 412 * r + 358 * g + 180 * b;
    const int64_t Y = 213 * r + 715 * g +  72 * b;
    const int64_t Z =  19 * r + 119 * g + 950 * b;
    const int64_t sum = X + Y + Z;
    if (sum <= 0) return 6500;
    /* Chromaticity x, y in 1e-4 units. */
    const int64_t x4 = (X * 10000LL) / sum;
    const int64_t y4 = (Y * 10000LL) / sum;
    const int64_t denom = 1858LL - y4;
    if (denom >= -50 && denom <= 50) return 6500;
    /* n = (x - 0.3320) / (0.1858 - y), scaled by 1000 */
    const int64_t n = ((x4 - 3320LL) * 1000LL) / denom;
    /* CCT = 449*n^3 + 3525*n^2 + 6823.3*n + 5520.33 (using integer n in 1e-3 units) */
    const int64_t n2 = (n * n) / 1000LL;
    const int64_t n3 = (n2 * n) / 1000LL;
    int64_t cct = (449LL * n3) / 1000LL + (3525LL * n2) / 1000LL + (6823LL * n) / 1000LL + 5520LL;
    if (cct < 2800) cct = 2800;
    if (cct > 8500) cct = 8500;
    return (int32_t)cct;
}

enum { kSscPort = 2 };

static uint16_t gTxId = 1;
static uint32_t gRemoteNode = 0;
static uint32_t gRemotePort = 0;
static int gBound = 0;
static int gSuidSent = 0;
static int gStreamSent = 0;
static int gHasAccel = 0;
static int gAlsSuidSent = 0;
static int gAlsStreamSent = 0;
static int gHasAls = 0;
static int gCctSuidSent = 0;
static int gCctStreamSent = 0;
static int gHasCct = 0;
static char gLastOtherDt[24];
static int32_t gLastOtherCnt = -1;
static SscSuid gAccelSuid;
static SscSuid gAlsSuid;
static SscSuid gCctSuid;
static SnoState gOrient;
static uint32_t gRxCount = 0;
static uint32_t gRespOk = 0;
static uint32_t gRespErr = 0;
static uint32_t gLastErr = 0;
static uint64_t gSampleTickMs = 0;

static void appendStr(char *out, unsigned *at, unsigned cap, const char *s)
{
    while (*s && *at + 1 < cap) out[(*at)++] = *s++;
}

static void appendInt(char *out, unsigned *at, unsigned cap, int32_t v)
{
    char buf[16];
    unsigned n = 0;
    uint32_t u;
    if (v < 0) {
        if (*at + 1 < cap) out[(*at)++] = '-';
        u = (uint32_t)(-(v + 1)) + 1u;
    } else {
        u = (uint32_t)v;
    }
    do { buf[n++] = (char)('0' + (u % 10u)); u /= 10u; } while (u && n < sizeof(buf));
    while (n && *at + 1 < cap) out[(*at)++] = buf[--n];
}

static void appendHex64(char *out, unsigned *at, unsigned cap, uint64_t v)
{
    for (int shift = 60; shift >= 0 && *at + 1 < cap; shift -= 4)
        out[(*at)++] = "0123456789abcdef"[(v >> shift) & 15u];
}

static void updateText(void)
{
    unsigned at = 0;
    const unsigned cap = sizeof(native_ssc_text);
    appendStr(native_ssc_text, &at, cap, "st=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[0]);
    appendStr(native_ssc_text, &at, cap, " rx=");
    appendInt(native_ssc_text, &at, cap, (int32_t)gRxCount);
    appendStr(native_ssc_text, &at, cap, " rsp=");
    appendInt(native_ssc_text, &at, cap, (int32_t)gRespOk);
    appendStr(native_ssc_text, &at, cap, "/");
    appendInt(native_ssc_text, &at, cap, (int32_t)gRespErr);
    if (gLastErr) {
        appendStr(native_ssc_text, &at, cap, " err=");
        appendInt(native_ssc_text, &at, cap, (int32_t)gLastErr);
    }
    appendStr(native_ssc_text, &at, cap, " suid=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[1]);
    if (gHasAccel) {
        appendStr(native_ssc_text, &at, cap, "(");
        appendHex64(native_ssc_text, &at, cap, gAccelSuid.low);
        appendStr(native_ssc_text, &at, cap, ")");
    }
    appendStr(native_ssc_text, &at, cap, " smp=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[2]);
    appendStr(native_ssc_text, &at, cap, " xyz=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[5]);
    appendStr(native_ssc_text, &at, cap, ",");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[6]);
    appendStr(native_ssc_text, &at, cap, ",");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[7]);
    appendStr(native_ssc_text, &at, cap, " ori=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[3]);
    appendStr(native_ssc_text, &at, cap, " seq=");
    appendInt(native_ssc_text, &at, cap, native_ssc_stats[4]);
    native_ssc_text[at] = 0;

    unsigned aat = 0;
    const unsigned acap = sizeof(native_als_text);
    appendStr(native_als_text, &aat, acap, "als=");
    appendInt(native_als_text, &aat, acap, native_als_stats[0]);
    appendStr(native_als_text, &aat, acap, " n=");
    appendInt(native_als_text, &aat, acap, native_als_stats[1]);
    appendStr(native_als_text, &aat, acap, " lux_m=");
    appendInt(native_als_text, &aat, acap, native_als_stats[2]);
    appendStr(native_als_text, &aat, acap, " rgb=");
    appendInt(native_als_text, &aat, acap, native_als_stats[4]);
    appendStr(native_als_text, &aat, acap, " rn=");
    appendInt(native_als_text, &aat, acap, native_als_stats[5]);
    appendStr(native_als_text, &aat, acap, " rg=");
    appendInt(native_als_text, &aat, acap, native_als_stats[6]);
    appendStr(native_als_text, &aat, acap, ",");
    appendInt(native_als_text, &aat, acap, native_als_stats[7]);
    appendStr(native_als_text, &aat, acap, ",");
    appendInt(native_als_text, &aat, acap, native_als_stats[3]);
    if (gLastOtherDt[0]) {
        appendStr(native_als_text, &aat, acap, " dt=");
        appendStr(native_als_text, &aat, acap, gLastOtherDt);
        appendStr(native_als_text, &aat, acap, ":");
        appendInt(native_als_text, &aat, acap, gLastOtherCnt);
    }
    if (gAlsRawCnt > 0) {
        appendStr(native_als_text, &aat, acap, " raw=");
        appendInt(native_als_text, &aat, acap, gAlsRawCnt);
        appendStr(native_als_text, &aat, acap, ":");
        for (int i = 0; i < gAlsRawCnt && i < 6; ++i) {
            if (i) appendStr(native_als_text, &aat, acap, ",");
            appendInt(native_als_text, &aat, acap, gAlsRawData[i]);
        }
    }
    native_als_text[aat] = 0;
}

static int sendSscReq(QcomQrtr *q, const SscSuid *suid, uint32_t msg_id,
                      const uint8_t *payload, uint32_t payload_len)
{
    uint8_t msg[384];
    uint8_t qmi[448];
    const uint32_t mlen = ssc_build_request(msg, sizeof(msg), suid, msg_id,
                                            SSC_DELIVERY_WAKEUP, payload, payload_len, -1);
    if (!mlen) return -1;
    const uint32_t qlen = ssc_build_qmi_request(qmi, sizeof(qmi), gTxId++, msg, mlen, -1);
    if (!qlen) return -1;
    return qcom_qrtr_send_data(q, kSscPort, gRemoteNode, gRemotePort, qmi, qlen);
}

static void startSensorStream(QcomQrtr *q, const SscSuid *suid, uint32_t rate_bits, int *sent_flag,
                              volatile int32_t *stage_out, int32_t stage_val)
{
    if (*sent_flag) return;
    uint8_t cfg[32];
    const uint32_t clen = ssc_build_sensor_config(cfg, sizeof(cfg), rate_bits);
    if (!clen) return;
    if (sendSscReq(q, suid, SSC_MSG_SENSOR_CONFIG, cfg, clen) == 0) {
        *sent_flag = 1;
        *stage_out = stage_val;
        updateText();
    }
}

static void startAccelStream(QcomQrtr *q)
{
    if (!gHasAccel || gStreamSent) return;
    /* 10.0 Hz IEEE-754 float32 = 0x41200000 */
    startSensorStream(q, &gAccelSuid, 0x41200000u, &gStreamSent, &native_ssc_stats[0], 4);
}

static void sscReceive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                       uint32_t from_port, const uint8_t *data, uint32_t length)
{
    (void)context; (void)port; (void)node; (void)from_port;
    gRxCount++;
    SscQmi m;
    if (ssc_qmi_parse(data, length, &m) != 0) {
        updateText();
        return;
    }
    if (m.type == SSC_QMI_RESPONSE && m.message == SSC_QMI_REQ) {
        SscResponse r;
        if (ssc_qmi_response(&m, &r) == 0 && ssc_response_ok(&r)) {
            gRespOk++;
        } else {
            gRespErr++;
            gLastErr = (uint32_t)r.error;
        }
        updateText();
        return;
    }
    if (m.type == SSC_QMI_INDICATION &&
        (m.message == SSC_QMI_REPORT || m.message == SSC_QMI_JUMBO_REPORT)) {
        int has_client = 0;
        uint64_t client_id = 0;
        const uint8_t *evmsg = NULL;
        uint32_t evlen = 0;
        if (ssc_qmi_report(&m, &has_client, &client_id, &evmsg, &evlen) != 0) {
            updateText();
            return;
        }
        SscEvents evs;
        if (ssc_events_open(&evs, evmsg, evlen) != 0) {
            updateText();
            return;
        }
        SscEvent ev;
        while (ssc_events_next(&evs, &ev) == 1) {
            if (evs.has_suid && ssc_suid_equal(&evs.suid, &ssc_suid_lookup) &&
                ev.msg_id == SSC_MSG_SUID_EVENT) {
                SscSuidEvent se;
                if (ssc_parse_suid_event(ev.payload, ev.length, &se) == 0) {
                    native_ssc_stats[1] = (int32_t)se.count;
                    if (native_ssc_stats[0] < 3) native_ssc_stats[0] = 3;
                    if (se.count > 0 && strcmp(se.data_type, "accel") == 0) {
                        gAccelSuid = se.suid[0];
                        gHasAccel = 1;
                        startAccelStream(q);
                    } else if (se.count > 0 && strcmp(se.data_type, "ambient_light") == 0) {
                        gAlsSuid = se.suid[0];
                        gHasAls = 1;
                        if (native_als_stats[0] < 2) native_als_stats[0] = 2;
                        /* 2.0 Hz IEEE-754 float32 = 0x40000000 */
                        startSensorStream(q, &gAlsSuid, 0x40000000u, &gAlsStreamSent, &native_als_stats[0], 3);
                    } else if (se.count > 0 && strcmp(se.data_type, "rgb") == 0) {
                        gCctSuid = se.suid[0];
                        gHasCct = 1;
                        if (native_als_stats[4] < 2) native_als_stats[4] = 2;
                        startSensorStream(q, &gCctSuid, 0x40000000u, &gCctStreamSent, &native_als_stats[4], 3);
                    } else if (strcmp(se.data_type, "accel") != 0 && strcmp(se.data_type, "ambient_light") != 0) {
                        unsigned n = 0;
                        while (se.data_type[n] && n + 1 < sizeof(gLastOtherDt)) {
                            gLastOtherDt[n] = se.data_type[n];
                            n++;
                        }
                        gLastOtherDt[n] = 0;
                        gLastOtherCnt = (int32_t)se.count;
                    }
                }
            } else if (gHasAccel && evs.has_suid && ssc_suid_equal(&evs.suid, &gAccelSuid) &&
                       ev.msg_id == SSC_MSG_SENSOR_EVENT) {
                SscSensorEvent se;
                if (ssc_parse_sensor_event(ev.payload, ev.length, &se) == 0 && se.count >= 3) {
                    native_ssc_stats[0] = 5;
                    native_ssc_stats[2] = native_ssc_stats[2] + 1;
                    native_ssc_stats[5] = sfx_milli(se.data[0]);
                    native_ssc_stats[6] = sfx_milli(se.data[1]);
                    native_ssc_stats[7] = sfx_milli(se.data[2]);
                    const int32_t ax = sfx_accel_ios(se.data[0]);
                    const int32_t ay = sfx_accel_ios(se.data[1]);
                    const int32_t az = sfx_accel_ios(se.data[2]);
                    /* 10 Hz stream -> ~100 ms per sample */
                    gSampleTickMs += 100u;
                    const int st = sno_update(&gOrient, ax, ay, az, gSampleTickMs);
                    if (st > 0) {
                        native_ssc_stats[3] = st;
                        native_ssc_stats[4] = native_ssc_stats[4] + 1;
                    }
                }
            } else if (gHasAls && evs.has_suid && ssc_suid_equal(&evs.suid, &gAlsSuid) &&
                       ev.msg_id == SSC_MSG_SENSOR_EVENT) {
                SscSensorEvent se;
                if (ssc_parse_sensor_event(ev.payload, ev.length, &se) == 0 && se.count >= 1) {
                    native_als_stats[0] = 4;
                    native_als_stats[1] = native_als_stats[1] + 1;
                    native_als_stats[2] = sfx_milli(se.data[0]);
                    gAlsRawCnt = (int32_t)(se.count < 6 ? se.count : 6);
                    for (int i = 0; i < gAlsRawCnt; ++i) {
                        gAlsRawData[i] = sfx_milli(se.data[i]);
                    }
                    if (gAlsRawCnt >= 6) {
                        native_als_rgb[0] = gAlsRawData[3];
                        native_als_rgb[1] = gAlsRawData[4];
                        native_als_rgb[2] = gAlsRawData[5];
                        native_als_rgb[3] = estimateCctKelvin(gAlsRawData[3], gAlsRawData[4], gAlsRawData[5]);
                        native_als_stats[6] = gAlsRawData[3];
                        native_als_stats[7] = gAlsRawData[4];
                        native_als_stats[3] = native_als_rgb[3];
                    } else if (se.count >= 2 && !gHasCct) {
                        native_als_stats[3] = sfx_milli(se.data[1]);
                    }
                }
            } else if (gHasCct && evs.has_suid && ssc_suid_equal(&evs.suid, &gCctSuid) &&
                       ev.msg_id == SSC_MSG_SENSOR_EVENT) {
                SscSensorEvent se;
                if (ssc_parse_sensor_event(ev.payload, ev.length, &se) == 0 && se.count >= 3) {
                    native_als_stats[4] = 4;
                    native_als_stats[5] = native_als_stats[5] + 1;
                    native_als_stats[6] = sfx_milli(se.data[0]);
                    native_als_stats[7] = sfx_milli(se.data[1]);
                    native_als_stats[3] = sfx_milli(se.data[2]);
                }
            }
        }
        updateText();
    }
}

void sheng_ssc_attach(QcomQrtr *q)
{
    if (!q || gBound) return;
    sno_init(&gOrient);
    if (qcom_qrtr_add_client(q, kSscPort, sscReceive, NULL) == 0) {
        gBound = 1;
        native_ssc_stats[0] = 1;
        updateText();
    }
}

void sheng_ssc_reset(void)
{
    gSuidSent = 0;
    gStreamSent = 0;
    gHasAccel = 0;
    gAlsSuidSent = 0;
    gAlsStreamSent = 0;
    gHasAls = 0;
    gCctSuidSent = 0;
    gCctStreamSent = 0;
    gHasCct = 0;
    gRemoteNode = 0;
    gRemotePort = 0;
    gSampleTickMs = 0;
    sno_init(&gOrient);
    native_ssc_stats[0] = gBound ? 1 : 0;
    native_als_stats[0] = 0;
    native_als_stats[4] = 0;
    updateText();
}

void sheng_ssc_poll(QcomQrtr *q)
{
    if (!q || !gBound) return;
    if (!gSuidSent) {
        const int idx = qcom_qrtr_find_remote(q, SSC_QMI_SERVICE);
        if (idx < 0) return;
        gRemoteNode = q->remote[idx].node;
        gRemotePort = q->remote[idx].port;
        uint8_t suid_req[64];
        const uint32_t rlen = ssc_build_suid_req(suid_req, sizeof(suid_req), "accel", 1, 1);
        if (!rlen) return;
        if (sendSscReq(q, &ssc_suid_lookup, SSC_MSG_SUID_REQ, suid_req, rlen) == 0) {
            gSuidSent = 1;
            native_ssc_stats[0] = 2;
            updateText();
        }
        return;
    }
    if (!gAlsSuidSent) {
        uint8_t suid_req[64];
        const uint32_t rlen = ssc_build_suid_req(suid_req, sizeof(suid_req), "ambient_light", 1, 1);
        if (rlen && sendSscReq(q, &ssc_suid_lookup, SSC_MSG_SUID_REQ, suid_req, rlen) == 0) {
            gAlsSuidSent = 1;
            native_als_stats[0] = 1;
            updateText();
        }
        return;
    }
    if (!gCctSuidSent) {
        uint8_t suid_req[64];
        const uint32_t rlen = ssc_build_suid_req(suid_req, sizeof(suid_req), "rgb", 1, 1);
        if (rlen && sendSscReq(q, &ssc_suid_lookup, SSC_MSG_SUID_REQ, suid_req, rlen) == 0) {
            gCctSuidSent = 1;
            native_als_stats[4] = 1;
            updateText();
        }
    }
}
