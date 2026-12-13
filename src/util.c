#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

volatile int g_interrupted = 0;

double now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void sleep_sec(double s)
{
    if (s <= 0)
        return;
    struct timespec ts;
    ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("out of memory\n", stderr);
        abort();
    }
    return p;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

char *xfmt(const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = xmalloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return s;
}

void free_ptr(char **p)
{
    free(*p);
    *p = NULL;
}

static void sb_grow(sbuf *b, size_t extra)
{
    if (b->p && b->len + extra + 1 <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->len + extra + 1)
        cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
}

void sb_init(sbuf *b)
{
    b->p = NULL;
    b->len = b->cap = 0;
    sb_grow(b, 0);
    b->p[0] = 0;
}

void sb_free(sbuf *b)
{
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

char *sb_free_take(sbuf *b)
{
    char *p = b->p;
    b->p = NULL;
    b->len = b->cap = 0;
    return p;
}

void sb_put(sbuf *b, const char *s)
{
    size_t n = strlen(s);
    sb_grow(b, n);
    memcpy(b->p + b->len, s, n + 1);
    b->len += n;
}

void sb_putc(sbuf *b, char c)
{
    sb_grow(b, 1);
    b->p[b->len++] = c;
    b->p[b->len] = 0;
}

void sb_printf(sbuf *b, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_grow(b, (size_t)n);
        vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

lines split_lines(const char *s)
{
    lines l;
    size_t cap = 8;
    l.n = 0;
    l.store = xstrdup(s);
    l.v = xmalloc(cap * sizeof *l.v);
    char *p = l.store;
    while (*p) {
        char *start = p;
        while (*p && *p != '\n' && *p != '\r')
            p++;
        if (l.n == cap) {
            cap *= 2;
            l.v = xrealloc(l.v, cap * sizeof *l.v);
        }
        l.v[l.n++] = start;
        if (*p == '\r' && p[1] == '\n') {
            *p = 0;
            p += 2;
        } else if (*p) {
            *p = 0;
            p++;
        }
    }
    return l;
}

void lines_free(lines *l)
{
    free(l->v);
    free(l->store);
    l->v = NULL;
    l->store = NULL;
    l->n = 0;
}

void trim_inplace(char *s)
{
    size_t n = strlen(s);
    size_t a = 0;
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        n--;
    while (a < n && isspace((unsigned char)s[a]))
        a++;
    memmove(s, s + a, n - a);
    s[n - a] = 0;
}

void lower_inplace(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

bool starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

bool ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

static const char *find_str(const char *hay, const char *needle, bool ci)
{
    if (!ci)
        return strstr(hay, needle);
    size_t nl = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, nl) == 0)
            return hay;
    return NULL;
}

bool contains_ci(const char *hay, const char *needle)
{
    return find_str(hay, needle, true) != NULL;
}

bool is_digits(const char *s)
{
    if (!*s)
        return false;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s))
            return false;
    return true;
}

bool parse_double(const char *s, double *out)
{
    while (isspace((unsigned char)*s))
        s++;
    if (!*s || strpbrk(s, "xX_"))
        return false;
    char *end;
    errno = 0;
    double v = strtod(s, &end);
    if (end == s)
        return false;
    while (isspace((unsigned char)*end))
        end++;
    if (*end)
        return false;
    *out = v;
    return true;
}

void shell_quote(sbuf *b, const char *s)
{
    bool safe = *s != 0;
    for (const char *p = s; *p; p++)
        if (!isalnum((unsigned char)*p) && !strchr("_@%+=:,./-", *p))
            safe = false;
    if (safe) {
        sb_put(b, s);
        return;
    }
    sb_putc(b, '\'');
    for (const char *p = s; *p; p++) {
        if (*p == '\'')
            sb_put(b, "'\"'\"'");
        else
            sb_putc(b, *p);
    }
    sb_putc(b, '\'');
}

bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

