#ifndef PANORDP_UTIL_H
#define PANORDP_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Parse RDP target spec: "host", "host:port", "[ipv6]", "[ipv6]:port", or bare IPv6.
 * If port_explicit is true, default_port is always kept as the port.
 * Returns 0 on success, -1 on invalid input. */
int rdp_parse_host_spec(const char *raw, uint16_t default_port, bool port_explicit,
                        char *host_out, size_t host_cap, uint16_t *port_out);

/* Read a password file into out (NUL-terminated), stripping trailing CR/LF.
 * Returns password length on success, -1 on error. */
int rdp_load_password_file(const char *path, char *out, size_t cap);

/* Crop/copy an arbitrary-size ARGB32 (0xAARRGGBB) pointer image into a 32x32
 * buffer suitable for the G1 EP5 hardware cursor. Adjusts hotspot so it stays
 * within [0..31] when cropping larger pointers. */
void rdp_pointer_crop_32x32(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                            int hot_x, int hot_y, uint32_t dst[32u * 32u],
                            int *out_hot_x, int *out_hot_y);

#endif /* PANORDP_UTIL_H */
