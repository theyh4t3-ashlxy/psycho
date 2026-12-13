#include "monitor.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "adb.h"
#include "alert.h"
#include "dimmer.h"
#include "fingerprint.h"
#include "hud.h"
#include "sensors.h"
#include "stream.h"
#include "ui.h"
#include "util.h"

typedef struct {
    const options *o;
    char serial[serial_max];
    char hw_serial[96];
    char known_ip[64];
    root_info root;
    bool has_root;
    sensor *sens;
    char sleep_cmd[64];
    double interval, read_timeout;
    bool has_pinned;
    int pinned_zone;
    bool phone_alerts;

    bool has_initial, has_max;
    int initial_count, max_templates;
    dimmer dim;
    FILE *csv;
    temp_stream *stream;
    enroll_watcher *watcher;

    double session_start;
    long samples;
    int triggers;
    double time_in_window;
    bool has_prev_ts;
    double prev_ts;

    bool armed, first_read, pre_alerted, triggered, waiting_for_unlock, keep_final_notif, enrolling, was_enrolling;
    bool has_fp_status;
    char fp_status[64];
    bool has_cbge;
    long cbge;

    int in_window_streak;
    bool has_enter;
    double enter_ts;
    int cool_streak, overshoot_streak, bad_reads, silent_timeouts;
    bool has_min, has_max_seen;
    double min_seen, max_seen;

    bool warned_charging, warned_cold, warned_stale, warned_heating, warned_warm, warned_chilly;
    double last_heat_warn;

    history *hist;
    spark_buf spark;
    double last_change_ts;
    bool has_last_seen;
    double last_seen;
    double min_dwell;
} mon;

static const char *known_ip_or_null(const mon *m)
{
    return m->known_ip[0] ? m->known_ip : NULL;
}

static const root_info *root_ptr(const mon *m)
{
    return m->has_root ? &m->root : NULL;
}

static const char *access_label(const mon *m)
{
    return m->has_root ? m->root.label : "non-root (shell)";
}

static void palert(mon *m, const char *pattern, const char *title, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void palert(mon *m, const char *pattern, const char *title, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char body[320];
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    phone_alert(m->serial, title, body, pattern, m->phone_alerts, false);
}

static double default_interval_for(const char *serial, const sensor *s)
{
    if (s->mode == mode_sysfs || s->mode == mode_sysfs_lut)
        return is_wireless_serial(serial) ? default_wifi_interval : default_usb_interval;
    return default_dumpsys_interval;
}

static double read_timeout_for(const char *serial, double interval)
{
    double base = is_wireless_serial(serial) ? 10.0 : 3.0;
    return fmax(base, interval * 12.0);
}

static void stop_watcher(mon *m)
{
    if (m->watcher) {
        watcher_stop(m->watcher);
        m->watcher = NULL;
    }
}

static void start_watcher(mon *m)
{
    double poll = is_wireless_serial(m->serial) ? 4.0 : 2.0;
    m->watcher = watcher_start(m->serial, m->has_initial, m->initial_count, root_ptr(m), m->waiting_for_unlock, poll);
}

static void stop_stream(mon *m)
{
    if (m->stream) {
        stream_stop(m->stream);
        m->stream = NULL;
    }
}

static void reset_window(mon *m)
{
    m->in_window_streak = 0;
    m->has_enter = false;
}

static void recover_after_drop(mon *m)
{
    stop_watcher(m);
    char fresh[serial_max];
    if (!reconnect_device(m->serial, known_ip_or_null(m), m->hw_serial[0] ? m->hw_serial : NULL, !m->o->usb, fresh, sizeof fresh))
        return;
    copy_str(m->serial, sizeof m->serial, fresh);

    char hint[256];
    m->has_root = adb_detect_root(m->serial, m->o->su[0] ? m->o->su : NULL, m->o->no_root, &m->root, hint, sizeof hint);
    discover_sensor(m->serial, root_ptr(m), m->has_pinned, m->pinned_zone, false, m->o->usb_sensor, m->sens);
    double desired = m->o->has_interval ? m->o->interval : default_interval_for(m->serial, m->sens);
    detect_sleep_cmd(m->serial, fmax(0.05, desired), m->sleep_cmd, sizeof m->sleep_cmd, &m->interval);
    m->read_timeout = read_timeout_for(m->serial, m->interval);
    if (!m->has_initial) {
        fp_info fi = get_fingerprint_info(m->serial, root_ptr(m));
        m->has_initial = fi.has_count;
        m->initial_count = fi.count;
        m->has_max = fi.has_max;
        m->max_templates = fi.max_templates;
    }
    m->last_change_ts = now_mono();
    m->warned_stale = false;
    m->has_enter = false;
    m->has_prev_ts = false;
    if (m->triggered)
        start_watcher(m);
    ui_info("resumed (%s): %s @ %.2fs", m->has_root ? m->root.label : "non-root", m->sens->label, m->interval);
}

static void csv_row(mon *m, const sample *s, const char *status, bool has_rate, double rate)
{
    if (!m->csv)
        return;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    localtime_r(&tv.tv_sec, &tm);
    char stamp[48];
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tm);
    fprintf(m->csv, "%s.%03d,%.2f,%.4f,", stamp, (int)(tv.tv_usec / 1000), s->ts - m->session_start, s->temp);
    if (s->has_aux)
        fprintf(m->csv, "%.4f", s->aux);
    fputc(',', m->csv);
    if (has_rate)
        fprintf(m->csv, "%.2f", rate);
    fprintf(m->csv, ",%s,%d,", status, m->enrolling ? 1 : 0);
    if (m->has_cbge)
        fprintf(m->csv, "%ld", m->cbge);
    fprintf(m->csv, ",%s\n", s->charger);
    fflush(m->csv);
}

