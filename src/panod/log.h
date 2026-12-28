#ifndef PANOD_LOG_H
#define PANOD_LOG_H

typedef enum {
    PANOD_LOG_ERROR = 0,
    PANOD_LOG_WARN  = 1,
    PANOD_LOG_INFO  = 2,
    PANOD_LOG_DEBUG = 3
} log_level_t;

void log_set_level(log_level_t lvl);
void log_set_syslog(int enabled);
int  log_parse_level(const char *s, log_level_t *out);
void log_msg(log_level_t lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOG_ERR(...) log_msg(PANOD_LOG_ERROR, __VA_ARGS__)
#define LOG_WRN(...) log_msg(PANOD_LOG_WARN,  __VA_ARGS__)
#define LOG_INF(...) log_msg(PANOD_LOG_INFO,  __VA_ARGS__)
#define LOG_DBG(...) log_msg(PANOD_LOG_DEBUG, __VA_ARGS__)

#endif /* PANOD_LOG_H */
