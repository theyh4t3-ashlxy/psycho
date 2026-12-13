#include "alert.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "adb.h"
#include "ui.h"
#include "util.h"

#define notif_tag "temp_monitor"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_idle = PTHREAD_COND_INITIALIZER;
static char g_vib_backend[16] = "";
static bool g_posted = false;
static int g_inflight = 0;

static void run_quiet(char *const argv[], double timeout)
{
    autorr r = proc_run(argv, timeout);
}

typedef struct {
    char *title;
    char *body;
    bool urgent;
} pc_job;

static void *notify_main(void *arg)
{
    pc_job *j = arg;
#ifdef __APPLE__
    if (which_bin("osascript")) {
        sbuf t, b, script;
        sb_init(&t);
        sb_init(&b);
        sb_init(&script);
        for (const char *p = j->title; *p; p++) {
            if (*p == '"')
                sb_putc(&t, '\\');
            sb_putc(&t, *p);
        }
        for (const char *p = j->body; *p; p++) {
            if (*p == '"')
                sb_putc(&b, '\\');
            sb_putc(&b, *p);
        }
        sb_printf(&script, "display notification \"%s\" with title \"%s\"", b.p, t.p);
        char *argv[] = {"osascript", "-e", script.p, NULL};
        run_quiet(argv, 2.0);
        sb_free(&t);
        sb_free(&b);
        sb_free(&script);
    }
#else
    if (which_bin("notify-send")) {
        char *argv[] = {"notify-send", "-u", j->urgent ? "critical" : "normal", "-a", "temp_monitor", j->title, j->body, NULL};
        run_quiet(argv, 2.0);
    }
#endif
    free(j->title);
    free(j->body);
    free(j);
    return NULL;
}

static void spawn_detached(void *(*fn)(void *), void *arg)
{
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, fn, arg) != 0)
        fn(arg);
    pthread_attr_destroy(&attr);
}

static void *sound_main(void *arg)
{
    bool urgent = arg != NULL;
    fputc('\a', stdout);
    fflush(stdout);
#ifdef __APPLE__
    const char *snd = urgent ? "/System/Library/Sounds/Hero.aiff" : "/System/Library/Sounds/Tink.aiff";
    if (file_exists(snd)) {
        for (int i = 0; i < (urgent ? 2 : 1); i++) {
            char *argv[] = {"afplay", (char *)snd, NULL};
            run_quiet(argv, 15.0);
        }
    }
#else
    static const char *tools[][2] = {
        {"pw-play", "/usr/share/sounds/freedesktop/stereo/complete.oga"},
        {"paplay", "/usr/share/sounds/freedesktop/stereo/complete.oga"},
        {"aplay", "/usr/share/sounds/alsa/Front_Center.wav"},
    };
    for (size_t i = 0; i < 3; i++) {
        if (which_bin(tools[i][0]) && file_exists(tools[i][1])) {
            char *argv[] = {(char *)tools[i][0], (char *)tools[i][1], NULL};
            run_quiet(argv, 15.0);
            break;
        }
    }
    (void)urgent;
#endif
    return NULL;
}

void pc_alert_sound(bool urgent, const char *title, const char *body)
{
    if (title && body) {
        pc_job *j = xmalloc(sizeof *j);
        j->title = xstrdup(title);
        j->body = xstrdup(body);
        j->urgent = urgent;
        spawn_detached(notify_main, j);
    }
    spawn_detached(sound_main, urgent ? (void *)1 : NULL);
}

typedef struct {
    const char *name;
    int steps;
    int dur[5], amp[5];
} vib_pattern;

static const vib_pattern patterns[] = {
    {"gentle", 3, {130, 80, 130}, {190, 0, 190}},
    {"ready", 3, {100, 70, 100}, {200, 0, 200}},
    {"urgent", 5, {200, 90, 200, 90, 320}, {255, 0, 255, 0, 255}},
    {"warn", 3, {220, 100, 220}, {240, 0, 240}},
    {"cool", 3, {120, 90, 120}, {180, 0, 180}},
    {"done", 3, {90, 70, 170}, {210, 0, 255}},
};