// returns true when the batch produced a usable sample, newest one lands in latest
static bool absorb_batch(mon *m, const sample *batch, size_t n, sample *latest)
{
    bool have = false;
    for (size_t i = 0; i < n; i++) {
        const sample *b = &batch[i];
        if (!b->has_temp || b->temp < -15.0 || b->temp > 85.0 || fabs(b->temp) < 0.05 || isnan(b->temp)) {
            m->bad_reads++;
            continue;
        }
        m->bad_reads = 0;
        m->samples++;
        if (m->has_prev_ts && b->temp >= m->o->t_min && b->temp <= m->o->t_max) {
            double dt = b->ts - m->prev_ts;
            if (dt > 0.0 && dt < 5.0)
                m->time_in_window += dt;
        }
        m->prev_ts = b->ts;
        m->has_prev_ts = true;
        if (!m->has_min || b->temp < m->min_seen) {
            m->has_min = true;
            m->min_seen = b->temp;
        }
        if (!m->has_max_seen || b->temp > m->max_seen) {
            m->has_max_seen = true;
            m->max_seen = b->temp;
        }
        hist_push(m->hist, b->ts, b->temp);
        hist_trim(m->hist, b->ts, 20.0);
        spark_push(&m->spark, b->temp);
        *latest = *b;
        have = true;
    }
    return have;
}

static void check_stale(mon *m, const sample *s)
{
    double temp = s->temp;
    if (!m->has_last_seen || fabs(temp - m->last_seen) > 0.001) {
        m->has_last_seen = true;
        m->last_seen = temp;
        m->last_change_ts = s->ts;
        m->warned_stale = false;
    } else if (s->ts - m->last_change_ts > 30.0 && !m->warned_stale && !m->triggered) {
        int scr = is_screen_on(m->serial);
        battery_snap snap = get_battery_snapshot(m->serial);
        if (snap.has_temp && fabs(snap.temp - temp) >= 1.5)
            ui_warn("sensor stuck at %.2f°c while dumpsys battery reads %.1f°c, check --pick-sensor.", temp, snap.temp);
        else if (scr == 0)
            ui_warn("temp hasn't budged in 30s while screen is off, sensor may be cached in doze (tap power to wake).");
        else
            ui_warn("temp hasn't budged in 30s, thermal reading looks flat.");
        m->warned_stale = true;
    }
}

