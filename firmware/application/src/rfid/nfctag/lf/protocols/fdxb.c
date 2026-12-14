#include "fdxb.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/diphase.h"

/*
 * FDXB LF tag protocol: ASK/biphase (differential biphase), 128 bits per frame.
 *
 * Raw-frame passthrough: data[] holds the complete on-air frame (preamble
 * included), MSB first, 16 bytes.  The decoder validates the frame per the
 * Proxmark3 reference and stores it unchanged; the modulator replays it
 * bit-for-bit.
 *
 * Polarity: PM3 uses ASKbiphaseDemod invert=1, which equals the diphase.c convention
 * (mid-bit transition present = 0, absent = 1); stored frame bits == diphase.c bits.
 */

#define FDXB_RAW_SIZE (128)
#define FDXB_FRAME_BYTES (16)
// 2 half-bit entries per bit * 2 passes (double-frame).  The frame is encoded
// twice with the line level persisting between passes so the looped PWM
// buffer has a clean biphase boundary regardless of the zero-bit parity.
#define FDXB_PWM_SIZE (FDXB_RAW_SIZE * 2 * 2)
// PWM ticks per half-bit (1 tick = 1 carrier cycle)
#define FDXB_HALF_TICKS (16)

#define FDXB_READ_TIME1_BASE (0x20)
#define FDXB_READ_TIME2_BASE (0x30)
#define FDXB_READ_TIME3_BASE (0x40)
#define FDXB_READ_JITTER_TIME_BASE (0x07)

#define NRF_LOG_MODULE_NAME fdxb_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_fdxb_pwm_seq_vals[FDXB_PWM_SIZE] = {};

nrf_pwm_sequence_t const m_fdxb_pwm_seq = {
    .values.p_wave_form = m_fdxb_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_fdxb_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[FDXB_FRAME_BYTES];
    // 128-bit sliding window of received bits (newest bit = LSB of lo)
    uint64_t hi;
    uint64_t lo;
    uint8_t count;
    diphase *modem;
} fdxb_codec;

// Bit k of a frame, MSB first.
static inline uint8_t fdxb_bit(const uint8_t *f, int k) {
    return (f[k >> 3] >> (7 - (k & 7))) & 1;
}

// CRC-16 as crc16_fdxb(): poly 0x1021, init 0, refin=false, refout=true,
// computed over the 8 data bytes taken MSB-first from the on-air stream.
static uint16_t fdxb_crc16(const uint8_t *d, int n) {
    uint16_t crc = 0;
    for (int i = 0; i < n; i++) {
        crc ^= (uint16_t)d[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    // refout: reflect the 16-bit result
    uint16_t r = 0;
    for (int b = 0; b < 16; b++) {
        if (crc & (1u << b)) {
            r |= (uint16_t)(1u << (15 - b));
        }
    }
    return r;
}

static uint8_t fdxb_reflect8(uint8_t v) {
    uint8_t r = 0;
    for (int b = 0; b < 8; b++) {
        if (v & (1u << b)) {
            r |= (uint8_t)(1u << (7 - b));
        }
    }
    return r;
}

/*
 * Frame: bits 0-9 zero, bit 10 one (preamble 00000000001), then 13 groups of
 * 9 bits (8 data bits + a trailing marker bit 1) = 117 bits.  Total 128.
 * Group g (0..12) starts at bit 11 + 9g.  Groups 0-7 are the 64-bit ID, groups 8-9
 * the CRC (low byte first), groups 10-12 the trailer.  Bytes are transmitted
 * LSB first, so the CRC input byte is the MSB-first read of each group.
 */
static bool fdxb_frame_valid(const uint8_t *f) {
    for (int i = 0; i < 10; i++) {
        if (fdxb_bit(f, i)) {
            return false;
        }
    }
    if (!fdxb_bit(f, 10)) {
        return false;
    }

    uint8_t grp[13];
    for (int g = 0; g < 13; g++) {
        int start = 11 + 9 * g;
        uint8_t v = 0;
        for (int b = 0; b < 8; b++) {
            v = (uint8_t)((v << 1) | fdxb_bit(f, start + b));
        }
        grp[g] = v;
        if (!fdxb_bit(f, start + 8)) {  // marker bit must be 1
            return false;
        }
    }

    uint16_t crc_rx = (uint16_t)fdxb_reflect8(grp[8]) | ((uint16_t)fdxb_reflect8(grp[9]) << 8);
    return fdxb_crc16(grp, 8) == crc_rx;
}

static bool fdxb_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - FDXB_READ_JITTER_TIME_BASE) &&
           interval <= (base + FDXB_READ_JITTER_TIME_BASE);
}

