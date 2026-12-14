#include "visa2000.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/manchester.h"

// ASK/Manchester RF/64, 96 bits, STT. Frame: "VIS2" (0x56495332), 32-bit id, 20 zero bits, 8-bit nibble parity, 4-bit nibble XOR checksum.

#define VISA2000_RAW_BITS (96) // full on-air frame, preamble included
#define VISA2000_PREAMBLE_LEN (32)
#define VISA2000_PREAMBLE (0x56495332)
#define VISA2000_PAIR (0) // 1: also require a second preamble exactly RAW_BITS later
#define VISA2000_NEED (VISA2000_RAW_BITS + (VISA2000_PAIR ? VISA2000_PREAMBLE_LEN : 0))
#define VISA2000_HIST_SIZE (256)

// Duration between edges (RF/64)
#define VISA2000_READ_TIME1_BASE (0x40)
#define VISA2000_READ_TIME2_BASE (0x60)
#define VISA2000_READ_TIME3_BASE (0x80)
#define VISA2000_READ_JITTER_TIME_BASE (0x10)

#define NRF_LOG_MODULE_NAME visa2000_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_visa2000_pwm_seq_vals[VISA2000_RAW_BITS] = {};

nrf_pwm_sequence_t const m_visa2000_pwm_seq = {
    .values.p_wave_form = m_visa2000_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_visa2000_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[VISA2000_DATA_SIZE];
    uint8_t hist[VISA2000_HIST_SIZE]; // ring of recent manchester bits (one per byte)
    uint8_t head;
    uint16_t filled;
    manchester *modem;
} visa2000_codec;

static uint32_t visa2000_bits(const uint8_t *fb, int start, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        v = (v << 1) | (fb[start + i] & 1);
    }
    return v;
}

static bool visa2000_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - VISA2000_READ_JITTER_TIME_BASE) &&
           interval <= (base + VISA2000_READ_JITTER_TIME_BASE);
}

static uint8_t visa2000_period(uint8_t interval) {
    if (visa2000_get_time(interval, VISA2000_READ_TIME1_BASE)) { // short/short
        return 0;
    }
    if (visa2000_get_time(interval, VISA2000_READ_TIME2_BASE)) { // short/long or long/short
        return 1;
    }
    if (visa2000_get_time(interval, VISA2000_READ_TIME3_BASE)) { // long/long
        return 2;
    }
    return 3; // Not manchester (or bad signal).
}

// Validate the frame body (preamble already matched). fb holds one bit per byte.
static bool visa2000_validate(const uint8_t *fb) {
    static const uint8_t par_lut[16] = {0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0};
    uint32_t id = visa2000_bits(fb, 32, 32);
    uint32_t raw3 = visa2000_bits(fb, 64, 32);
    uint8_t chk = 0;
    uint8_t par = 0;
    for (int i = 0; i < 32; i += 4) {
        uint8_t nib = (id >> i) & 0xF;
        chk ^= nib;
        par |= (uint8_t)(par_lut[nib] << (i / 4));
    }
    if ((raw3 & 0xF) != (chk & 0xF)) {
        return false;
    }
    return ((raw3 >> 4) & 0xFF) == par;
}

static visa2000_codec *visa2000_alloc(void) {
    visa2000_codec *codec = malloc(sizeof(visa2000_codec));
    codec->modem = malloc(sizeof(manchester));
    codec->modem->rp = visa2000_period;
    return codec;
};

static void visa2000_free(visa2000_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
};

static uint8_t *visa2000_get_data(visa2000_codec *d) {
    return d->data;
};

static void visa2000_decoder_start(visa2000_codec *d, uint8_t format) {
    memset(d->data, 0, VISA2000_DATA_SIZE);
    memset(d->hist, 0, sizeof(d->hist));
    d->head = 0;
    d->filled = 0;
    manchester_reset(d->modem);
};

// back = 0 is the newest bit
static inline uint8_t visa2000_bit_at(const visa2000_codec *d, uint16_t back) {
    return d->hist[(uint8_t)(d->head - 1 - back)];
}

// Try to find a complete frame ending at the newest bit. inv != 0 tries the
// complemented bitstream (manchester phase may be locked on the wrong polarity).
static bool visa2000_try(visa2000_codec *d, uint8_t inv) {
    uint8_t fb[VISA2000_RAW_BITS];
    const uint16_t off = VISA2000_PAIR ? VISA2000_PREAMBLE_LEN : 0;
    for (uint16_t j = 0; j < VISA2000_RAW_BITS; j++) {
        fb[j] = (visa2000_bit_at(d, (uint16_t)(VISA2000_RAW_BITS - 1 - j + off)) ^ inv) & 1;
    }
    for (uint16_t j = 0; j < VISA2000_PREAMBLE_LEN; j++) {
        uint8_t want = (uint8_t)((VISA2000_PREAMBLE >> (VISA2000_PREAMBLE_LEN - 1 - j)) & 1);
        if (fb[j] != want) {
            return false;
        }
#if VISA2000_PAIR
        if (((visa2000_bit_at(d, (uint16_t)(VISA2000_PREAMBLE_LEN - 1 - j)) ^ inv) & 1) != want) {
            return false;
        }
#endif
    }
    if (!visa2000_validate(fb)) {
        return false;
    }
    memset(d->data, 0, VISA2000_DATA_SIZE);
    for (uint16_t j = 0; j < VISA2000_RAW_BITS; j++) {
        if (fb[j]) {
            d->data[j >> 3] |= (uint8_t)(0x80 >> (j & 7));
        }
    }
    return true;
}

static bool visa2000_decode_feed(visa2000_codec *d, bool bit) {
    d->hist[d->head] = bit ? 1 : 0;
    d->head++;
    if (d->filled < VISA2000_HIST_SIZE) {
        d->filled++;
    }
    if (d->filled < VISA2000_NEED) {
        return false;
    }
    return visa2000_try(d, 0) || visa2000_try(d, 1);
}

static bool visa2000_decoder_feed(visa2000_codec *d, uint16_t interval) {
    bool bits[2] = {0};
    int8_t bitlen = 0;

    if (interval > 0xff) {
        interval = 0xff;
    }
    manchester_feed(d->modem, (uint8_t)interval, bits, &bitlen);
    if (bitlen == -1) {
        // not manchester (noise, or the sequence terminator): drop collected bits
        d->filled = 0;
        return false;
    }
    for (int i = 0; i < bitlen; i++) {
        if (visa2000_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
};

// Replay the stored raw frame (MSB first) bit for bit.
static const nrf_pwm_sequence_t *visa2000_modulator(visa2000_codec *d, uint8_t *buf) {
    for (int i = 0; i < VISA2000_RAW_BITS; i++) {
        uint16_t msb = 0x00;
        if (buf[i >> 3] & (0x80 >> (i & 7))) {
            msb = (1 << 15);
        }
        m_visa2000_pwm_seq_vals[i].channel_0 = msb | 32;
        m_visa2000_pwm_seq_vals[i].counter_top = 64;
    }
    return &m_visa2000_pwm_seq;
};

const protocol visa2000 = {
    .tag_type = TAG_TYPE_VISA2000,
    .data_size = VISA2000_DATA_SIZE,
    .alloc = (codec_alloc)visa2000_alloc,
    .free = (codec_free)visa2000_free,
    .get_data = (codec_get_data)visa2000_get_data,
    .modulator = (modulator)visa2000_modulator,
    .decoder =
    {
        .start = (decoder_start)visa2000_decoder_start,
        .feed = (decoder_feed)visa2000_decoder_feed,
    },
};