static void check_conditions(mon *m, const sample *s)
{
    double temp = s->temp;
    if (s->charger[0] && !m->warned_charging) {
        ui_warn("phone is charging (%s), take it off power or heat will fight your cooldown.", s->charger);
        m->warned_charging = true;
    } else if (!s->charger[0]) {
        m->warned_charging = false;
    }

    if (temp < 10.0 && !m->warned_cold) {
        ui_warn("under 10°c, pull it out of the cold so you don't get condensation inside.");
        palert(m, "gentle", "too cold (<10°c)", "%.2f°c, pull phone off cold before condensation forms", temp);
        m->warned_cold = true;
    } else if (temp >= 12.0) {
        m->warned_cold = false;
    }

    if (m->first_read) {
        m->first_read = false;
        if (temp < m->o->t_min) {
            m->armed = true;
            ui_info("already below target (%.2f°c), armed! let it warm into the window.", temp);
        }
    }
}

static void update_arming(mon *m, const sample *s)
{
    double temp = s->temp;
    if (temp > m->o->cool) {
        m->cool_streak = 0;
        return;
    }
    if (++m->cool_streak < 2)
        return;

    if (m->triggered) {
        if (!m->enrolling) {
            ui_info("cooled back down, re-arming for another shot.");
            stop_watcher(m);
            dimmer_restore(&m->dim, m->serial);
            m->triggered = false;
            m->pre_alerted = false;
            m->waiting_for_unlock = false;
            m->warned_warm = m->warned_chilly = false;
            reset_window(m);
            m->armed = true;
            palert(m, "ready", "cooled & re-armed", "%.2f°c, pull off cold now and let it glide up gently", temp);
        }
    } else if (!m->armed) {
        ui_info("cooled enough, armed! pull it off the cold and let it warm gently.");
        m->armed = true;
        m->pre_alerted = false;
        char body[96];
        snprintf(body, sizeof body, "%.2f°C, pull phone off cold & let it warm into window", temp);
        pc_alert_sound(false, "Cooled Enough: Armed!", body);
        palert(m, "ready", "cooled enough: armed!", "%.2f°c, pull phone off cold now and let it glide up", temp);
    }
}

typedef struct {
    bool has_rate;
    double rate;
    bool has_eta, has_win;
    double eta_sec, win_sec;
    char eta_str[64];
} outlook;

static void compute_outlook(mon *m, const sample *s, outlook *ol)
{
    double temp = s->temp;
    const options *o = m->o;
    memset(ol, 0, sizeof *ol);
    ol->has_rate = compute_rate(m->hist, 6.0, &ol->rate);

    if (!m->armed && !s->charger[0] && ol->has_rate && ol->rate > 0.8 && temp > o->cool + 1.0) {
        if (!m->warned_heating && s->ts - m->last_heat_warn >= 60.0) {
            ui_warn("phone is heating up instead of cooling, close heavy apps / turn screen off.");
            m->warned_heating = true;
            m->last_heat_warn = s->ts;
        }
    } else if (ol->has_rate && ol->rate <= 0.1) {
        m->warned_heating = false;
    }

    if (ol->has_rate && ol->rate > 0.12) {
        if (m->armed && !m->triggered && temp < o->t_min) {
            ol->has_eta = ol->has_win = true;
            ol->eta_sec = ((o->t_min - temp) / ol->rate) * 60.0;
            ol->win_sec = ((o->t_max - o->t_min) / ol->rate) * 60.0;
            if (ol->eta_sec < 600) {
                int n = snprintf(ol->eta_str, sizeof ol->eta_str, "eta ~%ds", (int)ol->eta_sec);
                if (ol->win_sec < 120)
                    snprintf(ol->eta_str + n, sizeof ol->eta_str - (size_t)n, " (%ds win)", (int)ol->win_sec);
            }
        } else if (temp >= o->t_min && temp <= o->t_max) {
            ol->has_win = true;
            ol->win_sec = ((o->t_max - temp) / ol->rate) * 60.0;
        }
    }
}

