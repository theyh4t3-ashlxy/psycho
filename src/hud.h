#ifndef hud_h
#define hud_h

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

#define hist_cap 16384
#define spark_cap 12

typedef struct {
    double t[hist_cap];
    double y[hist_cap];
    size_t head, count;
} history;

void hist_clear(history *h);
void hist_push(history *h, double ts, double temp);
void hist_trim(history *h, double now, double window);

// exponentially weighted slope in degrees per minute, false when there isn't enough clean data
bool compute_rate(const history *h, double half_life, double *rate);

typedef struct {
    double v[spark_cap];
    size_t n;
} spark_buf;

void spark_push(spark_buf *s, double v);

typedef struct {
    double temp, delta, t_min, t_max, cool;
    bool has_rate;
    double rate;
    bool has_aux;
    double aux;
    const char *aux_label;
    bool has_min;
    double min_seen;
    const char *charger;
    const char *status;
    const char *state_color;
    const spark_buf *spark;
    bool armed, triggered, pre_alerted, is_enrolling;
    bool has_eta;
    double eta_sec;
    bool has_win;
    double win_sec;
} hud_view;

void hud_format(sbuf *out, const hud_view *v, bool easy);
void format_duration(char *out, size_t cap, double seconds);

#endif