static void run_phone_vibrate(const char *serial, const char *pattern)
{
    const vib_pattern *pat = &patterns[0];
    for (size_t i = 0; i < sizeof patterns / sizeof *patterns; i++)
        if (!strcmp(patterns[i].name, pattern))
            pat = &patterns[i];

    sbuf wf;
    sb_init(&wf);
    for (int i = 0; i < pat->steps; i++)
        sb_printf(&wf, "%s%d %d", i ? " " : "", pat->dur[i], pat->amp[i]);
    int fallback = !strcmp(pattern, "urgent") ? 350 : 180;

    char names[4][16] = {"vm_force_wf", "vm_wf", "vm_oneshot", "legacy"};
    char *cmds[4];
    cmds[0] = xfmt("cmd vibrator_manager synced -f waveform -a %s", wf.p);
    cmds[1] = xfmt("cmd vibrator_manager synced waveform -a %s", wf.p);
    cmds[2] = xfmt("cmd vibrator_manager synced oneshot %d", fallback);
    cmds[3] = xfmt("cmd vibrator vibrate %d temp_alert", fallback);
    sb_free(&wf);

    pthread_mutex_lock(&g_lock);
    char preferred[16];
    copy_str(preferred, sizeof preferred, g_vib_backend);
    pthread_mutex_unlock(&g_lock);

    int order[4] = {0, 1, 2, 3};
    if (*preferred) {
        // stable: the preferred backend goes first, the rest keep their order
        int n = 0, first = -1;
        for (int i = 0; i < 4; i++)
            if (!strcmp(names[i], preferred))
                first = i;
        if (first >= 0) {
            order[n++] = first;
            for (int i = 0; i < 4; i++)
                if (i != first)
                    order[n++] = i;
        }
    }

    static const char *bad[] = {"unknown", "error", "usage:", "exception", "can't find", "not found"};
    for (int k = 0; k < 4; k++) {
        int i = order[k];
        autorr r = adb_run(serial, 2.5, "shell", cmds[i], NULL);
        autofree char *combined = xfmt("%s %s", r.out, r.err);
        bool is_bad = false;
        for (size_t b = 0; b < sizeof bad / sizeof *bad; b++)
            if (contains_ci(combined, bad[b]))
                is_bad = true;
        if (r.code == 0 && !is_bad) {
            pthread_mutex_lock(&g_lock);
            copy_str(g_vib_backend, sizeof g_vib_backend, names[i]);
            pthread_mutex_unlock(&g_lock);
            break;
        }
    }
    for (int i = 0; i < 4; i++)
        free(cmds[i]);
}

static char *sanitize_notif_arg(const char *text)
{
    char *s = xstrdup(text);
    trim_inplace(s);
    lower_inplace(s);
    if (s[0] == '-') {
        char *r = xfmt("temp %s", s);
        free(s);
        return r;
    }
    return s;
}

typedef struct {
    char serial[serial_max];
    char *title;
    char *body;
    char pattern[16];
    bool counted;
} phone_job;

static void phone_send(phone_job *j)
{
    sbuf cmd;
    sb_init(&cmd);
    sb_put(&cmd, "cmd notification post -S bigtext -t ");
    shell_quote(&cmd, j->title);
    sb_put(&cmd, " " notif_tag " ");
    shell_quote(&cmd, j->body);
    {
        autorr r = adb_run(j->serial, 2.5, "shell", cmd.p, NULL);
    }
    sb_free(&cmd);
    pthread_mutex_lock(&g_lock);
    g_posted = true;
    pthread_mutex_unlock(&g_lock);
    run_phone_vibrate(j->serial, j->pattern);
}

static void *phone_main(void *arg)
{
    phone_job *j = arg;
    phone_send(j);
    pthread_mutex_lock(&g_lock);
    g_inflight--;
    pthread_cond_broadcast(&g_idle);
    pthread_mutex_unlock(&g_lock);
    free(j->title);
    free(j->body);
    free(j);
    return NULL;
}

void phone_alert(const char *serial, const char *title, const char *body, const char *pattern, bool enabled, bool blocking)
{
    if (!enabled || !serial || !*serial)
        return;
    phone_job *j = xmalloc(sizeof *j);
    copy_str(j->serial, sizeof j->serial, serial);
    j->title = sanitize_notif_arg(title);
    j->body = sanitize_notif_arg(body);
    copy_str(j->pattern, sizeof j->pattern, pattern ? pattern : "gentle");
    j->counted = false;

    if (blocking) {
        phone_send(j);
        free(j->title);
        free(j->body);
        free(j);
        return;
    }
    pthread_mutex_lock(&g_lock);
    g_inflight++;
    g_posted = true;
    pthread_mutex_unlock(&g_lock);
    spawn_detached(phone_main, j);
}

