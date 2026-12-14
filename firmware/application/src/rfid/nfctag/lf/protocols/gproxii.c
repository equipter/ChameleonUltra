#include "gproxii.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/diphase.h"

/*
 * GPROXII LF tag protocol: ASK/biphase (differential biphase), 96 bits per frame.
 *
 * Raw-frame passthrough: data[] holds the complete on-air frame (preamble
 * included), MSB first, 12 bytes.  The decoder validates the frame per the
 * Proxmark3 reference and stores it unchanged; the modulator replays it
 * bit-for-bit.
 *
 * Polarity: PM3 uses invert=0 (bit 1 = mid-bit transition), the complement of diphase.c.
 * The stored frame is kept in Proxmark bit order; bits are inverted on decode and on modulate.
 */

#define GPROXII_RAW_SIZE (96)
#define GPROXII_FRAME_BYTES (12)
// 2 half-bit entries per bit * 2 passes (double-frame).  The frame is encoded
// twice with the line level persisting between passes so the looped PWM
// buffer has a clean biphase boundary regardless of the zero-bit parity.
#define GPROXII_PWM_SIZE (GPROXII_RAW_SIZE * 2 * 2)
// PWM ticks per half-bit (1 tick = 1 carrier cycle)
#define GPROXII_HALF_TICKS (32)

#define GPROXII_READ_TIME1_BASE (0x40)
#define GPROXII_READ_TIME2_BASE (0x60)
#define GPROXII_READ_TIME3_BASE (0x80)
#define GPROXII_READ_JITTER_TIME_BASE (0x10)

#define NRF_LOG_MODULE_NAME gproxii_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_gproxii_pwm_seq_vals[GPROXII_PWM_SIZE] = {};

nrf_pwm_sequence_t const m_gproxii_pwm_seq = {
    .values.p_wave_form = m_gproxii_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_gproxii_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[GPROXII_FRAME_BYTES];
    // 128-bit sliding window of received bits (newest bit = LSB of lo)
    uint64_t hi;
    uint64_t lo;
    uint8_t count;
    diphase *modem;
} gproxii_codec;

// Bit k of a frame, MSB first.
static inline uint8_t gproxii_bit(const uint8_t *f, int k) {
    return (f[k >> 3] >> (7 - (k & 7))) & 1;
}

/*
 * Frame (Proxmark bit order): bits 0-5 = 111110 preamble, then 18 groups of
 * 5 bits whose last bit is a 0 spacer, i.e. bit 5 and bits 10,15,...,95 are 0.
 * 96 bits total.  Proxmark validates preamble + spacers (removeParity type 3);
 * the 72 payload bits are XOR-obfuscated and have no checksum of their own.
 */
static bool gproxii_frame_valid(const uint8_t *f) {
    for (int i = 0; i < 5; i++) {
        if (!gproxii_bit(f, i)) {
            return false;
        }
    }
    for (int i = 5; i < 96; i += 5) {
        if (gproxii_bit(f, i)) {
            return false;
        }
    }
    return true;
}

static bool gproxii_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - GPROXII_READ_JITTER_TIME_BASE) &&
           interval <= (base + GPROXII_READ_JITTER_TIME_BASE);
}

static uint8_t gproxii_period(uint8_t interval) {
    if (gproxii_get_time(interval, GPROXII_READ_TIME1_BASE)) {
        return 0;
    }
    if (gproxii_get_time(interval, GPROXII_READ_TIME2_BASE)) {
        return 1;
    }
    if (gproxii_get_time(interval, GPROXII_READ_TIME3_BASE)) {
        return 2;
    }
    return 3;
}

static gproxii_codec *gproxii_alloc(void) {
    gproxii_codec *codec = malloc(sizeof(gproxii_codec));
    codec->modem = malloc(sizeof(diphase));
    codec->modem->rp = gproxii_period;
    return codec;
}

static void gproxii_free(gproxii_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
}

static uint8_t *gproxii_get_data(gproxii_codec *d) {
    return d->data;
}

static void gproxii_decoder_start(gproxii_codec *d, uint8_t format) {
    memset(d->data, 0, GPROXII_FRAME_BYTES);
    d->hi = 0;
    d->lo = 0;
    d->count = 0;
    diphase_reset(d->modem);
}

static bool gproxii_decode_feed(gproxii_codec *d, bool bit) {
    // diphase.c bit -> stored frame bit (inverted)
    bool b = !bit;
    d->hi = (d->hi << 1) | (d->lo >> 63);
    d->lo = (d->lo << 1) | (b ? 1 : 0);
    if (d->count < GPROXII_RAW_SIZE) {
        d->count++;
    }
    if (d->count < GPROXII_RAW_SIZE) {
        return false;
    }

    // Extract the newest GPROXII_RAW_SIZE bits as an MSB-first byte array.
    uint8_t frame[GPROXII_FRAME_BYTES];
    memset(frame, 0, sizeof(frame));
    for (int k = 0; k < GPROXII_RAW_SIZE; k++) {
        int pos = GPROXII_RAW_SIZE - 1 - k;  // distance from the newest bit
        uint8_t v = (pos < 64) ? (uint8_t)((d->lo >> pos) & 1) : (uint8_t)((d->hi >> (pos - 64)) & 1);
        frame[k >> 3] |= (uint8_t)(v << (7 - (k & 7)));
    }

    if (!gproxii_frame_valid(frame)) {
        return false;
    }
    memcpy(d->data, frame, GPROXII_FRAME_BYTES);
    return true;
}

static bool gproxii_decoder_feed(gproxii_codec *d, uint16_t interval) {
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
        if (gproxii_decode_feed(d, bits[i])) {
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
static const nrf_pwm_sequence_t *gproxii_modulator(gproxii_codec *d, uint8_t *buf) {
    bool level = false;  // carries across both passes
    int out = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < GPROXII_RAW_SIZE; i++) {
            bool bit = !gproxii_bit(buf, i);

            // Boundary transition: always flip
            level = !level;
            m_gproxii_pwm_seq_vals[out].channel_0 = level ? GPROXII_HALF_TICKS : 0;
            m_gproxii_pwm_seq_vals[out].counter_top = GPROXII_HALF_TICKS - 1;
            out++;

            // Mid-bit transition for diphase bit 0
            if (!bit) {
                level = !level;
            }

            m_gproxii_pwm_seq_vals[out].channel_0 = level ? GPROXII_HALF_TICKS : 0;
            m_gproxii_pwm_seq_vals[out].counter_top = GPROXII_HALF_TICKS - 1;
            out++;
        }
    }
    return &m_gproxii_pwm_seq;
}

const protocol gproxii = {
    .tag_type = TAG_TYPE_GPROXII,
    .data_size = GPROXII_DATA_SIZE,
    .alloc = (codec_alloc)gproxii_alloc,
    .free = (codec_free)gproxii_free,
    .get_data = (codec_get_data)gproxii_get_data,
    .modulator = (modulator)gproxii_modulator,
    .decoder =
        {
            .start = (decoder_start)gproxii_decoder_start,
            .feed = (decoder_feed)gproxii_decoder_feed,
        },
};