static uint8_t fdxb_period(uint8_t interval) {
    if (fdxb_get_time(interval, FDXB_READ_TIME1_BASE)) {
        return 0;
    }
    if (fdxb_get_time(interval, FDXB_READ_TIME2_BASE)) {
        return 1;
    }
    if (fdxb_get_time(interval, FDXB_READ_TIME3_BASE)) {
        return 2;
    }
    return 3;
}

static fdxb_codec *fdxb_alloc(void) {
    fdxb_codec *codec = malloc(sizeof(fdxb_codec));
    codec->modem = malloc(sizeof(diphase));
    codec->modem->rp = fdxb_period;
    return codec;
}

static void fdxb_free(fdxb_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
}

static uint8_t *fdxb_get_data(fdxb_codec *d) {
    return d->data;
}

static void fdxb_decoder_start(fdxb_codec *d, uint8_t format) {
    memset(d->data, 0, FDXB_FRAME_BYTES);
    d->hi = 0;
    d->lo = 0;
    d->count = 0;
    diphase_reset(d->modem);
}

static bool fdxb_decode_feed(fdxb_codec *d, bool bit) {
    // diphase.c bit -> stored frame bit (no inversion)
    bool b = bit;
    d->hi = (d->hi << 1) | (d->lo >> 63);
    d->lo = (d->lo << 1) | (b ? 1 : 0);
    if (d->count < FDXB_RAW_SIZE) {
        d->count++;
    }
    if (d->count < FDXB_RAW_SIZE) {
        return false;
    }

    // Extract the newest FDXB_RAW_SIZE bits as an MSB-first byte array.
    uint8_t frame[FDXB_FRAME_BYTES];
    memset(frame, 0, sizeof(frame));
    for (int k = 0; k < FDXB_RAW_SIZE; k++) {
        int pos = FDXB_RAW_SIZE - 1 - k;  // distance from the newest bit
        uint8_t v = (pos < 64) ? (uint8_t)((d->lo >> pos) & 1) : (uint8_t)((d->hi >> (pos - 64)) & 1);
        frame[k >> 3] |= (uint8_t)(v << (7 - (k & 7)));
    }

    if (!fdxb_frame_valid(frame)) {
        return false;
    }
    memcpy(d->data, frame, FDXB_FRAME_BYTES);
    return true;
}

static bool fdxb_decoder_feed(fdxb_codec *d, uint16_t interval) {
    bool bits[2] = {0};
    int8_t bitlen = 0;
    diphase_feed(d->modem, (uint8_t)interval, bits, &bitlen);
    if (bitlen == -1) {
        d->hi = 0;
        d->lo = 0;
        d->count = 0;
        return false;
    }
    for (int i = 0; i < bitlen; i++) {
        if (fdxb_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
}

/*
 * Biphase modulator: replay the raw frame as inverted diphase (diphase.c
 * convention).  Each bit = two half-bit PWM entries.
 *   - Boundary transition: always (level flips at the start of each bit).
 *   - diphase bit 1: no mid-bit transition.
 *   - diphase bit 0: mid-bit transition.
 * Constant-level PWM: compare 0 = LOW, counter_top+1 = HIGH.
 * The frame is emitted twice with the level carried over (double-frame trick,
 * same as jablotron.c) so the looped PWM stream has no broken transition.
 */
static const nrf_pwm_sequence_t *fdxb_modulator(fdxb_codec *d, uint8_t *buf) {
    bool level = false;  // carries across both passes
    int out = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < FDXB_RAW_SIZE; i++) {
            bool bit = fdxb_bit(buf, i);

            // Boundary transition: always flip
            level = !level;
            m_fdxb_pwm_seq_vals[out].channel_0 = level ? FDXB_HALF_TICKS : 0;
            m_fdxb_pwm_seq_vals[out].counter_top = FDXB_HALF_TICKS - 1;
            out++;

            // Mid-bit transition for diphase bit 0
            if (!bit) {
                level = !level;
            }

            m_fdxb_pwm_seq_vals[out].channel_0 = level ? FDXB_HALF_TICKS : 0;
            m_fdxb_pwm_seq_vals[out].counter_top = FDXB_HALF_TICKS - 1;
            out++;
        }
    }
    return &m_fdxb_pwm_seq;
}

const protocol fdxb = {
    .tag_type = TAG_TYPE_FDXB,
    .data_size = FDXB_DATA_SIZE,
    .alloc = (codec_alloc)fdxb_alloc,
    .free = (codec_free)fdxb_free,
    .get_data = (codec_get_data)fdxb_get_data,
    .modulator = (modulator)fdxb_modulator,
    .decoder =
        {
            .start = (decoder_start)fdxb_decoder_start,
            .feed = (decoder_feed)fdxb_decoder_feed,
        },
};