static void maybe_pre_alert(mon *m, const sample *s, const outlook *ol)
{
    double temp = s->temp;
    const options *o = m->o;
    if (!(m->armed && !m->triggered && !m->pre_alerted && temp < o->t_min))
        return;
    bool warming_or_unknown = !ol->has_rate || ol->rate >= 0.0;
    bool close_enough = (o->t_min - temp) <= 1.50 && (ol->has_eta && ol->eta_sec <= 15);
    if (!(warming_or_unknown && ((o->t_min - temp) <= 0.40 || close_enough)))
        return;

    m->pre_alerted = true;
    char fast[64] = "", eta_note[80] = "";
    if (ol->has_win && ol->win_sec < 8)
        snprintf(fast, sizeof fast, "fast rebound (~%ds window!)", (int)ol->win_sec);
    if (ol->eta_str[0])
        snprintf(eta_note, sizeof eta_note, " (%s)", ol->eta_str);
    const char *dim_tip = o->dim ? "" : ", dim screen";
    char body[256];
    snprintf(body, sizeof body, "%.2f°C%s, grab%s & unlock phone now%s%s", temp, eta_note, dim_tip, fast[0] ? ", " : "", fast);
    pc_alert_sound(false, "Almost at target temp", body);
    palert(m, "gentle", "almost ready: unlock now", "%.2f°c%s, grab%s & unlock before window opens", temp, eta_note, dim_tip);
    ui_info("heads up, almost at target temp! grab%s and unlock your phone now.%s%s", dim_tip, fast[0] ? " " : "", fast);
}

static void format_status(mon *m, const sample *s, const outlook *ol, char *status, size_t cap, const char **color)
{
    double temp = s->temp;
    const options *o = m->o;
    if (m->triggered) {
        if (temp >= o->t_min && temp <= o->t_max) {
            char left[48] = "";
            if (ol->has_win && ol->win_sec < 120)
                snprintf(left, sizeof left, " (~%ds left)", (int)ol->win_sec);
            snprintf(status, cap, "%s%s", m->enrolling ? "enrolling" : "enroll now", left);
            *color = ansi_green;
        } else if (temp > o->t_max) {
            snprintf(status, cap, "%s", m->enrolling ? "enrolling (warm!)" : "drifted warm!");
            *color = ansi_red;
        } else {
            snprintf(status, cap, "%s", m->enrolling ? "enrolling (cool)" : "dipped cool");
            *color = ansi_cyan;
        }
    } else if (!m->armed) {
        snprintf(status, cap, "cool <%.1f°c first", o->cool);
        *color = temp > o->t_max + 2.0 ? ansi_red : ansi_dim;
    } else if (temp < o->t_min) {
        snprintf(status, cap, "warming%s%s", ol->eta_str[0] ? " " : "", ol->eta_str);
        *color = m->pre_alerted ? ansi_yellow : ansi_cyan;
        m->overshoot_streak = 0;
    } else if (temp > o->t_max) {
        snprintf(status, cap, "overshot (cool again)");
        *color = ansi_red;
        m->overshoot_streak++;
        if (m->overshoot_streak >= 5 || temp > o->t_max + 0.5) {
            m->armed = false;
            m->pre_alerted = false;
            m->overshoot_streak = 0;
            reset_window(m);
            ui_info("overshot target window (%.2f°c), disarmed. cool under %.1f°c again.", temp, o->cool);
        }
    } else {
        snprintf(status, cap, "in window");
        *color = ansi_green;
        m->overshoot_streak = 0;
    }
}

static void draw_hud(mon *m, const sample *s, const outlook *ol, const char *status, const char *color)
{
    hud_view v;
    memset(&v, 0, sizeof v);
    v.temp = s->temp;
    v.delta = s->temp - m->o->baseline;
    v.t_min = m->o->t_min;
    v.t_max = m->o->t_max;
    v.cool = m->o->cool;
    v.has_rate = ol->has_rate;
    v.rate = ol->rate;
    v.has_aux = s->has_aux;
    v.aux = s->aux;
    v.aux_label = m->sens->aux_label;
    v.has_min = m->has_min;
    v.min_seen = m->min_seen;
    v.charger = s->charger;
    v.status = status;
    v.state_color = color;
    v.spark = &m->spark;
    v.armed = m->armed;
    v.triggered = m->triggered;
    v.pre_alerted = m->pre_alerted;
    v.is_enrolling = m->enrolling;
    v.has_eta = ol->has_eta;
    v.eta_sec = ol->eta_sec;
    v.has_win = ol->has_win;
    v.win_sec = ol->win_sec;

    sbuf line;
    sb_init(&line);
    hud_format(&line, &v, m->o->easy);
    ui_status(line.p);
    sb_free(&line);
}

