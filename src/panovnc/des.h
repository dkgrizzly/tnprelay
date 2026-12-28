#ifndef PANOVNC_DES_H
#define PANOVNC_DES_H

#include <stddef.h>
#include <stdint.h>

/* Pure C11 DES-ECB block cipher (FIPS 46-3), zero external dependencies. */
void vnc_des_encrypt_block(const uint8_t key[8], const uint8_t in[8], uint8_t out[8]);
void vnc_des_decrypt_block(const uint8_t key[8], const uint8_t in[8], uint8_t out[8]);

/* RFC 6143 §7.2.2 VNCAuth: bit-reverse each byte of zero-padded 8-byte password
 * and DES-ECB encrypt both 8-byte halves of challenge. */
void vnc_rfb_auth_response(const char *password, const uint8_t challenge[16],
                           uint8_t response[16]);

/* Load VNC password from file: accepts either 8-byte vncpasswd DES-obfuscated
 * files (key {23,82,107,6,35,78,88,7}) or plaintext files (strips trailing CR/LF).
 * Returns 0 on success, -1 on error. */
int vnc_load_password_file(const char *path, char *out, size_t cap);

/* Obfuscate up to 8 bytes with the fixed vncpasswd key (used by unit tests). */
void vnc_obfuscate_password(const char *password, uint8_t out[8]);

#endif /* PANOVNC_DES_H */
