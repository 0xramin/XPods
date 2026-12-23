#ifndef XPODS_COMMON_LOG_H
#define XPODS_COMMON_LOG_H

#include <stdbool.h>
#include <stdarg.h>

void wp_log_init(const wchar_t *dir, const wchar_t *filename, bool echo_console);
void wp_log_shutdown(void);
void wp_log_flush(void);

void wp_log_write(const char *level, const char *area, const char *fmt, ...);
void wp_log_vwrite(const char *level, const char *area, const char *fmt, va_list ap);

#define WP_LOG_INFO(area, ...)  wp_log_write("INFO",  (area), __VA_ARGS__)
#define WP_LOG_WARN(area, ...)  wp_log_write("WARN",  (area), __VA_ARGS__)
#define WP_LOG_ERROR(area, ...) wp_log_write("ERROR", (area), __VA_ARGS__)

#endif /* XPODS_COMMON_LOG_H */
