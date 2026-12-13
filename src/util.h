#ifndef util_h
#define util_h

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

extern volatile int g_interrupted;

double now_mono(void);
void sleep_sec(double s);

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xfmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void free_ptr(char **p);

#define autofree __attribute__((cleanup(free_ptr)))

typedef struct {
    char *p;
    size_t len, cap;
} sbuf;

void sb_init(sbuf *b);
void sb_free(sbuf *b);
char *sb_free_take(sbuf *b);
void sb_put(sbuf *b, const char *s);
void sb_putc(sbuf *b, char c);
void sb_printf(sbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

typedef struct {
    char **v;
    size_t n;
    char *store;
} lines;

lines split_lines(const char *s);
void lines_free(lines *l);

#define autolines lines __attribute__((cleanup(lines_free)))

void trim_inplace(char *s);
void lower_inplace(char *s);
bool starts_with(const char *s, const char *prefix);
bool ends_with(const char *s, const char *suffix);
bool contains_ci(const char *hay, const char *needle);
bool is_digits(const char *s);
bool parse_double(const char *s, double *out);
void shell_quote(sbuf *b, const char *s);
bool which_bin(const char *name);
bool file_exists(const char *path);
void copy_str(char *dst, size_t cap, const char *src);

// splits in place on a single char, returns field count (empty fields kept)
size_t split_char(char *s, char sep, char **fields, size_t max);

// stand-ins for the handful of regexes the python version leaned on
enum { kv_ci = 1, kv_neg = 2, kv_wb = 4 };
const char *kv_next(const char *text, const char *from, const char *key, unsigned flags, const char *seps);
bool find_kv_int(const char *text, const char *key, unsigned flags, const char *seps, long *out);
bool find_key_lit(const char *text, const char *key, const char *lit, bool ci);

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    bool set;
} event;

void event_init(event *e);
void event_destroy(event *e);
void event_set(event *e);
bool event_is_set(event *e);
bool event_wait(event *e, double timeout);

#endif