static void fire_trigger(mon *m, const sample *s, const outlook *ol)
{
    double temp = s->temp;
    m->triggered = true;
    m->triggers++;
    m->warned_warm = m->warned_chilly = false;

    char win_hint[48] = "", aux_hint[80] = "";
    if (ol->has_win && ol->win_sec < 120)
        snprintf(win_hint, sizeof win_hint, ", ~%ds win", (int)ol->win_sec);
    if (s->has_aux && m->sens->aux_label[0])
        snprintf(aux_hint, sizeof aux_hint, ", %s %.2f°c", m->sens->aux_label, s->aux);

    char body[256];
    snprintf(body, sizeof body, "%.2f°C%s%s, keep bottom cool & tap steady", temp, aux_hint, win_hint);
    pc_alert_sound(true, "TARGET TEMP HIT: ENROLL NOW!", body);
    palert(m, "urgent", "target hit: enroll now!", "%.2f°c%s%s, rest lower back on cool surface while tapping", temp, aux_hint, win_hint);
    ui_info("target hit (%.2f°c%s), opening fingerprint enrollment...", temp, aux_hint);

    dimmer_dim(&m->dim, m->serial);
    bool locked = false;
    char err[256];
    if (!wake_and_launch_enrollment(m->serial, &locked, err, sizeof err))
        ui_warn("auto-launch failed (%s). open fingerprint settings manually.", err[0] ? err : "unknown");
    if (locked) {
        m->waiting_for_unlock = true;
        ui_warn("screen is locked, unlock your phone now (i'll pop enrollment right after).");
    }
    stop_watcher(m);
    start_watcher(m);
    ui_info("keeping live temp up while you register to 100%%...");
}

static void watch_window(mon *m, const sample *s, const outlook *ol)
{
    double temp = s->temp;
    const options *o = m->o;
    if (!m->armed || m->triggered)
        return;
    if (temp >= o->t_min && temp <= o->t_max && (!ol->has_rate || ol->rate >= -1.0)) {
        if (m->in_window_streak == 0) {
            m->has_enter = true;
            m->enter_ts = s->ts;
        }
        m->in_window_streak++;
        double dwell = m->has_enter ? s->ts - m->enter_ts : 0.0;
        if (m->in_window_streak >= 2 && dwell >= m->min_dwell)
            fire_trigger(m, s, ol);
    } else {
        reset_window(m);
    }
}