bool which_bin(const char *name)
{
    if (strchr(name, '/'))
        return access(name, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path)
        return false;
    char *copy = xstrdup(path);
    bool found = false;
    for (char *save = NULL, *dir = strtok_r(copy, ":", &save); dir && !found; dir = strtok_r(NULL, ":", &save)) {
        char *full = xfmt("%s/%s", dir, name);
        found = access(full, X_OK) == 0;
        free(full);
    }
    free(copy);
    return found;
}

void copy_str(char *dst, size_t cap, const char *src)
{
    if (!cap)
        return;
    snprintf(dst, cap, "%s", src);
}

size_t split_char(char *s, char sep, char **fields, size_t max)
{
    size_t n = 0;
    if (!max)
        return 0;
    fields[n++] = s;
    for (char *p = s; *p; p++) {
        if (*p == sep) {
            *p = 0;
            if (n == max)
                break;
            fields[n++] = p + 1;
        }
    }
    return n;
}

const char *kv_next(const char *text, const char *from, const char *key, unsigned flags, const char *seps)
{
    bool ci = flags & kv_ci;
    bool wb = flags & kv_wb;
    size_t kl = strlen(key);
    const char *p = from;
    while ((p = find_str(p, key, ci)) != NULL) {
        const char *hit = p++;
        if (wb && hit > text && (isalnum((unsigned char)hit[-1]) || hit[-1] == '_'))
            continue;
        const char *q = hit + kl;
        while (isspace((unsigned char)*q))
            q++;
        if (seps) {
            if (*q && strchr(seps, *q))
                q++;
            else
                continue;
        }
        while (isspace((unsigned char)*q))
            q++;
        return q;
    }
    return NULL;
}

bool find_kv_int(const char *text, const char *key, unsigned flags, const char *seps, long *out)
{
    for (const char *q = kv_next(text, text, key, flags, seps); q; q = kv_next(text, q, key, flags, seps)) {
        bool neg = false;
        if ((flags & kv_neg) && *q == '-') {
            neg = true;
            q++;
        }
        if (isdigit((unsigned char)*q)) {
            long v = strtol(q, NULL, 10);
            *out = neg ? -v : v;
            return true;
        }
    }
    return false;
}

bool find_key_lit(const char *text, const char *key, const char *lit, bool ci)
{
    size_t ll = strlen(lit);
    for (const char *q = kv_next(text, text, key, ci ? kv_ci : 0, NULL); q; q = kv_next(text, q, key, ci ? kv_ci : 0, NULL)) {
        if (ci ? strncasecmp(q, lit, ll) == 0 : strncmp(q, lit, ll) == 0)
            return true;
    }
    return false;
}

void event_init(event *e)
{
    pthread_mutex_init(&e->m, NULL);
    pthread_cond_init(&e->c, NULL);
    e->set = false;
}

void event_destroy(event *e)
{
    pthread_cond_destroy(&e->c);
    pthread_mutex_destroy(&e->m);
}

void event_set(event *e)
{
    pthread_mutex_lock(&e->m);
    e->set = true;
    pthread_cond_broadcast(&e->c);
    pthread_mutex_unlock(&e->m);
}

bool event_is_set(event *e)
{
    pthread_mutex_lock(&e->m);
    bool v = e->set;
    pthread_mutex_unlock(&e->m);
    return v;
}

bool event_wait(event *e, double timeout)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct timespec ts;
    double abs_s = (double)tv.tv_sec + (double)tv.tv_usec / 1e6 + timeout;
    ts.tv_sec = (time_t)abs_s;
    ts.tv_nsec = (long)((abs_s - (double)ts.tv_sec) * 1e9);
    pthread_mutex_lock(&e->m);
    while (!e->set) {
        if (pthread_cond_timedwait(&e->c, &e->m, &ts) == ETIMEDOUT)
            break;
    }
    bool v = e->set;
    pthread_mutex_unlock(&e->m);
    return v;
}
