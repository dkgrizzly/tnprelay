#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <strings.h>
#include <syslog.h>
#include <time.h>

static log_level_t g_level = PANOD_LOG_INFO;
static int g_use_syslog = 0;

void log_set_level(log_level_t lvl) {
    g_level = lvl;
}

void log_set_syslog(int enabled) {
    g_use_syslog = enabled ? 1 : 0;
}

int log_parse_level(const char *s, log_level_t *out) {
    if (!s || !out) {
        return -1;
    }
    if (strcasecmp(s, "error") == 0) { *out = PANOD_LOG_ERROR; return 0; }
    if (strcasecmp(s, "warn") == 0 || strcasecmp(s, "warning") == 0) { *out = PANOD_LOG_WARN; return 0; }
    if (strcasecmp(s, "info") == 0)  { *out = PANOD_LOG_INFO;  return 0; }
    if (strcasecmp(s, "debug") == 0) { *out = PANOD_LOG_DEBUG; return 0; }
    return -1;
}

static const char *level_tag(log_level_t lvl) {
    switch (lvl) {
    case PANOD_LOG_ERROR: return "ERROR";
    case PANOD_LOG_WARN:  return "WARN";
    case PANOD_LOG_INFO:  return "INFO";
    case PANOD_LOG_DEBUG: return "DEBUG";
    default:              return "LOG";
    }
}

static int level_syslog(log_level_t lvl) {
    switch (lvl) {
    case PANOD_LOG_ERROR: return LOG_ERR;
    case PANOD_LOG_WARN:  return LOG_WARNING;
    case PANOD_LOG_INFO:  return LOG_INFO;
    case PANOD_LOG_DEBUG: return LOG_DEBUG;
    default:              return LOG_INFO;
    }
}

void log_msg(log_level_t lvl, const char *fmt, ...) {
    if (lvl > g_level) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    if (g_use_syslog) {
        vsyslog(level_syslog(lvl), fmt, ap);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        struct tm tm_buf;
        localtime_r(&ts.tv_sec, &tm_buf);
        char tbuf[32];
        strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", &tm_buf);
        fprintf(stderr, "%s.%03ld [%s] ", tbuf, ts.tv_nsec / 1000000L, level_tag(lvl));
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
        fflush(stderr);
    }
    va_end(ap);
}
