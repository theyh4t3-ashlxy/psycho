#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static bool g_color = false;
static bool g_tty = false;
static bool g_status_live = false;

void ui_init(bool want_color)
{
    g_tty = isatty(STDOUT_FILENO);
    g_color = want_color;
}

bool ui_is_tty(void)
{
    return g_tty;
}

bool ui_has_color(void)
{
    return g_color;
}

void ui_paint(sbuf *b, const char *codes, const char *text)
{
    if (!g_color || !codes || !*codes) {
        sb_put(b, text);
        return;
    }
    sb_put(b, codes);
    sb_put(b, text);
    sb_put(b, ansi_reset);
}

// a status line may be sitting on the current row, wipe it before printing anything else
static void drop_status(void)
{
    if (!g_status_live)
        return;
    fputs(g_tty ? "\r\x1b[2K" : "\n", stdout);
    g_status_live = false;
}

static void emit(const char *tag, const char *tag_color, const char *fmt, va_list ap)
{
    drop_status();
    sbuf b;
    sb_init(&b);
    ui_paint(&b, tag_color, tag);
    sb_putc(&b, ' ');
    fputs(b.p, stdout);
    sb_free(&b);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
}

void ui_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    emit("[*]", ansi_cyan, fmt, ap);
    va_end(ap);
}

void ui_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    emit("[!]", ansi_yellow, fmt, ap);
    va_end(ap);
}

void ui_fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    emit("[!]", ansi_red, fmt, ap);
    va_end(ap);
    exit(1);
}

void ui_line(const char *fmt, ...)
{
    drop_status();
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

void ui_kv(const char *label, const char *fmt, ...)
{
    drop_status();
    sbuf b;
    sb_init(&b);
    sb_put(&b, "  ");
    sbuf l;
    sb_init(&l);
    ui_pad_right(&l, label, 14);
    ui_paint(&b, ansi_dim, l.p);
    sb_free(&l);
    fputs(b.p, stdout);
    sb_free(&b);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

void ui_title(const char *text)
{
    drop_status();
    sbuf b, rule;
    sb_init(&b);
    sb_init(&rule);
    size_t n = ui_visible_len(text) + 2;
    for (size_t i = 0; i < n; i++)
        sb_put(&rule, "\xe2\x94\x80");
    sb_put(&b, "\n  ");
    ui_paint(&b, ansi_bold, text);
    sb_put(&b, "\n  ");
    ui_paint(&b, ansi_dim, rule.p);
    fputs(b.p, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    sb_free(&b);
    sb_free(&rule);
}

size_t ui_visible_len(const char *s)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        if (p[0] == 0x1b && p[1] == '[') {
            const unsigned char *q = p + 2;
            while ((*q >= '0' && *q <= '9') || *q == ';')
                q++;
            if (*q == 'm') {
                p = q + 1;
                continue;
            }
        }
        if ((*p & 0xC0) != 0x80)
            n++;
        p++;
    }
    return n;
}

static void clip_ansi(sbuf *out, const char *text, size_t max_visible, size_t *vis_out)
{
    size_t vis = 0;
    bool saw_ansi = false;
    const unsigned char *p = (const unsigned char *)text;
    while (*p && vis < max_visible) {
        if (p[0] == 0x1b && p[1] == '[') {
            const unsigned char *q = p + 2;
            while ((*q >= '0' && *q <= '9') || *q == ';')
                q++;
            if (*q == 'm') {
                for (; p <= q; p++)
                    sb_putc(out, (char)*p);
                saw_ansi = true;
                continue;
            }
        }
        sb_putc(out, (char)*p++);
        while ((*p & 0xC0) == 0x80)
            sb_putc(out, (char)*p++);
        vis++;
    }
    if (saw_ansi)
        sb_put(out, ansi_reset);
    *vis_out = vis;
}

static size_t term_cols(void)
{
    const char *env = getenv("COLUMNS");
    if (env && atoi(env) > 0)
        return (size_t)atoi(env);
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

void ui_status(const char *line)
{
    size_t cols = term_cols();
    size_t max_len = cols > 21 ? cols - 1 : 20;
    sbuf b;
    sb_init(&b);
    size_t vis = 0;
    sb_putc(&b, '\r');
    clip_ansi(&b, line, max_len, &vis);
    for (size_t i = vis; i < max_len; i++)
        sb_putc(&b, ' ');
    fputs(b.p, stdout);
    fflush(stdout);
    sb_free(&b);
    g_status_live = true;
}

void ui_status_end(void)
{
    if (g_status_live) {
        fputc('\n', stdout);
        fflush(stdout);
        g_status_live = false;
    }
}

void ui_pad_right(sbuf *b, const char *s, size_t width)
{
    sb_put(b, s);
    for (size_t n = ui_visible_len(s); n < width; n++)
        sb_putc(b, ' ');
}

void ui_pad_left(sbuf *b, const char *s, size_t width)
{
    for (size_t n = ui_visible_len(s); n < width; n++)
        sb_putc(b, ' ');
    sb_put(b, s);
}

bool ui_read_line(const char *prompt, char *buf, size_t cap)
{
    drop_status();
    fputs(prompt, stdout);
    fflush(stdout);
    if (!fgets(buf, (int)cap, stdin)) {
        if (g_interrupted) {
            fputc('\n', stdout);
            exit(130);
        }
        return false;
    }
    size_t n = strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
        buf[--n] = 0;
    return true;
}