// returns true once the new template shows up
static bool watch_enrollment(mon *m, const sample *s)
{
    double temp = s->temp;
    const options *o = m->o;
    char aux_hint[96] = "";
    if (s->has_aux && m->sens->aux_label[0])
        snprintf(aux_hint, sizeof aux_hint, " (%s %.2f°c)", m->sens->aux_label, s->aux);

    if (temp > o->t_max && !m->warned_warm) {
        m->warned_warm = true;
        m->warned_chilly = false;
        palert(m, "warn", "getting warm", "%.2f°c, +%.2f° over target%s, rest lower back on cool surface", temp, temp - o->t_max, aux_hint);
    } else if (temp < o->t_min - 0.30 && !m->warned_chilly && m->enrolling) {
        m->warned_chilly = true;
        m->warned_warm = false;
        palert(m, "cool", "getting chilly", "%.2f°c, -%.2f° under target%s, lift off cold slightly", temp, o->t_min - temp, aux_hint);
    } else if (temp >= o->t_min && temp <= o->t_max) {
        if (m->warned_warm || m->warned_chilly)
            palert(m, "ready", "back in sweet spot!", "%.2f°c%s, good to keep tapping", temp, aux_hint);
        m->warned_warm = m->warned_chilly = false;
    }

    if (!m->watcher)
        return false;
    watcher_events ev = watcher_poll(m->watcher);
    if (ev.has_cbge && m->has_cbge && ev.cbge > m->cbge)
        ui_warn("fp calibration fault (cbgecnt %ld -> %ld) at %.2f°c%s", m->cbge, ev.cbge, temp, aux_hint);
    if (ev.has_cbge) {
        m->has_cbge = true;
        m->cbge = ev.cbge;
    }
    if (ev.has_status && (!m->has_fp_status || strcmp(ev.status, m->fp_status))) {
        ui_info("fingerprint sensor status changed: %s -> %s (at %.2f°c%s)", m->has_fp_status ? m->fp_status : "none", ev.status, temp, aux_hint);
        copy_str(m->fp_status, sizeof m->fp_status, ev.status);
        m->has_fp_status = true;
    }

    if (ev.enrolling && !m->was_enrolling)
        ui_info("active enrollment detected, pausing auto-rearm so your progress won't be interrupted.");
    else if (m->was_enrolling && !ev.enrolling && !ev.has_saved)
        ui_info("enrollment screen closed without saving (at %.2f°c%s).", temp, aux_hint);
    m->enrolling = ev.enrolling;
    m->was_enrolling = ev.enrolling;

    if (ev.unlocked && !m->enrolling) {
        m->waiting_for_unlock = false;
        ui_info("unlocked, popping enrollment screen...");
        bool locked;
        char err[64];
        wake_and_launch_enrollment(m->serial, &locked, err, sizeof err);
    }

    if (ev.has_saved) {
        m->keep_final_notif = true;
        dimmer_restore(&m->dim, m->serial);
        char body[160];
        snprintf(body, sizeof body, "Templates %d -> %d at %.2f°C%s", m->initial_count, ev.saved, temp, aux_hint);
        pc_alert_sound(false, "Fingerprint Saved!", body);
        char pbody[200];
        snprintf(pbody, sizeof pbody, "slots %d -> %d at %.2f°c%s. reboot & test!", m->initial_count, ev.saved, temp, aux_hint);
        phone_alert(m->serial, "fingerprint saved!", pbody, "done", m->phone_alerts, true);
        ui_info("nice! fingerprint saved (%d -> %d) at %.2f°c%s.", m->initial_count, ev.saved, temp, aux_hint);
        ui_info("reboot your phone and test unlocking.");
        return true;
    }
    return false;
}

static bool handle_sample(mon *m, const sample *s)
{
    check_stale(m, s);
    check_conditions(m, s);
    update_arming(m, s);

    outlook ol;
    compute_outlook(m, s, &ol);
    maybe_pre_alert(m, s, &ol);

    char status[96];
    const char *color = ansi_dim;
    format_status(m, s, &ol, status, sizeof status, &color);
    csv_row(m, s, status, ol.has_rate, ol.rate);
    draw_hud(m, s, &ol, status, color);

    watch_window(m, s, &ol);
    if (m->triggered)
        return watch_enrollment(m, s);
    return false;
}

static void rediscover_after_junk(mon *m)
{
    ui_warn("sensor started returning junk/0°c, rediscovering...");
    stop_stream(m);
    m->bad_reads = 0;
    char hint[256];
    m->has_root = adb_detect_root(m->serial, m->o->su[0] ? m->o->su : NULL, m->o->no_root, &m->root, hint, sizeof hint);
    discover_sensor(m->serial, root_ptr(m), m->has_pinned, m->pinned_zone, false, m->o->usb_sensor, m->sens);
    ui_info("switched to: %s", m->sens->label);
}

static void drop_and_recover(mon *m)
{
    stop_stream(m);
    hist_clear(m->hist);
    reset_window(m);
    recover_after_drop(m);
}

static void main_loop(mon *m)
{
    sample *batch = xmalloc(stream_queue * sizeof *batch);
    while (!g_interrupted) {
        if (!m->stream) {
            m->stream = stream_start(m->serial, m->sens, m->sleep_cmd, root_ptr(m));
            m->silent_timeouts = 0;
        }

        size_t n = 0;
        bool eof = false;
        rb_status rb = stream_read_batch(m->stream, m->read_timeout, batch, &n, &eof);
        if (rb == rb_intr)
            break;
        if (rb == rb_timeout) {
            if (is_phone_responsive(m->serial, 2)) {
                if (++m->silent_timeouts >= 2)
                    stop_stream(m);
                continue;
            }
            drop_and_recover(m);
            continue;
        }
        if (rb == rb_closed) {
            drop_and_recover(m);
            continue;
        }
        m->silent_timeouts = 0;
        if (eof)
            stop_stream(m);

        sample latest;
        if (!absorb_batch(m, batch, n, &latest)) {
            if (m->bad_reads >= 5)
                rediscover_after_junk(m);
            continue;
        }
        if (handle_sample(m, &latest))
            break;
    }
    free(batch);
}

