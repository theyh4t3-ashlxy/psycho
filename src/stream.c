#include "stream.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lut.h"
#include "proc.h"
#include "util.h"

typedef struct {
    double ts;
    char *payload;
} item;

struct temp_stream {
    sensor sens;
    proc_stream ps;
    pthread_t th;
    bool th_started;
    pthread_mutex_t m;
    pthread_cond_t c;
    item q[stream_queue];
    size_t head, count;
    event stop;
};

// bounded queue, when it's full the oldest entry makes room
static void enqueue(temp_stream *s, double ts, char *payload)
{
    pthread_mutex_lock(&s->m);
    if (s->count == stream_queue) {
        free(s->q[s->head].payload);
        s->head = (s->head + 1) % stream_queue;
        s->count--;
    }
    item *it = &s->q[(s->head + s->count) % stream_queue];
    it->ts = ts;
    it->payload = payload;
    s->count++;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
}

static bool is_sysfs_mode(const sensor *sn)
{
    return sn->mode == mode_sysfs || sn->mode == mode_sysfs_lut;
}

static void *reader_main(void *arg)
{
    temp_stream *s = arg;
    bool sysfs = is_sysfs_mode(&s->sens);
    sbuf acc, line;
    sb_init(&acc);
    sb_init(&line);
    char buf[2048];
    bool done = false;

    while (!done && !event_is_set(&s->stop)) {
        struct pollfd pf = {s->ps.fd, POLLIN, 0};
        int n = poll(&pf, 1, 200);
        if (n < 0 && errno != EINTR)
            break;
        if (n <= 0)
            continue;
        ssize_t got = read(s->ps.fd, buf, sizeof buf);
        if (got < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (got <= 0)
            break;
        for (ssize_t i = 0; i < got; i++) {
            if (buf[i] != '\n') {
                sb_putc(&line, buf[i]);
                continue;
            }
            trim_inplace(line.p);
            if (sysfs) {
                if (starts_with(line.p, "SYS|"))
                    enqueue(s, now_mono(), xstrdup(line.p));
            } else if (!strcmp(line.p, "---END---")) {
                enqueue(s, now_mono(), sb_free_take(&acc));
                sb_init(&acc);
            } else {
                if (acc.len)
                    sb_putc(&acc, '\n');
                sb_put(&acc, line.p);
            }
            sb_free(&line);
            sb_init(&line);
        }
    }
    sb_free(&acc);
    sb_free(&line);
    enqueue(s, now_mono(), NULL);
    return NULL;
}

temp_stream *stream_start(const char *serial, const sensor *sens, const char *sleep_cmd, const root_info *root)
{
    temp_stream *s = xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->sens = *sens;
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    event_init(&s->stop);
    s->ps.fd = -1;

    const char *trap = "trap 'exit 0' INT TERM HUP PIPE; ";
    sbuf cmd;
    sb_init(&cmd);
    sb_put(&cmd, trap);
    if (is_sysfs_mode(sens)) {
        sbuf p, trig, aux, aux_trig;
        sb_init(&p);
        sb_init(&trig);
        sb_init(&aux);
        sb_init(&aux_trig);
        shell_quote(&p, sens->path);
        if (*sens->trigger_path) {
            sb_put(&trig, "cat ");
            shell_quote(&trig, sens->trigger_path);
            sb_put(&trig, " >/dev/null 2>&1; ");
        }
        if (*sens->aux_path) {
            if (*sens->aux_trigger_path) {
                sb_put(&aux_trig, "cat ");
                shell_quote(&aux_trig, sens->aux_trigger_path);
                sb_put(&aux_trig, " >/dev/null 2>&1; ");
            }
            sb_printf(&aux, "%sx=$(cat ", aux_trig.p);
            shell_quote(&aux, sens->aux_path);
            sb_put(&aux, " 2>/dev/null); ");
        } else {
            sb_put(&aux, "x=''; ");
        }
        sb_printf(&cmd,
                  "while true; do "
                  "%s"
                  "v=$(cat %s 2>/dev/null); "
                  "%s"
                  "s=$(cat /sys/class/power_supply/battery/status 2>/dev/null); "
                  "u=0; w=0; "
                  "if [ \"$s\" = \"Charging\" ]; then "
                  "u=$(cat /sys/class/power_supply/usb/online 2>/dev/null); "
                  "w=$(cat /sys/class/power_supply/wireless/online 2>/dev/null); "
                  "fi; "
                  "echo \"SYS|$v|$s|$u|$w|$x\" || exit 0; "
                  "%s; "
                  "done",
                  trig.p, p.p, aux.p, sleep_cmd);
        sb_free(&p);
        sb_free(&trig);
        sb_free(&aux);
        sb_free(&aux_trig);
    } else if (sens->mode == mode_thermalservice) {
        sb_printf(&cmd,
                  "while true; do "
                  "dumpsys thermalservice 2>/dev/null || exit 1; "
                  "echo \"CHG=$(cat /sys/class/power_supply/battery/status 2>/dev/null)\"; "
                  "echo \"---END---\" || exit 0; "
                  "%s; "
                  "done",
                  sleep_cmd);
    } else {
        sb_printf(&cmd,
                  "while true; do "
                  "dumpsys battery 2>/dev/null || exit 1; "
                  "echo \"---END---\" || exit 0; "
                  "%s; "
                  "done",
                  sleep_cmd);
    }

    const root_info *use_root = sens->use_root ? root : NULL;
    autofree char *wrapped = wrap_root_cmd(cmd.p, use_root);
    sb_free(&cmd);
    char *argv[] = {"adb", "-s", (char *)serial, "shell", wrapped, NULL};
    if (!proc_stream_open(&s->ps, argv)) {
        // behave like an instantly closed pipe so the caller runs its normal recovery path
        enqueue(s, now_mono(), NULL);
        return s;
    }
    if (pthread_create(&s->th, NULL, reader_main, s) == 0)
        s->th_started = true;
    else
        enqueue(s, now_mono(), NULL);
    return s;
}

static void parse_item(const temp_stream *s, double ts, const char *payload, sample *out)
{
    const sensor *sn = &s->sens;
    memset(out, 0, sizeof *out);
    out->ts = ts;

    if (is_sysfs_mode(sn)) {
        char *copy = xstrdup(payload);
        char *parts[8];
        size_t np = split_char(copy, '|', parts, 8);
        double raw;
        if (np < 3 || !*parts[1] || !parse_double(parts[1], &raw)) {
            free(copy);
            return;
        }
        double temp = sn->mode == mode_sysfs_lut ? interpolate_adc_lut(raw, &sn->table) : raw / sn->scale;
        out->has_temp = true;
        out->temp = temp;

        char status[48];
        copy_str(status, sizeof status, parts[2]);
        trim_inplace(status);
        lower_inplace(status);
        bool usb_on = false, wls_on = false;
        if (np > 3) {
            trim_inplace(parts[3]);
            usb_on = !strcmp(parts[3], "1");
        }
        if (np > 4) {
            trim_inplace(parts[4]);
            wls_on = !strcmp(parts[4], "1");
        }
        if (np > 5) {
            trim_inplace(parts[5]);
            double raw_aux;
            if (*parts[5] && parse_double(parts[5], &raw_aux)) {
                double cand;
                if (sn->has_aux_table)
                    cand = interpolate_adc_lut(raw_aux, &sn->aux_table);
                else
                    cand = raw_aux / infer_scale(raw_aux, 10.0, true, temp, true);
                if (cand >= -20.0 && cand <= 85.0 && fabs(cand) >= 0.05) {
                    out->has_aux = true;
                    out->aux = cand;
                }
            }
        }
        if (!strcmp(status, "charging"))
            copy_str(out->charger, sizeof out->charger, wls_on ? "wireless" : (usb_on ? "usb" : "ac"));
        free(copy);
        return;
    }

    if (sn->mode == mode_thermalservice) {
        double v;
        char nm[64];
        if (parse_thermalservice_temp(payload, sn->hal_name, false, 0, &v, nm, sizeof nm)) {
            out->has_temp = true;
            out->temp = v;
        }
        autolines ls = split_lines(payload);
        for (size_t i = 0; i < ls.n; i++) {
            if (starts_with(ls.v[i], "CHG=") && ls.v[i][4]) {
                char st[48];
                copy_str(st, sizeof st, ls.v[i] + 4);
                trim_inplace(st);
                lower_inplace(st);
                if (!strcmp(st, "charging"))
                    copy_str(out->charger, sizeof out->charger, "yes");
                break;
            }
        }
        return;
    }

    long t, st;
    if (find_kv_int(payload, "temperature:", kv_neg, NULL, &t)) {
        out->has_temp = true;
        out->temp = (double)t / 10.0;
    }
    if (find_kv_int(payload, "status:", 0, NULL, &st) && st == 2) {
        if (find_key_lit(payload, "Wireless powered:", "true", true))
            copy_str(out->charger, sizeof out->charger, "wireless");
        else if (find_key_lit(payload, "USB powered:", "true", true))
            copy_str(out->charger, sizeof out->charger, "usb");
        else
            copy_str(out->charger, sizeof out->charger, "ac");
    }
}

rb_status stream_read_batch(temp_stream *s, double timeout, sample *out, size_t *n, bool *eof_seen)
{
    item taken[stream_queue];
    size_t nt = 0;
    double deadline = now_mono() + timeout;
    *n = 0;
    *eof_seen = false;

    pthread_mutex_lock(&s->m);
    while (s->count == 0) {
        if (g_interrupted) {
            pthread_mutex_unlock(&s->m);
            return rb_intr;
        }
        double left = deadline - now_mono();
        if (left <= 0) {
            pthread_mutex_unlock(&s->m);
            return rb_timeout;
        }
        // short slices so ctrl+c is noticed quickly
        double slice = left < 0.2 ? left : 0.2;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        double abs_s = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9 + slice;
        ts.tv_sec = (time_t)abs_s;
        ts.tv_nsec = (long)((abs_s - (double)ts.tv_sec) * 1e9);
        pthread_cond_timedwait(&s->c, &s->m, &ts);
    }
    while (s->count) {
        taken[nt++] = s->q[s->head];
        s->head = (s->head + 1) % stream_queue;
        s->count--;
    }
    pthread_mutex_unlock(&s->m);

    for (size_t i = 0; i < nt; i++) {
        if (!taken[i].payload) {
            *eof_seen = true;
            break;
        }
        parse_item(s, taken[i].ts, taken[i].payload, &out[(*n)++]);
    }
    for (size_t i = 0; i < nt; i++)
        free(taken[i].payload);

    if (*eof_seen && *n == 0)
        return rb_closed;
    return rb_ok;
}

void stream_stop(temp_stream *s)
{
    event_set(&s->stop);
    proc_stream_terminate(&s->ps);
    if (s->th_started)
        pthread_join(s->th, NULL);
    proc_stream_close(&s->ps);
    for (size_t i = 0; i < s->count; i++)
        free(s->q[(s->head + i) % stream_queue].payload);
    event_destroy(&s->stop);
    pthread_cond_destroy(&s->c);
    pthread_mutex_destroy(&s->m);
    free(s);
}
