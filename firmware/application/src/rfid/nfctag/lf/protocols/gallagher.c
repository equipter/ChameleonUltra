#include "gallagher.h"

#include <stdlib.h>
#include <string.h>

#include "nordic_common.h"
#include "nrf_pwm.h"
#include "protocols.h"
#include "tag_base_type.h"
#include "utils/manchester.h"

// ASK/Manchester RF/32, 96 bits. Frame: 0x7FEA preamble, 8 x (byte + inverted-LSB marker bit), CRC-8/CARDX.

#define GALLAGHER_RAW_BITS (96) // full on-air frame, preamble included
#define GALLAGHER_PREAMBLE_LEN (16)
#define GALLAGHER_PREAMBLE (0x7FEA)
#define GALLAGHER_PAIR (0) // 1: also require a second preamble exactly RAW_BITS later
#define GALLAGHER_NEED (GALLAGHER_RAW_BITS + (GALLAGHER_PAIR ? GALLAGHER_PREAMBLE_LEN : 0))
#define GALLAGHER_HIST_SIZE (256)

// Duration between edges (RF/32)
#define GALLAGHER_READ_TIME1_BASE (0x20)
#define GALLAGHER_READ_TIME2_BASE (0x30)
#define GALLAGHER_READ_TIME3_BASE (0x40)
#define GALLAGHER_READ_JITTER_TIME_BASE (0x7)

#define NRF_LOG_MODULE_NAME gallagher_protocol
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"
NRF_LOG_MODULE_REGISTER();

static nrf_pwm_values_wave_form_t m_gallagher_pwm_seq_vals[GALLAGHER_RAW_BITS] = {};

nrf_pwm_sequence_t const m_gallagher_pwm_seq = {
    .values.p_wave_form = m_gallagher_pwm_seq_vals,
    .length = NRF_PWM_VALUES_LENGTH(m_gallagher_pwm_seq_vals),
    .repeats = 0,
    .end_delay = 0,
};

typedef struct {
    uint8_t data[GALLAGHER_DATA_SIZE];
    uint8_t hist[GALLAGHER_HIST_SIZE]; // ring of recent manchester bits (one per byte)
    uint8_t head;
    uint16_t filled;
    manchester *modem;
} gallagher_codec;

static uint32_t gallagher_bits(const uint8_t *fb, int start, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        v = (v << 1) | (fb[start + i] & 1);
    }
    return v;
}

static bool gallagher_get_time(uint8_t interval, uint8_t base) {
    return interval >= (base - GALLAGHER_READ_JITTER_TIME_BASE) &&
           interval <= (base + GALLAGHER_READ_JITTER_TIME_BASE);
}

static uint8_t gallagher_period(uint8_t interval) {
    if (gallagher_get_time(interval, GALLAGHER_READ_TIME1_BASE)) { // short/short
        return 0;
    }
    if (gallagher_get_time(interval, GALLAGHER_READ_TIME2_BASE)) { // short/long or long/short
        return 1;
    }
    if (gallagher_get_time(interval, GALLAGHER_READ_TIME3_BASE)) { // long/long
        return 2;
    }
    return 3; // Not manchester (or bad signal).
}

// Validate the frame body (preamble already matched). fb holds one bit per byte.
static bool gallagher_validate(const uint8_t *fb) {
    uint8_t arr[8];
    for (int i = 0; i < 8; i++) {
        int p = 16 + 9 * i;
        arr[i] = (uint8_t)gallagher_bits(fb, p, 8);
        // every byte is followed by a bit which is the inverse of the byte's last bit
        if (fb[p + 8] != ((arr[i] & 1) ? 0 : 1)) {
            return false;
        }
    }
    // CRC-8/CARDX: poly 0x07, init 0x2C, no reflection, no xorout
    uint8_t crc = 0x2C;
    for (int i = 0; i < 8; i++) {
        crc ^= arr[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
        }
    }
    return crc == (uint8_t)gallagher_bits(fb, 88, 8);
}

static gallagher_codec *gallagher_alloc(void) {
    gallagher_codec *codec = malloc(sizeof(gallagher_codec));
    codec->modem = malloc(sizeof(manchester));
    codec->modem->rp = gallagher_period;
    return codec;
};