static void print_startup(mon *m, const device_info *dev, const char *root_hint, bool has_fp, const fp_info *fp)
{
    const options *o = m->o;
    ui_title("recover: thermal monitor for fingerprint enrollment");
    ui_kv("device", "%s via %s", dev->label, m->serial);
    ui_kv("access", "%s", access_label(m));
    if (root_hint[0])
        ui_warn("%s", root_hint);

    char aux_note[96] = "";
    if (m->sens->aux_path[0])
        snprintf(aux_note, sizeof aux_note, " + %s (%s)", m->sens->aux_label, m->sens->has_aux_table ? "live 0.001°c" : "0.1°c");
    ui_kv("sensor", "%s%s @ every %.2fs", m->sens->label, aux_note, m->interval);
    if (m->sens->mode == mode_dumpsys)
        ui_warn("fell back to cached dumpsys battery (slow when screen is off). run --sensors to inspect.");

    char fp_str[48] = "unknown";
    if (m->has_initial && m->has_max)
        snprintf(fp_str, sizeof fp_str, "%d/%d", m->initial_count, m->max_templates);
    else if (m->has_initial)
        snprintf(fp_str, sizeof fp_str, "%d", m->initial_count);
    char meta[96] = "";
    if (has_fp && fp->has_status && m->has_cbge)
        snprintf(meta, sizeof meta, " (status=%s, cbgecnt=%ld)", fp->status, m->cbge);
    else if (has_fp && fp->has_status)
        snprintf(meta, sizeof meta, " (status=%s)", fp->status);
    else if (m->has_cbge)
        snprintf(meta, sizeof meta, " (cbgecnt=%ld)", m->cbge);
    ui_kv("fingerprints", "%s%s", fp_str, meta);
    if (m->has_initial && m->has_max && m->initial_count >= m->max_templates)
        ui_warn("fingerprint slots are full (%s), delete one before enrolling or it won't save.", fp_str);

    ui_kv("target window", "%.2f°c to %.2f°c (cool under %.1f°c first)", o->t_min, o->t_max, o->cool);
    print_phone_alert_status(m->serial, m->phone_alerts);
    if (o->easy)
        ui_kv("hud", "easy (plain-english)");
    if (o->dim)
        ui_kv("oled dim", "on (auto-dims while enrolling, restores on exit)");
    if (o->log[0])
        ui_kv("csv log", "%s", o->log);
    if (dev->has_battery && dev->battery_pct <= 15)
        ui_warn("battery is low (%d%%), make sure it won't die on reboot.", dev->battery_pct);
    ui_line("%s", "");
    ui_info("press ctrl+c to quit.");
    ui_line("%s", "");
}

static void print_summary(mon *m)
{
    if (m->samples <= 0)
        return;
    char elapsed[32];
    format_duration(elapsed, sizeof elapsed, now_mono() - m->session_start);
    ui_info("session summary: %s | %ld reads | range %.2f°c to %.2f°c | in-window %.1fs | triggers %d", elapsed, m->samples, m->min_seen, m->max_seen, m->time_in_window, m->triggers);
}

