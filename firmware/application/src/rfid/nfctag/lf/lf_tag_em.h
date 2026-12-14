#pragma once

#include <stdbool.h>

#include "rfid_main.h"
#include "tag_emulation.h"

#define LF_EM410X_TAG_ID_SIZE 5
#define LF_EM410X_ELECTRA_TAG_ID_SIZE 13
#define LF_IOPROX_TAG_ID_SIZE 16
#define LF_PARADOX_TAG_ID_SIZE 6
#define LF_HIDPROX_TAG_ID_SIZE 13
#define LF_VIKING_TAG_ID_SIZE 4
#define LF_PAC_TAG_ID_SIZE 8
#define LF_JABLOTRON_TAG_ID_SIZE 5
#define LF_IDTECK_TAG_ID_SIZE 8
#define LF_PYRAMID_TAG_ID_SIZE 16
// New formats store the raw on-air frame (MSB-first), ceil(bits/8) bytes.
#define LF_GALLAGHER_TAG_ID_SIZE 12  // 96-bit  ASK/Manchester RF/32
#define LF_SECURAKEY_TAG_ID_SIZE 12  // 96-bit  ASK/Manchester RF/40
#define LF_FDXB_TAG_ID_SIZE 16       // 128-bit ASK/biphase    RF/32
#define LF_GPROXII_TAG_ID_SIZE 12    // 96-bit  ASK/biphase    RF/64
#define LF_NEDAP_TAG_ID_SIZE 16      // 128-bit ASK/biphase    RF/64
#define LF_PRESCO_TAG_ID_SIZE 16     // 128-bit ASK/Manchester RF/32
#define LF_VISA2000_TAG_ID_SIZE 12   // 96-bit  ASK/Manchester RF/64
#define LF_NORALSY_TAG_ID_SIZE 12    // 96-bit  ASK/Manchester RF/32
#define LF_AWID_TAG_ID_SIZE 12       // 96-bit  FSK2a          RF/50
#define LF_DESTRON_TAG_ID_SIZE 12    // 96-bit  FSK2a          RF/50

void lf_tag_125khz_sense_switch(bool enable);
int lf_tag_data_loadcb(tag_specific_type_t type, tag_data_buffer_t *buffer);
int lf_tag_em410x_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_em410x_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_hidprox_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_hidprox_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_ioprox_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_ioprox_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_paradox_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_paradox_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_viking_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_viking_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_pac_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_pac_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_jablotron_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_jablotron_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_idteck_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_idteck_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_pyramid_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_pyramid_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_gallagher_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_gallagher_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_securakey_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_securakey_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_visa2000_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_visa2000_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_noralsy_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_noralsy_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_presco_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_presco_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_fdxb_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_fdxb_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_gproxii_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_gproxii_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_nedap_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_nedap_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_awid_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_awid_data_factory(uint8_t slot, tag_specific_type_t tag_type);
int lf_tag_destron_data_savecb(tag_specific_type_t type, tag_data_buffer_t *buffer);
bool lf_tag_destron_data_factory(uint8_t slot, tag_specific_type_t tag_type);
bool is_lf_field_exists(void);