void clear_phone_notif(const char *serial)
{
    pthread_mutex_lock(&g_lock);
    double end = now_mono() + 1.5;
    while (g_inflight > 0 && now_mono() < end) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&g_idle, &g_lock, &ts);
    }
    bool posted = g_posted;
    pthread_mutex_unlock(&g_lock);
    if (!(posted && serial && *serial))
        return;

    {
        autorr r = adb_run(serial, 1.5, "shell", "cmd notification cancel " notif_tag, NULL);
        autofree char *combined = xfmt("%s %s", r.out, r.err);
        if (r.code == 0 && !contains_ci(combined, "unknown command"))
            return;
    }
    autorr l = adb_run(serial, 2.0, "shell", "cmd notification list", NULL);
    if (l.code == 0 && *l.out) {
        autolines ls = split_lines(l.out);
        for (size_t i = 0; i < ls.n; i++) {
            char key[512];
            copy_str(key, sizeof key, ls.v[i]);
            trim_inplace(key);
            if (strstr(key, "|" notif_tag "|")) {
                sbuf cmd;
                sb_init(&cmd);
                sb_put(&cmd, "cmd notification snooze --for 86400000 ");
                shell_quote(&cmd, key);
                autorr s = adb_run(serial, 1.5, "shell", cmd.p, NULL);
                sb_free(&cmd);
            }
        }
    }
}

typedef struct {
    bool has;
    int v;
} opt_int;

typedef struct {
    bool has;
    int cur, max;
} vol;

typedef struct {
    opt_int ringer, zen, all_off, vib_on, vib_notif, vib_ring;
    vol ring_vol, notif_vol;
} phone_state;

static opt_int line_int(const lines *ls, const char *prefix)
{
    opt_int r = {false, 0};
    size_t pl = strlen(prefix);
    for (size_t i = 0; i < ls->n; i++) {
        if (strncmp(ls->v[i], prefix, pl) || ls->v[i][pl] != '=')
            continue;
        char val[32];
        copy_str(val, sizeof val, ls->v[i] + pl + 1);
        trim_inplace(val);
        const char *d = val[0] == '-' ? val + 1 : val;
        if (is_digits(d)) {
            r.has = true;
            r.v = atoi(val);
        }
    }
    return r;
}

static vol stream_vol(const char *out, const char *tag)
{
    vol r = {false, 0, 0};
    autofree char *start = xfmt("%s_START", tag);
    autofree char *end = xfmt("%s_END", tag);
    const char *s = strstr(out, start);
    if (!s)
        return r;
    s += strlen(start);
    const char *e = strstr(s, end);
    if (!e)
        return r;
    autofree char *block = xmalloc((size_t)(e - s) + 1);
    memcpy(block, s, (size_t)(e - s));
    block[e - s] = 0;
    const char *vm = strstr(block, "volume is ");
    int cur, lo, max;
    if (vm && sscanf(vm, "volume is %d in range [%d..%d]", &cur, &lo, &max) == 3) {
        r.has = true;
        r.cur = cur;
        r.max = max;
    }
    return r;
}

static void parse_phone_alert_state(const char *out, phone_state *st)
{
    autolines ls = split_lines(out);
    st->ringer = line_int(&ls, "RINGER");
    st->zen = line_int(&ls, "ZEN");
    st->all_off = line_int(&ls, "ALL_OFF");
    st->vib_on = line_int(&ls, "VIB_ON");
    st->vib_notif = line_int(&ls, "VIB_NOTIF");
    st->vib_ring = line_int(&ls, "VIB_RING");
    st->ring_vol = stream_vol(out, "VOL_RING");
    st->notif_vol = stream_vol(out, "VOL_NOTIF");
}