static void gallagher_free(gallagher_codec *d) {
    if (d->modem) {
        free(d->modem);
        d->modem = NULL;
    }
    free(d);
};

static uint8_t *gallagher_get_data(gallagher_codec *d) {
    return d->data;
};

static void gallagher_decoder_start(gallagher_codec *d, uint8_t format) {
    memset(d->data, 0, GALLAGHER_DATA_SIZE);
    memset(d->hist, 0, sizeof(d->hist));
    d->head = 0;
    d->filled = 0;
    manchester_reset(d->modem);
};

// back = 0 is the newest bit
static inline uint8_t gallagher_bit_at(const gallagher_codec *d, uint16_t back) {
    return d->hist[(uint8_t)(d->head - 1 - back)];
}

// Try to find a complete frame ending at the newest bit. inv != 0 tries the
// complemented bitstream (manchester phase may be locked on the wrong polarity).
static bool gallagher_try(gallagher_codec *d, uint8_t inv) {
    uint8_t fb[GALLAGHER_RAW_BITS];
    const uint16_t off = GALLAGHER_PAIR ? GALLAGHER_PREAMBLE_LEN : 0;
    for (uint16_t j = 0; j < GALLAGHER_RAW_BITS; j++) {
        fb[j] = (gallagher_bit_at(d, (uint16_t)(GALLAGHER_RAW_BITS - 1 - j + off)) ^ inv) & 1;
    }
    for (uint16_t j = 0; j < GALLAGHER_PREAMBLE_LEN; j++) {
        uint8_t want = (uint8_t)((GALLAGHER_PREAMBLE >> (GALLAGHER_PREAMBLE_LEN - 1 - j)) & 1);
        if (fb[j] != want) {
            return false;
        }
#if GALLAGHER_PAIR
        if (((gallagher_bit_at(d, (uint16_t)(GALLAGHER_PREAMBLE_LEN - 1 - j)) ^ inv) & 1) != want) {
            return false;
        }
#endif
    }
    if (!gallagher_validate(fb)) {
        return false;
    }
    memset(d->data, 0, GALLAGHER_DATA_SIZE);
    for (uint16_t j = 0; j < GALLAGHER_RAW_BITS; j++) {
        if (fb[j]) {
            d->data[j >> 3] |= (uint8_t)(0x80 >> (j & 7));
        }
    }
    return true;
}

static bool gallagher_decode_feed(gallagher_codec *d, bool bit) {
    d->hist[d->head] = bit ? 1 : 0;
    d->head++;
    if (d->filled < GALLAGHER_HIST_SIZE) {
        d->filled++;
    }
    if (d->filled < GALLAGHER_NEED) {
        return false;
    }
    return gallagher_try(d, 0) || gallagher_try(d, 1);
}

static bool gallagher_decoder_feed(gallagher_codec *d, uint16_t interval) {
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
        if (gallagher_decode_feed(d, bits[i])) {
            return true;
        }
    }
    return false;
};

// Replay the stored raw frame (MSB first) bit for bit.
static const nrf_pwm_sequence_t *gallagher_modulator(gallagher_codec *d, uint8_t *buf) {
    for (int i = 0; i < GALLAGHER_RAW_BITS; i++) {
        uint16_t msb = 0x00;
        if (buf[i >> 3] & (0x80 >> (i & 7))) {
            msb = (1 << 15);
        }
        m_gallagher_pwm_seq_vals[i].channel_0 = msb | 16;
        m_gallagher_pwm_seq_vals[i].counter_top = 32;
    }
    return &m_gallagher_pwm_seq;
};

const protocol gallagher = {
    .tag_type = TAG_TYPE_GALLAGHER,
    .data_size = GALLAGHER_DATA_SIZE,
    .alloc = (codec_alloc)gallagher_alloc,
    .free = (codec_free)gallagher_free,
    .get_data = (codec_get_data)gallagher_get_data,
    .modulator = (modulator)gallagher_modulator,
    .decoder =
    {
        .start = (decoder_start)gallagher_decoder_start,
        .feed = (decoder_feed)gallagher_decoder_feed,
    },
};
