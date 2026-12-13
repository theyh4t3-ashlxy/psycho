#include "fingerprint.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void parse_fingerprint_output(const char *out, fp_info *info)
{
    memset(info, 0, sizeof *info);

    long total = 0, v;
    bool found_user_obj = false;
    for (const char *p = out; (p = strchr(p, '{')) != NULL;) {
        const char *end = p + 1;
        while (*end && *end != '{' && *end != '}')
            end++;
        if (*end != '}') {
            if (*end == '{') {
                p = end;
                continue;
            }
            break;
        }
        if (end > p + 1) {
            char *obj = xmalloc((size_t)(end - p));
            memcpy(obj, p + 1, (size_t)(end - p - 1));
            obj[end - p - 1] = 0;
            long id;
            if ((find_kv_int(obj, "\"userId\"", 0, ":", &id) || find_kv_int(obj, "\"id\"", 0, ":", &id)) && find_kv_int(obj, "\"count\"", 0, ":", &v)) {
                total += v;
                found_user_obj = true;
            }
            free(obj);
        }
        p = end + 1;
    }
    if (found_user_obj) {
        info->has_count = true;
        info->count = (int)total;
    } else if (find_kv_int(out, "\"count\"", 0, ":", &v)) {
        info->has_count = true;
        info->count = (int)v;
    } else if (find_kv_int(out, "enrolled", kv_ci | kv_wb, ":=", &v)) {
        info->has_count = true;
        info->count = (int)v;
    }

    if (find_kv_int(out, "Max Template", kv_ci, ":", &v)) {
        info->has_max = true;
        info->max_templates = (int)v;
    }

    const char *op = kv_next(out, out, "Current operation:", 0, NULL);
    if (op) {
        char line[128];
        size_t n = strcspn(op, "\n");
        if (n >= sizeof line)
            n = sizeof line - 1;
        memcpy(line, op, n);
        line[n] = 0;
        trim_inplace(line);
        lower_inplace(line);
        if (strcmp(line, "null") && (strstr(line, "enroll") || strstr(line, "fingerprint")))
            info->enrolling = true;
    }

    const char *st = kv_next(out, out, "latest sensor status", kv_ci, ":");
    if (st && *st && !isspace((unsigned char)*st)) {
        size_t n = 0;
        while (st[n] && !isspace((unsigned char)st[n]))
            n++;
        if (n >= sizeof info->status)
            n = sizeof info->status - 1;
        memcpy(info->status, st, n);
        info->status[n] = 0;
        info->has_status = true;
    }
}

static bool get_cbge(const char *serial, const root_info *root, long *out)
{
    if (!root)
        return false;
    autorr r = adb_shell(serial, "cat /sys/class/fingerprint/fingerprint/cbgecnt 2>/dev/null", root, 2.0);
    if (r.code == 0 && is_digits(r.out)) {
        *out = strtol(r.out, NULL, 10);
        return true;
    }
    return false;
}

fp_info get_fingerprint_info(const char *serial, const root_info *root)
{
    fp_info info;
    memset(&info, 0, sizeof info);
    autorr r = adb_run(serial, 3.0, "shell", "dumpsys", "fingerprint", NULL);
    if (r.code != 0 || !*r.out)
        return info;
    parse_fingerprint_output(r.out, &info);
    info.has_cbge = get_cbge(serial, root, &info.cbge);
    return info;
}

int is_screen_on(const char *serial)
{
    autorr r = adb_run(serial, 2.5, "shell", "dumpsys", "power", NULL);
    if (r.code != 0)
        return -1;
    if (strstr(r.out, "mWakefulness=Awake") || find_key_lit(r.out, "Display Power:", "state=ON", false))
        return 1;
    if (strstr(r.out, "mWakefulness=Asleep") || strstr(r.out, "mWakefulness=Dozing") || find_key_lit(r.out, "Display Power:", "state=OFF", false))
        return 0;
    return -1;
}

bool is_device_locked(const char *serial)
{
    autorr r = adb_run(serial, 2.5, "shell", "dumpsys", "window", NULL);
    if (r.code != 0)
        return false;
    static const char *marks[] = {"mDreamingLockscreen=true", "isStatusBarKeyguard=true", "mShowingLockscreen=true", "isKeyguardShowing=true", "mKeyguardShowing=true"};
    for (size_t i = 0; i < sizeof marks / sizeof *marks; i++)
        if (strstr(r.out, marks[i]))
            return true;
    return false;
}

