#ifndef LIGHTDM_PANO_SESSIONS_H
#define LIGHTDM_PANO_SESSIONS_H

#include "tnp/ui_gfx.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char key[64];  /* basename without ".desktop" */
    char name[96]; /* Display Name= */
} ldm_session_t;

typedef struct {
    ldm_session_t *items;
    size_t         count;
    size_t         cap;
} ldm_session_list_t;

typedef struct {
    ui_gravity_t gravity;
    int          margin_x;
    int          margin_y;
    char         background[512];
    bool         no_hostname;
    char         default_session[64];
} ldm_greeter_cfg_t;

void ldm_sessions_init(ldm_session_list_t *list);
void ldm_sessions_free(ldm_session_list_t *list);
int  ldm_sessions_scan_dir(ldm_session_list_t *list, const char *dir_path);
size_t ldm_sessions_find_key(const ldm_session_list_t *list, const char *key);

void ldm_greeter_cfg_init(ldm_greeter_cfg_t *cfg);
int  ldm_greeter_cfg_load(ldm_greeter_cfg_t *cfg, const char *path);

#endif /* LIGHTDM_PANO_SESSIONS_H */
