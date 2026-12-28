#ifndef TNP_DISCOVER_H
#define TNP_DISCOVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tnp/codec.h"

/* Stateless DGRAM packet builders (returns packet length or -1) */
int tnp_build_discover_probe(uint8_t *buf, size_t cap, uint16_t seq, uint16_t tid);
int tnp_build_dgram_cfg_read(uint8_t *buf, size_t cap, uint16_t seq,
                             uint32_t reg, uint16_t tid);
int tnp_build_dgram_mem_read(uint8_t *buf, size_t cap, uint16_t seq,
                             uint32_t addr, uint16_t tid);
int tnp_build_dgram_cfg_reads(uint8_t *buf, size_t cap, uint16_t seq,
                              const uint32_t *regs, const uint16_t *tids, size_t count);

/* Parse a DGRAM packet carrying a single EP0 message */
int tnp_parse_dgram_ep0(const uint8_t *pkt, size_t len, tnp_ep0_msg_t *out);

/* Decode 4 CFG words (0x04..0x07) into a printable ASCII serial string.
 * Each 32-bit word contains 4 bytes in reversed order. */
bool tnp_decode_serial_words(const uint32_t words[4], char out[17]);

/* Format MAC from CfgReg 0x10 (hi) and 0x11 (lo) as lowercase aa:bb:cc:dd:ee:ff */
void tnp_format_mac_regs(uint32_t mac_hi, uint32_t mac_lo, char out[18]);

/* Format IPv4 from host-order uint32_t */
void tnp_format_ip(uint32_t ip_host, char out[16]);

#endif /* TNP_DISCOVER_H */
