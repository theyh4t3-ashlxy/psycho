#ifndef ui_h
#define ui_h

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

#define ansi_reset "\x1b[0m"
#define ansi_dim "\x1b[2m"
#define ansi_bold "\x1b[1m"
#define ansi_cyan "\x1b[36m"
#define ansi_blue "\x1b[34m"
#define ansi_green "\x1b[92m"
#define ansi_yellow "\x1b[93m"
#define ansi_red "\x1b[91m"
#define ansi_magenta "\x1b[95m"

void ui_init(bool want_color);
bool ui_is_tty(void);
bool ui_has_color(void);

// wraps text in codes when color is on, plain otherwise
void ui_paint(sbuf *b, const char *codes, const char *text);

void ui_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
void ui_kv(const char *label, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void ui_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_title(const char *text);

void ui_status(const char *line);
void ui_status_end(void);

size_t ui_visible_len(const char *s);
void ui_pad_right(sbuf *b, const char *s, size_t width);
void ui_pad_left(sbuf *b, const char *s, size_t width);

// returns false on eof, exits 130 if ctrl+c lands while waiting
bool ui_read_line(const char *prompt, char *buf, size_t cap);

#endif
