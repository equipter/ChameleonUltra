#include "securakey.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/manchester.h"

// ASK/Manchester RF/40, 96 bits. Frame: 13-bit preamble 0111111111001, zero marker bit after every 8 data bits, bit length field 18..40.

#define SECURAKEY_RAW_BITS (96) // full on-air frame, preamble included
#define SECURAKEY_PREAMBLE_LEN (13)
#define SECURAKEY_PREAMBLE (0x0FF9)
#define SECURAKEY_PAIR (0) // 1: also require a second preamble exactly RAW_BITS later
#define SECURAKEY_NEED (SECURAKEY_RAW_BITS + (SECURAKEY_PAIR ? SECURAKEY_PREAMBLE_LEN : 0))
#define SECURAKEY_HIST_SIZE (256)

// Duration between edges (RF/40)
#define SECURAKEY_READ_TIME1_BASE (0x28)
#define SECURAKEY_READ_TIME2_BASE (0x3c)
#define SECURAKEY_READ_TIME3_BASE (0x50)
#define SECURAKEY_READ_JITTER_TIME_BASE (0xa)

#define NRF_LOG_MODULE_NAME securakey_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_securakey_pwm_seq_vals[SECURAKEY_RAW_BITS] = {};

nrf_pwm_sequence_t const m_securakey_pwm_seq = {
    .values.p_wave_form = m_securakey_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_securakey_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[SECURAKEY_DATA_SIZE];
    uint8_t hist[SECURAKEY_HIST_SIZE]; // ring of recent manchester bits (one per byte)
    uint8_t head;
    uint16_t filled;
    manchester *modem;
} securakey_codec;

static uint32_t securakey_bits(const uint8_t *fb, int start, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        v = (v << 1) | (fb[start + i] & 1);
    }
    return v;
}

static bool securakey_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - SECURAKEY_READ_JITTER_TIME_BASE) &&
           interval <= (base + SECURAKEY_READ_JITTER_TIME_BASE);
}

static uint8_t securakey_period(uint8_t interval) {
    if (securakey_get_time(interval, SECURAKEY_READ_TIME1_BASE)) { // short/short
        return 0;
    }
    if (securakey_get_time(interval, SECURAKEY_READ_TIME2_BASE)) { // short/long or long/short
        return 1;
    }
    if (securakey_get_time(interval, SECURAKEY_READ_TIME3_BASE)) { // long/long
        return 2;
    }
    return 3; // Not manchester (or bad signal).
}

// Validate the frame body (preamble already matched). fb holds one bit per byte.
static bool securakey_validate(const uint8_t *fb) {
    // marker (always 0) bit at frame index 10 and after every 8 bits from index 11
    if (fb[10] != 0) {
        return false;
    }
    for (int k = 0; k < 9; k++) {
        if (fb[19 + 9 * k] != 0) {
            return false;
        }
    }
    uint32_t bit_len = securakey_bits(fb, 13, 6);
    if (bit_len > 40 || bit_len < 18) {
        return false;
    }
    return true; // the real checksum is unknown (also in Proxmark3)
}

static securakey_codec *securakey_alloc(void) {
    securakey_codec *codec = malloc(sizeof(securakey_codec));
    codec->modem = malloc(sizeof(manchester));
    codec->modem->rp = securakey_period;
    return codec;
};

static void securakey_free(securakey_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
};

static uint8_t *securakey_get_data(securakey_codec *d) {
    return d->data;
};

static void securakey_decoder_start(securakey_codec *d, uint8_t format) {
    memset(d->data, 0, SECURAKEY_DATA_SIZE);
    memset(d->hist, 0, sizeof(d->hist));
    d->head = 0;
    d->filled = 0;
    manchester_reset(d->modem);
};

// back = 0 is the newest bit
static inline uint8_t securakey_bit_at(const securakey_codec *d, uint16_t back) {
    return d->hist[(uint8_t)(d->head - 1 - back)];
}

// Try to find a complete frame ending at the newest bit. inv != 0 tries the
// complemented bitstream (manchester phase may be locked on the wrong polarity).
static bool securakey_try(securakey_codec *d, uint8_t inv) {
    uint8_t fb[SECURAKEY_RAW_BITS];
    const uint16_t off = SECURAKEY_PAIR ? SECURAKEY_PREAMBLE_LEN : 0;
    for (uint16_t j = 0; j < SECURAKEY_RAW_BITS; j++) {
        fb[j] = (securakey_bit_at(d, (uint16_t)(SECURAKEY_RAW_BITS - 1 - j + off)) ^ inv) & 1;
    }
    for (uint16_t j = 0; j < SECURAKEY_PREAMBLE_LEN; j++) {
        uint8_t want = (uint8_t)((SECURAKEY_PREAMBLE >> (SECURAKEY_PREAMBLE_LEN - 1 - j)) & 1);
        if (fb[j] != want) {
            return false;
        }
#if SECURAKEY_PAIR
        if (((securakey_bit_at(d, (uint16_t)(SECURAKEY_PREAMBLE_LEN - 1 - j)) ^ inv) & 1) != want) {
            return false;
        }
#endif
    }
    if (!securakey_validate(fb)) {
        return false;
    }
    memset(d->data, 0, SECURAKEY_DATA_SIZE);
    for (uint16_t j = 0; j < SECURAKEY_RAW_BITS; j++) {
        if (fb[j]) {
            d->data[j >> 3] |= (uint8_t)(0x80 >> (j & 7));
        }
    }
    return true;
}

static bool securakey_decode_feed(securakey_codec *d, bool bit) {
    d->hist[d->head] = bit ? 1 : 0;
    d->head++;
    if (d->filled < SECURAKEY_HIST_SIZE) {
        d->filled++;
    }
    if (d->filled < SECURAKEY_NEED) {
        return false;
    }
    return securakey_try(d, 0) || securakey_try(d, 1);
}

static bool securakey_decoder_feed(securakey_codec *d, uint16_t interval) {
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
        if (securakey_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
};

// Replay the stored raw frame (MSB first) bit for bit.
static const nrf_pwm_sequence_t *securakey_modulator(securakey_codec *d, uint8_t *buf) {
    for (int i = 0; i < SECURAKEY_RAW_BITS; i++) {
        uint16_t msb = 0x00;
        if (buf[i >> 3] & (0x80 >> (i & 7))) {
            msb = (1 << 15);
        }
        m_securakey_pwm_seq_vals[i].channel_0 = msb | 20;
        m_securakey_pwm_seq_vals[i].counter_top = 40;
    }
    return &m_securakey_pwm_seq;
};

const protocol securakey = {
    .tag_type = TAG_TYPE_SECURAKEY,
    .data_size = SECURAKEY_DATA_SIZE,
    .alloc = (codec_alloc)securakey_alloc,
    .free = (codec_free)securakey_free,
    .get_data = (codec_get_data)securakey_get_data,
    .modulator = (modulator)securakey_modulator,
    .decoder =
    {
        .start = (decoder_start)securakey_decoder_start,
        .feed = (decoder_feed)securakey_decoder_feed,
    },
};