static int run(mon *m)
{
    const options *o = m->o;
    hist_clear(m->hist);
    m->phone_alerts = !o->no_phone_alerts;
    m->first_read = true;
    m->last_heat_warn = -999.0;
    m->min_dwell = 0.18;

    pick_device(o->serial, o->ip[0] ? o->ip : NULL, o->usb, o->pick, m->serial, sizeof m->serial);
    get_hw_serial(m->serial, m->hw_serial, sizeof m->hw_serial);
    copy_str(m->known_ip, sizeof m->known_ip, o->ip);

    if (!o->usb) {
        tcpip_result tr;
        setup_tcpip(m->serial, o->ip[0] ? o->ip : NULL, &tr);
        copy_str(m->serial, sizeof m->serial, tr.serial);
        if (tr.ip[0])
            copy_str(m->known_ip, sizeof m->known_ip, tr.ip);
    }

    if (!is_phone_responsive(m->serial, 2)) {
        ui_warn("%s wasn't responding to startup ping, refreshing connection...", m->serial);
        char fresh[serial_max];
        if (!reconnect_device(m->serial, known_ip_or_null(m), m->hw_serial[0] ? m->hw_serial : NULL, !o->usb, fresh, sizeof fresh))
            return 130;
        copy_str(m->serial, sizeof m->serial, fresh);
    }

    char root_hint[256];
    m->has_root = adb_detect_root(m->serial, o->su[0] ? o->su : NULL, o->no_root, &m->root, root_hint, sizeof root_hint);

    if (o->sensors) {
        if (root_hint[0])
            ui_warn("%s", root_hint);
        dump_all_sensors(m->serial, root_ptr(m), o->usb_sensor);
        return 0;
    }

    device_info dev;
    probe_device_info(m->serial, &dev);
    discover_sensor(m->serial, root_ptr(m), o->has_zone, o->zone, o->pick_sensor, o->usb_sensor, m->sens);
    if (o->has_zone)
        m->has_pinned = true, m->pinned_zone = o->zone;
    else if (o->pick_sensor && m->sens->zone >= 0)
        m->has_pinned = true, m->pinned_zone = m->sens->zone;

    if (o->test_alert) {
        ui_title("alert test");
        ui_kv("device", "%s via %s", dev.label, m->serial);
        ui_kv("access", "%s", access_label(m));
        if (root_hint[0])
            ui_warn("%s", root_hint);
        ui_kv("sensor", "%s", m->sens->label);
        print_phone_alert_status(m->serial, m->phone_alerts);
        ui_info("firing test pc beep + desktop notif + phone vibration/notification...");
        char body[320];
        snprintf(body, sizeof body, "Sensor: %s", m->sens->label);
        pc_alert_sound(false, "Temp Monitor Test", body);
        snprintf(body, sizeof body, "sensor: %s", m->sens->label);
        phone_alert(m->serial, "temp monitor test", body, "gentle", m->phone_alerts, true);
        ui_info("done.");
        return 0;
    }

    double desired = o->has_interval ? o->interval : default_interval_for(m->serial, m->sens);
    detect_sleep_cmd(m->serial, fmax(0.05, desired), m->sleep_cmd, sizeof m->sleep_cmd, &m->interval);
    m->read_timeout = read_timeout_for(m->serial, m->interval);

    fp_info fp = get_fingerprint_info(m->serial, root_ptr(m));
    m->has_initial = fp.has_count;
    m->initial_count = fp.count;
    m->has_max = fp.has_max;
    m->max_templates = fp.max_templates;
    m->has_cbge = fp.has_cbge;
    m->cbge = fp.cbge;
    m->has_fp_status = fp.has_status;
    copy_str(m->fp_status, sizeof m->fp_status, fp.status);

    if (o->log[0]) {
        m->csv = fopen(o->log, "w");
        if (!m->csv)
            ui_fatal("couldn't open %s for writing.", o->log);
        fprintf(m->csv, "timestamp,elapsed_s,primary_temp_c,%s_temp_c,rate_c_per_min,state,enrolling,cbgecnt,charger\n", m->sens->aux_label[0] ? m->sens->aux_label : "aux");
        fflush(m->csv);
    }

    dimmer_init(&m->dim, m->serial, o->dim);
    print_startup(m, &dev, root_hint, true, &fp);
    m->session_start = now_mono();
    m->last_change_ts = m->session_start;

    main_loop(m);
    if (g_interrupted)
        ui_info("stopped.");

    stop_watcher(m);
    stop_stream(m);
    dimmer_restore(&m->dim, m->serial);
    if (m->csv)
        fclose(m->csv);
    print_summary(m);
    if (!m->keep_final_notif)
        clear_phone_notif(m->serial);
    return 0;
}

int monitor_run(const options *o)
{
    mon *m = xmalloc(sizeof *m);
    memset(m, 0, sizeof *m);
    m->o = o;
    m->sens = xmalloc(sizeof *m->sens);
    m->hist = xmalloc(sizeof *m->hist);
    int rc = run(m);
    free(m->hist);
    free(m->sens);
    free(m);
    return rc;
}
