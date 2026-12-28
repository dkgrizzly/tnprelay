#ifndef PANOD_ARGV_H
#define PANOD_ARGV_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *ip;
    const char *mac;       /* aa:bb:cc:dd:ee:ff */
    uint32_t    board_id;
    const char *board_name;
    uint32_t    fpga_rev;
    const char *serial;    /* NULL or empty -> "unknown" */
    const char *geometry;  /* optional WxH, e.g. "1024x768" */
    uint16_t    tnp_port;
} pano_unit_info_t;

/* Tokenize command string (quote-aware, no shell) and expand placeholders:
 * %i IP, %m mac lower, %M MAC UPPER no colons, %b 0xboard_id, %B board name,
 * %r fpga rev (maj.min), %s serial, %g geometry (WxH), %% literal %.
 * On success returns 0 and allocates NULL-terminated argv array. */
int  argv_build(const char *cmd, const pano_unit_info_t *info,
                char ***out_argv, char *errbuf, size_t errcap);
void argv_free(char **argv);

#endif /* PANOD_ARGV_H */
