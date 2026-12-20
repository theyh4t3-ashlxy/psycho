#include "hud.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

void hist_clear(history *h)
{
    h->head = h->count = 0;
}

void hist_push(history *h, double ts, double temp)
{
    if (h->count == hist_cap) {
        h->head = (h->head + 1) % hist_cap;
        h->count--;
    }
    size_t i = (h->head + h->count) % hist_cap;
    h->t[i] = ts;
    h->y[i] = temp;
    h->count++;
}

void hist_trim(history *h, double now, double window)
{
    while (h->count && now - h->t[h->head] > window) {
        h->head = (h->head + 1) % hist_cap;
        h->count--;
    }
}

bool compute_rate(const history *h, double half_life, double *rate)
{
    if (h->count < 4)
        return false;
    size_t last = (h->head + h->count - 1) % hist_cap;
    double t_now = h->t[last];
    if (t_now - h->t[h->head] < 3.0)
        return false;

    for (size_t i = 1; i < h->count; i++) {
        double a = h->y[(h->head + i) % hist_cap], b = h->y[(h->head + i - 1) % hist_cap];
        if (fabs(a - b) > 2.0)
            return false;
    }

    double lam = log(2.0) / half_life;
    double sw = 0, st = 0, sy = 0, stt = 0, sty = 0;
    for (size_t i = 0; i < h->count; i++) {
        size_t k = (h->head + i) % hist_cap;
        double x = h->t[k] - t_now;
        double w = exp(lam * x);
        sw += w;
        st += w * x;
        sy += w * h->y[k];
        stt += w * x * x;
        sty += w * x * h->y[k];
    }
    double denom = sw * stt - st * st;
    if (denom <= 1e-9)
        return false;
    *rate = ((sw * sty - st * sy) / denom) * 60.0;
    return true;
}

void spark_push(spark_buf *s, double v)
{
    if (s->n == spark_cap) {
        memmove(s->v, s->v + 1, (spark_cap - 1) * sizeof *s->v);
        s->n--;
    }
    s->v[s->n++] = v;
}

static const char *spark_chars[] = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};

static void render_sparkline(sbuf *out, const spark_buf *s, size_t width)
{
    if (!s->n) {
        for (size_t i = 0; i < width; i++)
            sb_putc(out, ' ');
        return;
    }
    size_t take = s->n < width ? s->n : width;
    const double *pts = s->v + (s->n - take);
    double lo = pts[0], hi = pts[0];
    for (size_t i = 1; i < take; i++) {
        if (pts[i] < lo)
            lo = pts[i];
        if (pts[i] > hi)
            hi = pts[i];
    }
    double span = hi - lo;
    for (size_t i = take; i < width; i++)
        sb_putc(out, ' ');
    for (size_t i = 0; i < take; i++) {
        int idx = 3;
        if (span >= 0.05) {
            idx = (int)nearbyint(((pts[i] - lo) / span) * 7.0);
            if (idx < 0)
                idx = 0;
            if (idx > 7)
                idx = 7;
        }
        sb_put(out, spark_chars[idx]);
    }
}

// a little rail with the target window drawn heavy and a dot where the phone is right now
static void render_gauge(sbuf *out, const hud_view *v)
{
    enum { cells = 16 };
    double lo = v->cool - 1.0;
    double hi = v->t_max + 2.5;
    if (hi <= lo)
        hi = lo + 1.0;
    double step = (hi - lo) / cells;

    int mark;
    const char *mark_glyph = "●";
    if (v->temp < lo) {
        mark = 0;
        mark_glyph = "◀";
    } else if (v->temp > hi) {
        mark = cells - 1;
        mark_glyph = "▶";
    } else {
        mark = (int)((v->temp - lo) / step);
        if (mark > cells - 1)
            mark = cells - 1;
    }

    int mid_cell = (int)(((v->t_min + v->t_max) / 2.0 - lo) / step);
    bool any_window = false;
    bool in_win[cells];
    for (int i = 0; i < cells; i++) {
        double c = lo + (i + 0.5) * step;
        in_win[i] = c >= v->t_min && c <= v->t_max;
        any_window |= in_win[i];
    }
    if (!any_window && mid_cell >= 0 && mid_cell < cells)
        in_win[mid_cell] = true;

    char mark_codes[48];
    snprintf(mark_codes, sizeof mark_codes, "%s%s", ansi_bold, v->state_color);
    for (int i = 0; i < cells; i++) {
        if (i == mark)
            ui_paint(out, mark_codes, mark_glyph);
        else if (in_win[i])
            ui_paint(out, ansi_green, "━");
        else
            ui_paint(out, ansi_dim, "─");
    }
}

static void format_normal(sbuf *out, const hud_view *v)
{
    const char *trend = " ";
    char rate_str[32] = "  --  ";
    if (v->has_rate) {
        trend = v->rate > 0.15 ? "↑" : (v->rate < -0.15 ? "↓" : "→");
        snprintf(rate_str, sizeof rate_str, "%+4.1f°/m", v->rate);
    }
    char codes[48], tmp[96];
    snprintf(codes, sizeof codes, "%s%s", ansi_bold, v->state_color);

    render_gauge(out, v);
    sb_putc(out, ' ');
    sbuf sp;
    sb_init(&sp);
    render_sparkline(&sp, v->spark, 10);
    ui_paint(out, v->state_color, sp.p);
    sb_free(&sp);

    snprintf(tmp, sizeof tmp, "%5.2f°c%s", v->temp, trend);
    sb_put(out, "  ");
    ui_paint(out, codes, tmp);
    sb_printf(out, " (%+5.2f) %s ", v->delta, rate_str);
    ui_paint(out, ansi_dim, "│");
    sb_putc(out, ' ');

    sbuf st;
    sb_init(&st);
    ui_pad_right(&st, v->status, 22);
    ui_paint(out, v->state_color, st.p);
    sb_free(&st);

    if (v->has_aux && v->aux_label && *v->aux_label)
        sb_printf(out, " %s %5.2f°", v->aux_label, v->aux);
    if (v->has_min)
        sb_printf(out, " min %4.1f°", v->min_seen);
    if (*v->charger)
        sb_printf(out, " [chg:%s]", v->charger);
}

