#include "nedap.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/diphase.h"

/*
 * NEDAP LF tag protocol: ASK/biphase (differential biphase), 128 bits per frame.
 *
 * Raw-frame passthrough: data[] holds the complete on-air frame (preamble
 * included), MSB first, 16 bytes.  The decoder validates the frame per the
 * Proxmark3 reference and stores it unchanged; the modulator replays it
 * bit-for-bit.
 *
 * Polarity: PM3 uses ASKbiphaseDemod invert=1 == diphase.c convention; stored frame bits == diphase.c bits.
 */

#define NEDAP_RAW_SIZE (128)
#define NEDAP_FRAME_BYTES (16)
// 2 half-bit entries per bit * 2 passes (double-frame).  The frame is encoded
// twice with the line level persisting between passes so the looped PWM
// buffer has a clean biphase boundary regardless of the zero-bit parity.
#define NEDAP_PWM_SIZE (NEDAP_RAW_SIZE * 2 * 2)
// PWM ticks per half-bit (1 tick = 1 carrier cycle)
#define NEDAP_HALF_TICKS (32)

#define NEDAP_READ_TIME1_BASE (0x40)
#define NEDAP_READ_TIME2_BASE (0x60)
#define NEDAP_READ_TIME3_BASE (0x80)
#define NEDAP_READ_JITTER_TIME_BASE (0x10)

#define NRF_LOG_MODULE_NAME nedap_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_nedap_pwm_seq_vals[NEDAP_PWM_SIZE] = {};

nrf_pwm_sequence_t const m_nedap_pwm_seq = {
    .values.p_wave_form = m_nedap_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_nedap_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[NEDAP_FRAME_BYTES];
    // 128-bit sliding window of received bits (newest bit = LSB of lo)
    uint64_t hi;
    uint64_t lo;
    uint8_t count;
    diphase *modem;
} nedap_codec;

// Bit k of a frame, MSB first.
static inline uint8_t nedap_bit(const uint8_t *f, int k) {
    return (f[k >> 3] >> (7 - (k & 7))) & 1;
}

