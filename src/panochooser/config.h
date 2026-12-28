#ifndef PANOCHOOSER_CONFIG_H
#define PANOCHOOSER_CONFIG_H

#include "tnp/ui_gfx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char label[96];
    char description[160];
    char command[1024];
    bool enabled;
} chooser_entry_t;

typedef struct {
    char             title[128];
    ui_gravity_t     gravity;
    int              margin_x;
    int              margin_y;
    char             background[512];
    bool             no_title;
    bool             has_gravity;
    bool             has_margin;
    bool             has_no_title;
    uint32_t         blank_after_sec;
    uint32_t         saver_after_sec;
    bool             has_blank_after;
    bool             has_saver_after;
    char             saver_command[512];

    chooser_entry_t *entries;
    size_t           count;
    size_t           cap;
} chooser_cfg_t;

void chooser_cfg_init(chooser_cfg_t *cfg);
void chooser_cfg_free(chooser_cfg_t *cfg);

/* Load INI file (optional [chooser] section + [Session Label] sections). */
int  chooser_cfg_load(chooser_cfg_t *cfg, const char *path, char *errbuf, size_t errcap);

/* Add entry from CLI syntax: "Label[|Description]=command". */
int  chooser_cfg_add_cli_entry(chooser_cfg_t *cfg, const char *spec,
                               char *errbuf, size_t errcap);

/* Append an explicit entry. */
int  chooser_cfg_add_entry(chooser_cfg_t *cfg, const char *label,
                           const char *description, const char *command);

#endif /* PANOCHOOSER_CONFIG_H */