bool wake_and_launch_enrollment(const char *serial, bool *locked, char *err, size_t err_cap)
{
    {
        autorr w = adb_run(serial, 2.5, "shell", "input", "keyevent", "KEYCODE_WAKEUP", NULL);
    }
    *locked = is_device_locked(serial);
    static const char *intents[] = {"android.settings.FINGERPRINT_ENROLL", "android.settings.BIOMETRIC_ENROLL"};
    err[0] = 0;
    for (size_t i = 0; i < 2; i++) {
        autorr r = adb_run(serial, 4.0, "shell", "am", "start", "-a", intents[i], NULL);
        autofree char *combined = xfmt("%s %s", r.out, r.err);
        if (r.code == 0 && !contains_ci(combined, "error:") && !contains_ci(combined, "exception")) {
            err[0] = 0;
            return true;
        }
        copy_str(err, err_cap, combined);
        trim_inplace(err);
        lower_inplace(err);
    }
    return false;
}

struct enroll_watcher {
    char serial[serial_max];
    bool has_root;
    root_info root;
    bool has_initial;
    int initial;
    double fp_interval;
    pthread_mutex_t m;
    bool check_lock;
    watcher_events ev;
    event stop, done;
    pthread_t th;
    int refs;
};

static void watcher_unref(enroll_watcher *w)
{
    if (__atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        pthread_mutex_destroy(&w->m);
        event_destroy(&w->stop);
        event_destroy(&w->done);
        free(w);
    }
}

static void *watcher_main(void *arg)
{
    enroll_watcher *w = arg;
    double last_lock = -1e9, last_fp = -1e9;
    while (!event_is_set(&w->stop)) {
        double now = now_mono();
        pthread_mutex_lock(&w->m);
        bool want_lock = w->check_lock;
        pthread_mutex_unlock(&w->m);
        if (want_lock && now - last_lock >= 1.5) {
            last_lock = now;
            if (!is_device_locked(w->serial)) {
                pthread_mutex_lock(&w->m);
                w->check_lock = false;
                w->ev.unlocked = true;
                pthread_mutex_unlock(&w->m);
            }
        }
        if (now - last_fp >= w->fp_interval) {
            last_fp = now;
            fp_info info = get_fingerprint_info(w->serial, w->has_root ? &w->root : NULL);
            pthread_mutex_lock(&w->m);
            w->ev.enrolling = info.enrolling;
            if (info.has_status) {
                w->ev.has_status = true;
                copy_str(w->ev.status, sizeof w->ev.status, info.status);
            }
            if (info.has_cbge) {
                w->ev.has_cbge = true;
                w->ev.cbge = info.cbge;
            }
            if (w->has_initial && info.has_count && info.count > w->initial) {
                w->ev.has_saved = true;
                w->ev.saved = info.count;
                pthread_mutex_unlock(&w->m);
                break;
            }
            pthread_mutex_unlock(&w->m);
        }
        event_wait(&w->stop, 0.25);
    }
    event_set(&w->done);
    watcher_unref(w);
    return NULL;
}

enroll_watcher *watcher_start(const char *serial, bool has_initial, int initial, const root_info *root, bool check_lock, double fp_interval)
{
    enroll_watcher *w = xmalloc(sizeof *w);
    memset(w, 0, sizeof *w);
    copy_str(w->serial, sizeof w->serial, serial);
    if (root) {
        w->has_root = true;
        w->root = *root;
    }
    w->has_initial = has_initial;
    w->initial = initial;
    w->fp_interval = fp_interval;
    w->check_lock = check_lock;
    pthread_mutex_init(&w->m, NULL);
    event_init(&w->stop);
    event_init(&w->done);
    w->refs = 2;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&w->th, &attr, watcher_main, w) != 0) {
        w->refs = 1;
        event_set(&w->done);
    }
    pthread_attr_destroy(&attr);
    return w;
}

// the thread frees itself, stop only waits a moment so a slow adb call can't stall shutdown
void watcher_stop(enroll_watcher *w)
{
    event_set(&w->stop);
    event_wait(&w->done, 0.5);
    watcher_unref(w);
}

watcher_events watcher_poll(enroll_watcher *w)
{
    pthread_mutex_lock(&w->m);
    watcher_events e = w->ev;
    w->ev.unlocked = false;
    pthread_mutex_unlock(&w->m);
    return e;
}
