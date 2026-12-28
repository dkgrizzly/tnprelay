#ifndef LIGHTDM_PANO_PROTO_H
#define LIGHTDM_PANO_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Greeter -> Server message IDs (LightDM greeter binary IPC protocol) */
enum {
    LDM_G2S_CONNECT                 = 0u,
    LDM_G2S_AUTHENTICATE            = 1u,
    LDM_G2S_AUTHENTICATE_AS_GUEST   = 2u,
    LDM_G2S_CONTINUE_AUTHENTICATION = 3u,
    LDM_G2S_START_SESSION           = 4u,
    LDM_G2S_CANCEL_AUTHENTICATION   = 5u,
    LDM_G2S_SET_LANGUAGE            = 6u,
    LDM_G2S_AUTHENTICATE_REMOTE     = 7u,
    LDM_G2S_ENSURE_SHARED_DIR       = 8u,
};

/* Server -> Greeter message IDs */
enum {
    LDM_S2G_CONNECTED             = 0u,
    LDM_S2G_PROMPT_AUTHENTICATION = 1u,
    LDM_S2G_END_AUTHENTICATION    = 2u,
    LDM_S2G_SESSION_RESULT        = 3u,
    LDM_S2G_SHARED_DIR_RESULT     = 4u,
    LDM_S2G_IDLE                  = 5u,
    LDM_S2G_RESET                 = 6u,
    LDM_S2G_CONNECTED_V2          = 7u,
};

/* Standard PAM message styles (<security/pam_appl.h>) */
enum {
    LDM_PAM_PROMPT_ECHO_OFF = 1u,
    LDM_PAM_PROMPT_ECHO_ON  = 2u,
    LDM_PAM_ERROR_MSG       = 3u,
    LDM_PAM_TEXT_INFO       = 4u,
};

#define LDM_MAX_PROMPTS 8u

typedef struct {
    uint32_t style;
    char     text[256];
} ldm_prompt_t;

typedef struct {
    uint32_t     id;
    uint32_t     api_version;
    char         version[64];
    char         default_session[64];
    uint32_t     seq;
    char         username[128];
    uint32_t     return_code;
    uint32_t     n_prompts;
    ldm_prompt_t prompts[LDM_MAX_PROMPTS];
} ldm_msg_t;

typedef struct {
    int  tx_fd;
    int  rx_fd;
    bool owns_fds;
} ldm_conn_t;

void ldm_conn_init(ldm_conn_t *c, int rx_fd, int tx_fd, bool owns_fds);
int  ldm_connect_env(ldm_conn_t *c);
void ldm_conn_close(ldm_conn_t *c);

int  ldm_send_connect(ldm_conn_t *c, const char *version, bool resettable, uint32_t api_version);
int  ldm_send_authenticate(ldm_conn_t *c, uint32_t seq, const char *username);
int  ldm_send_continue_auth(ldm_conn_t *c, uint32_t n_secrets, const char *const *secrets);
int  ldm_send_start_session(ldm_conn_t *c, const char *session_key);
int  ldm_send_cancel_auth(ldm_conn_t *c);

/* Blocking read of a single server->greeter message. Returns 0 on success, -1 on EOF/error. */
int  ldm_recv_msg(ldm_conn_t *c, ldm_msg_t *out);

/* Low-level big-endian encoders/decoders (shared with unit test mock server). */
void ldm_put_u32(uint8_t *p, uint32_t v);
uint32_t ldm_get_u32(const uint8_t *p);
int  ldm_write_packet(int fd, uint32_t id, const uint8_t *payload, uint32_t len);
int  ldm_read_packet(int fd, uint32_t *id_out, uint8_t **payload_out, uint32_t *len_out);

#endif /* LIGHTDM_PANO_PROTO_H */