static void summarize(const phone_state *s, sbuf *summary, char warns[][200], size_t *nw)
{
    static const char *rm_names[] = {"silent", "vibrate", "sound"};
    bool first = true;
#define add_part(...)                  \
    do {                               \
        if (!first)                    \
            sb_put(summary, ", ");     \
        sb_printf(summary, __VA_ARGS__); \
        first = false;                 \
    } while (0)
    if (s->ringer.has && s->ringer.v >= 0 && s->ringer.v <= 2)
        add_part("ringer=%s", rm_names[s->ringer.v]);
    if (s->ring_vol.has)
        add_part("ring=%d/%d", s->ring_vol.cur, s->ring_vol.max);
    if (s->notif_vol.has)
        add_part("notif=%d/%d", s->notif_vol.cur, s->notif_vol.max);
    if (s->vib_notif.has)
        add_part("vib=%d", s->vib_notif.v);
    else if (s->vib_on.has)
        add_part("vib=%s", s->vib_on.v ? "on" : "off");
    if (s->zen.has && s->zen.v > 0)
        add_part("dnd=%d", s->zen.v);
#undef add_part

    *nw = 0;
#define warn(...) \
    do { \
        if (*nw < 8) \
            snprintf(warns[(*nw)++], 200, __VA_ARGS__); \
    } while (0)
    if (s->all_off.has && s->all_off.v == 1)
        warn("accessibility 'mute all sounds' is ON (all_sound_off=1), phone won't make sound");
    if (s->zen.has && s->zen.v > 0)
        warn("do not disturb is ON (zen_mode=%d), phone banners/sound may be suppressed", s->zen.v);

    if (s->ringer.has && s->ringer.v == 0) {
        warn("phone is in SILENT mode, notification won't ding (pc beep + forced buzz only)");
    } else if (s->ringer.has && s->ringer.v == 1) {
        warn("phone is in VIBRATE-ONLY mode, notification won't ding (buzz + pc beep only)");
    } else {
        char zeros[100] = "";
        if (s->ring_vol.has && s->ring_vol.cur == 0)
            snprintf(zeros, sizeof zeros, "ringtone 0/%d", s->ring_vol.max);
        if (s->notif_vol.has && s->notif_vol.cur == 0) {
            size_t l = strlen(zeros);
            snprintf(zeros + l, sizeof zeros - l, "%snotification 0/%d", l ? ", " : "", s->notif_vol.max);
        }
        if (*zeros)
            warn("phone volume is all the way down (%s)", zeros);
    }

    if (s->vib_on.has && s->vib_on.v == 0)
        warn("master vibration is OFF (vibrate_on=0), phone buzz may be suppressed");
    else if (s->vib_notif.has && s->vib_notif.v == 0 && (!s->vib_ring.has || s->vib_ring.v == 0))
        warn("phone vibration intensity is 0 (ring & notif), forced buzz may feel weak/off");
    else if (s->vib_notif.has && s->vib_notif.v == 0)
        warn("notification vibration intensity is 0");
#undef warn
}

static bool probe_phone_alert_state(const char *serial, phone_state *st)
{
    const char *probe =
        "echo \"RINGER=$(settings get global mode_ringer 2>/dev/null)\"; "
        "echo \"ZEN=$(settings get global zen_mode 2>/dev/null)\"; "
        "echo \"ALL_OFF=$(settings get system all_sound_off 2>/dev/null)\"; "
        "echo \"VIB_ON=$(settings get system vibrate_on 2>/dev/null)\"; "
        "VN=$(settings get system SEM_VIBRATION_NOTIFICATION_INTENSITY 2>/dev/null); "
        "if [ -z \"$VN\" ] || [ \"$VN\" = \"null\" ]; then "
        "  VN=$(settings get system notification_vibration_intensity 2>/dev/null); "
        "fi; "
        "echo \"VIB_NOTIF=$VN\"; "
        "VR=$(settings get system VIB_RECVCALL_MAGNITUDE 2>/dev/null); "
        "if [ -z \"$VR\" ] || [ \"$VR\" = \"null\" ]; then "
        "  VR=$(settings get system ring_vibration_intensity 2>/dev/null); "
        "fi; "
        "echo \"VIB_RING=$VR\"; "
        "echo \"VOL_RING_START\"; cmd media_session volume --stream 2 --get 2>&1; echo \"VOL_RING_END\"; "
        "echo \"VOL_NOTIF_START\"; cmd media_session volume --stream 5 --get 2>&1; echo \"VOL_NOTIF_END\"";
    autorr r = adb_run(serial, 3.5, "shell", probe, NULL);
    if (r.code != 0 || !*r.out)
        return false;
    parse_phone_alert_state(r.out, st);
    return true;
}

void print_phone_alert_status(const char *serial, bool enabled)
{
    if (!enabled) {
        ui_kv("phone alerts", "off");
        return;
    }
    phone_state st;
    if (!probe_phone_alert_state(serial, &st)) {
        ui_kv("phone alerts", "on (vibrate + notification)");
        return;
    }
    sbuf summary;
    sb_init(&summary);
    char warns[8][200];
    size_t nw;
    summarize(&st, &summary, warns, &nw);
    if (summary.len)
        ui_kv("phone alerts", "on (%s)", summary.p);
    else
        ui_kv("phone alerts", "on (vibrate + notification)");
    for (size_t i = 0; i < nw; i++)
        ui_warn("%s", warns[i]);
    sb_free(&summary);
}