// CRC-16/XMODEM: poly 0x1021, init 0, no reflection.
static uint16_t nedap_crc16(const uint8_t *d, int n) {
    uint16_t crc = 0;
    for (int i = 0; i < n; i++) {
        crc ^= (uint16_t)d[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

// Even-parity bit of the first 8 bytes (data[7] bit 0 excluded).
static uint8_t nedap_parity(const uint8_t *d) {
    uint8_t v = d[7] & 0xFE;
    for (int i = 0; i < 7; i++) {
        v ^= d[i];
    }
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return v & 1;
}

static uint16_t nedap_identity_unpack(const uint8_t *d, uint8_t *payload) {
    for (int i = 0; i < 3; i++) {
        payload[i] = (uint8_t)((d[i] << 7) | (d[i + 1] >> 1));
    }
    payload[3] = (uint8_t)(((d[4] & 0x1e) << 3) | ((d[5] & 0x1e) >> 1));
    payload[4] = (uint8_t)(((d[6] & 0x1e) << 3) | ((d[7] & 0x1e) >> 1));
    uint8_t hi = (uint8_t)((d[3] << 7) | ((d[4] & 0xe0) >> 1) | ((d[4] & 1) << 3) | (d[5] >> 5));
    uint8_t lo = (uint8_t)((d[5] << 7) | ((d[6] & 0xe0) >> 1) | ((d[6] & 1) << 3) | (d[7] >> 5));
    return (uint16_t)(((uint16_t)hi << 8) | lo);
}

static uint16_t nedap_identity_unpack_ext(const uint8_t *d, uint8_t *payload) {
    for (int i = 0; i < 5; i++) {
        payload[i] = (uint8_t)((d[i] << (i + 1)) | (d[i + 1] >> (7 - i)));
    }
    return (uint16_t)(((d[5] & 1) << 15) | ((d[6] & 0xfc) << 7) | ((d[6] & 1) << 8) | d[7]);
}

static bool nedap_identity_ext_zeros(const uint8_t *d) {
    return (((d[0] & 0x80) | (d[1] & 0x40) | (d[2] & 0x20) | (d[3] & 0x10) | (d[4] & 0x08) | (d[5] & 0x06) | (d[6] & 0x02)) == 0);
}

/*
 * Mirrors Proxmark nedap_xs_identity_valid(d, 16).  Preamble is bits 0-10:
 * 1111111110 0 (d[0] == 0xFF, (d[1] & 0xE0) == 0x80).
 */
static bool nedap_frame_valid(const uint8_t *f) {
    uint8_t payload[5];
    if (f[0] != 0xFF || (f[1] & 0xE0) != 0x80) {
        return false;
    }
    if (nedap_parity(f) != (f[7] & 1)) {
        return false;
    }
    uint16_t chk = nedap_identity_unpack(f, payload);
    if (chk != nedap_crc16(payload, 5)) {
        return false;
    }
    if (!nedap_identity_ext_zeros(f + 8)) {
        return false;
    }
    chk = nedap_identity_unpack_ext(f + 8, payload);
    return chk == nedap_crc16(payload, 5);
}

static bool nedap_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - NEDAP_READ_JITTER_TIME_BASE) &&
           interval <= (base + NEDAP_READ_JITTER_TIME_BASE);
}

static uint8_t nedap_period(uint8_t interval) {
    if (nedap_get_time(interval, NEDAP_READ_TIME1_BASE)) {
        return 0;
    }
    if (nedap_get_time(interval, NEDAP_READ_TIME2_BASE)) {
        return 1;
    }
    if (nedap_get_time(interval, NEDAP_READ_TIME3_BASE)) {
        return 2;
    }
    return 3;
}

static nedap_codec *nedap_alloc(void) {
    nedap_codec *codec = malloc(sizeof(nedap_codec));
    codec->modem = malloc(sizeof(diphase));
    codec->modem->rp = nedap_period;
    return codec;
}

static void nedap_free(nedap_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
}

static uint8_t *nedap_get_data(nedap_codec *d) {
    return d->data;
}

static void nedap_decoder_start(nedap_codec *d, uint8_t format) {
    memset(d->data, 0, NEDAP_FRAME_BYTES);
    d->hi = 0;
    d->lo = 0;
    d->count = 0;
    diphase_reset(d->modem);
}

static bool nedap_decode_feed(nedap_codec *d, bool bit) {
    // diphase.c bit -> stored frame bit (no inversion)
    bool b = bit;
    d->hi = (d->hi << 1) | (d->lo >> 63);
    d->lo = (d->lo << 1) | (b ? 1 : 0);
    if (d->count < NEDAP_RAW_SIZE) {
        d->count++;
    }
    if (d->count < NEDAP_RAW_SIZE) {
        return false;
    }

    // Extract the newest NEDAP_RAW_SIZE bits as an MSB-first byte array.
    uint8_t frame[NEDAP_FRAME_BYTES];
    memset(frame, 0, sizeof(frame));
    for (int k = 0; k < NEDAP_RAW_SIZE; k++) {
        int pos = NEDAP_RAW_SIZE - 1 - k;  // distance from the newest bit
        uint8_t v = (pos < 64) ? (uint8_t)((d->lo >> pos) & 1) : (uint8_t)((d->hi >> (pos - 64)) & 1);
        frame[k >> 3] |= (uint8_t)(v << (7 - (k & 7)));
    }

    if (!nedap_frame_valid(frame)) {
        return false;
    }
    memcpy(d->data, frame, NEDAP_FRAME_BYTES);
    return true;
}

static bool nedap_decoder_feed(nedap_codec *d, uint16_t interval) {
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
        if (nedap_decode_feed(d, bits[i])) {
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
static const nrf_pwm_sequence_t *nedap_modulator(nedap_codec *d, uint8_t *buf) {
    bool level = false;  // carries across both passes
    int out = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < NEDAP_RAW_SIZE; i++) {
            bool bit = nedap_bit(buf, i);

            // Boundary transition: always flip
            level = !level;
            m_nedap_pwm_seq_vals[out].channel_0 = level ? NEDAP_HALF_TICKS : 0;
            m_nedap_pwm_seq_vals[out].counter_top = NEDAP_HALF_TICKS - 1;
            out++;

            // Mid-bit transition for diphase bit 0
            if (!bit) {
                level = !level;
            }

            m_nedap_pwm_seq_vals[out].channel_0 = level ? NEDAP_HALF_TICKS : 0;
            m_nedap_pwm_seq_vals[out].counter_top = NEDAP_HALF_TICKS - 1;
            out++;
        }
    }
    return &m_nedap_pwm_seq;
}

const protocol nedap = {
    .tag_type = TAG_TYPE_NEDAP,
    .data_size = NEDAP_DATA_SIZE,
    .alloc = (codec_alloc)nedap_alloc,
    .free = (codec_free)nedap_free,
    .get_data = (codec_get_data)nedap_get_data,
    .modulator = (modulator)nedap_modulator,
    .decoder =
        {
            .start = (decoder_start)nedap_decoder_start,
            .feed = (decoder_feed)nedap_decoder_feed,
        },
};