static void format_easy(sbuf *out, const hud_view *v)
{
    const char *pace = "";
    if (v->has_rate) {
        if (v->rate > 6.0)
            pace = "warming FAST";
        else if (v->rate > 0.25)
            pace = "warming up";
        else if (v->rate < -4.0)
            pace = "cooling fast";
        else if (v->rate < -0.25)
            pace = "cooling";
        else
            pace = "steady";
    }

    char cue[200], eta_txt[40], left[40];
    const char *col;
    if (v->triggered) {
        if (v->temp >= v->t_min && v->temp <= v->t_max) {
            left[0] = 0;
            if (v->has_win && v->win_sec < 120)
                snprintf(left, sizeof left, " (~%ds left)", (int)v->win_sec);
            snprintf(cue, sizeof cue, "%s %.2f° headroom%s", v->is_enrolling ? "ENROLLING:" : "ENROLL NOW!", v->t_max - v->temp, left);
            col = ansi_green;
        } else if (v->temp > v->t_max) {
            snprintf(cue, sizeof cue, "%s (+%.2f° over), cool bottom back", v->is_enrolling ? "ENROLLING / TOO WARM" : "TOO WARM", v->temp - v->t_max);
            col = ansi_red;
        } else {
            snprintf(cue, sizeof cue, "%s (-%.2f° under), let it warm slightly", v->is_enrolling ? "ENROLLING / CHILLY" : "A BIT COOL", v->t_min - v->temp);
            col = ansi_cyan;
        }
    } else if (!v->armed) {
        double need = v->temp - v->cool;
        if (need <= 0.0) {
            snprintf(cue, sizeof cue, "ARMING... (below %.1f°)", v->cool);
            col = ansi_cyan;
        } else {
            snprintf(cue, sizeof cue, "COOL DOWN: need %.1f° more (under %.1f°)", need, v->cool);
            col = v->temp > v->t_max + 2.0 ? ansi_red : ansi_yellow;
        }
    } else if (v->temp < v->t_min) {
        double gap = v->t_min - v->temp;
        if (v->pre_alerted) {
            if (v->has_eta && v->eta_sec < 600)
                snprintf(eta_txt, sizeof eta_txt, "~%ds", (int)v->eta_sec);
            else
                snprintf(eta_txt, sizeof eta_txt, "soon");
            snprintf(cue, sizeof cue, "GET READY (%s): unlock phone now!", eta_txt);
            col = ansi_yellow;
        } else if (v->has_rate && v->rate < -0.25) {
            snprintf(cue, sizeof cue, "ARMED (pull off cold!): %.2f° below target", gap);
            col = ansi_cyan;
        } else {
            if (v->has_eta && v->eta_sec < 600)
                snprintf(eta_txt, sizeof eta_txt, "~%ds", (int)v->eta_sec);
            else
                snprintf(eta_txt, sizeof eta_txt, "%.2f° to go", gap);
            snprintf(cue, sizeof cue, "WARMING UP (%s)", eta_txt);
            col = ansi_cyan;
        }
    } else if (v->temp > v->t_max) {
        snprintf(cue, sizeof cue, "OVERSHOT (+%.2f°), cool under %.1f° again", v->temp - v->t_max, v->cool);
        col = ansi_red;
    } else {
        snprintf(cue, sizeof cue, "IN TARGET WINDOW!");
        col = ansi_green;
    }

    char codes[48], blk[48];
    snprintf(codes, sizeof codes, "%s%s", ansi_bold, col);
    snprintf(blk, sizeof blk, " %5.2f°C ", v->temp);
    ui_paint(out, codes, blk);
    sb_putc(out, ' ');
    ui_paint(out, ansi_dim, "│");
    sb_putc(out, ' ');
    ui_paint(out, codes, cue);
    if (v->has_aux && v->aux_label && *v->aux_label)
        sb_printf(out, "  │  %s %5.2f°", v->aux_label, v->aux);
    if (*pace)
        sb_printf(out, "  (%s)", pace);
    if (*v->charger) {
        char up[16];
        copy_str(up, sizeof up, v->charger);
        for (char *p = up; *p; p++)
            if (*p >= 'a' && *p <= 'z')
                *p = (char)(*p - 32);
        sb_printf(out, "  [UNPLUG %s!]", up);
    }
}

void hud_format(sbuf *out, const hud_view *v, bool easy)
{
    if (easy)
        format_easy(out, v);
    else
        format_normal(out, v);
}

void format_duration(char *out, size_t cap, double seconds)
{
    long s = seconds < 0 ? 0 : (long)seconds;
    long m = s / 60;
    s %= 60;
    long h = m / 60;
    m %= 60;
    if (h)
        snprintf(out, cap, "%ldh%02ldm%02lds", h, m, s);
    else if (m)
        snprintf(out, cap, "%ldm%02lds", m, s);
    else
        snprintf(out, cap, "%lds", s);
}
