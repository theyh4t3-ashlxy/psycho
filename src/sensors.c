#include "sensors.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui.h"
#include "util.h"

#define deg "\xc2\xb0"

static sensor *sensor_list_add(sensor_list *l)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, l->cap * sizeof *l->v);
    }
    sensor *s = &l->v[l->n++];
    memset(s, 0, sizeof *s);
    s->scale = 1.0;
    s->zone = -1;
    return s;
}

void sensor_list_free(sensor_list *l)
{
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

void zone_list_free(zone_list *z)
{
    free(z->v);
    z->v = NULL;
    z->n = 0;
}

static void root_tag(const root_info *root, char *out, size_t cap)
{
    if (root)
        snprintf(out, cap, ", %s", root->manager);
    else
        out[0] = 0;
}

battery_snap get_battery_snapshot(const char *serial)
{
    battery_snap snap;
    memset(&snap, 0, sizeof snap);
    autorr r = adb_run(serial, 3.5, "shell", "dumpsys", "battery", NULL);
    if (r.code != 0 || !*r.out)
        return snap;

    long v;
    if (find_kv_int(r.out, "temperature:", kv_neg, NULL, &v)) {
        double t = (double)v / 10.0;
        if (t >= -15.0 && t <= 80.0 && fabs(t) >= 0.1) {
            snap.has_temp = true;
            snap.temp = t;
        }
    }
    if (find_kv_int(r.out, "level:", 0, NULL, &v)) {
        snap.has_level = true;
        snap.level = (int)v;
    }
    if (find_key_lit(r.out, "Wireless powered:", "true", true))
        copy_str(snap.charger, sizeof snap.charger, "wireless");
    else if (find_key_lit(r.out, "USB powered:", "true", true))
        copy_str(snap.charger, sizeof snap.charger, "usb");
    else if (find_key_lit(r.out, "AC powered:", "true", true))
        copy_str(snap.charger, sizeof snap.charger, "ac");
    return snap;
}

// text after field, either the longest run of chars in set or everything up to the first char in set
static bool block_field(const char *block, const char *field, const char *set, bool until, char *out, size_t cap)
{
    const char *p = strstr(block, field);
    if (!p)
        return false;
    p += strlen(field);
    size_t n = until ? strcspn(p, set) : strspn(p, set);
    if (!n || n >= cap)
        return false;
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

typedef struct {
    int prio;
    double diff;
    char name[64];
    double val;
} ts_cand;

static int cmp_ts(const void *x, const void *y)
{
    const ts_cand *a = x, *b = y;
    if (a->prio != b->prio)
        return a->prio - b->prio;
    if (a->diff != b->diff)
        return a->diff < b->diff ? -1 : 1;
    int c = strcmp(a->name, b->name);
    if (c)
        return c;
    return a->val < b->val ? -1 : (a->val > b->val);
}

bool parse_thermalservice_temp(const char *payload, const char *preferred_name, bool has_ref, double ref, double *val, char *name, size_t cap)
{
    const char *section = payload;
    char *copy = NULL;
    const char *hal = strstr(payload, "Current temperatures from HAL:");
    if (hal) {
        copy = xstrdup(hal);
        char *end = strstr(copy, "Current cooling devices");
        if (end)
            *end = 0;
        section = copy;
    }

    static const char *exact[] = {"bat", "batt", "battery", "sec-battery", "batt-therm", "battery_therm", "batt_therm"};
    static const char *bad[] = {"subbat", "sub_bat", "sub-bat", "chg", "charger", "usb", "wls", "wireless", "vbat", "virtual", "dummy"};

    ts_cand cands[64];
    size_t nc = 0;
    bool direct = false;
    for (const char *p = section; (p = strstr(p, "Temperature{")) != NULL && !direct;) {
        p += strlen("Temperature{");
        const char *close = strchr(p, '}');
        if (!close)
            break;
        char block[512];
        size_t bl = (size_t)(close - p);
        if (bl >= sizeof block)
            bl = sizeof block - 1;
        memcpy(block, p, bl);
        block[bl] = 0;
        p = close + 1;
        if (!bl)
            continue;

        char vs[64], ts[16], nm[64];
        bool have_v = block_field(block, "mValue=", "-.0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", false, vs, sizeof vs);
        bool have_t = block_field(block, "mType=", "0123456789", false, ts, sizeof ts);
        if (!have_v || !have_t)
            continue;
        double v;
        if (!parse_double(vs, &v))
            continue;
        if (isnan(v) || isinf(v) || v < -20.0 || v > 85.0)
            continue;

        if (!block_field(block, "mName=", ", \t\r\n}", true, nm, sizeof nm))
            copy_str(nm, sizeof nm, "unknown");

        if (preferred_name) {
            if (!strcmp(nm, preferred_name)) {
                *val = v;
                copy_str(name, cap, nm);
                direct = true;
            }
            continue;
        }
        if (fabs(v) < 0.05)
            continue;

        char low[64];
        copy_str(low, sizeof low, nm);
        lower_inplace(low);
        bool skip = false;
        for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
            if (strstr(low, bad[i]))
                skip = true;
        if (skip)
            continue;

        int m_type = atoi(ts);
        int prio;
        if (m_type == 2) {
            prio = 1;
            for (size_t i = 0; i < sizeof exact / sizeof *exact; i++)
                if (!strcmp(low, exact[i]))
                    prio = 0;
        } else if (strstr(low, "batt") || !strcmp(low, "bat")) {
            prio = 2;
        } else {
            continue;
        }
        double diff = has_ref ? fabs(v - ref) : 0.0;
        if (has_ref && diff > 10.0)
            continue;
        if (nc < 64) {
            cands[nc].prio = prio;
            cands[nc].diff = diff;
            copy_str(cands[nc].name, sizeof cands[nc].name, nm);
            cands[nc].val = v;
            nc++;
        }
    }
    free(copy);

    if (direct)
        return true;
    if (!nc)
        return false;
    qsort(cands, nc, sizeof *cands, cmp_ts);
    *val = cands[0].val;
    copy_str(name, cap, cands[0].name);
    return true;
}

typedef struct {
    const char *k;
    const char *v;
} kvent;

static const char *kv_get(const kvent *e, size_t n, const char *key)
{
    for (size_t i = n; i-- > 0;)
        if (!strcmp(e[i].k, key))
            return e[i].v;
    return "";
}

static size_t parse_kv(lines *ls, kvent *e, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < ls->n && n < max; i++) {
        char *eq = strchr(ls->v[i], '=');
        if (!eq)
            continue;
        *eq = 0;
        trim_inplace(ls->v[i]);
        trim_inplace(eq + 1);
        e[n].k = ls->v[i];
        e[n].v = eq + 1;
        n++;
    }
    return n;
}

static bool make_lut(const char *adc_b64, const char *data_b64, lut *out)
{
    int adc[lut_max], data[lut_max];
    long na = decode_dt_be32(adc_b64, adc, lut_max);
    long nd = decode_dt_be32(data_b64, data, lut_max);
    if (na < 0 || nd < 0)
        return false;
    return build_adc_lut(adc, (size_t)na, data, (size_t)nd, out);
}

#define batt_adc_path "/sys/class/power_supply/battery/batt_temp_adc"
#define batt_raw_path "/sys/class/power_supply/battery/batt_temp_raw"
#define usb_sys_path "/sys/class/power_supply/battery/usb_temp"

void probe_samsung_live_sensors(const char *serial, const root_info *root, bool has_ref, double ref, bool prefer_usb, sensor_list *out)
{
    char rtag[40];
    root_tag(root, rtag, sizeof rtag);

    const char *probe_cmd =
        "ADC_PATH=/sys/class/power_supply/battery/batt_temp_adc; "
        "RAW_PATH=/sys/class/power_supply/battery/batt_temp_raw; "
        "USB_IIO=$(ls /sys/bus/iio/devices/iio:device*/in_temp_usb_thm_input 2>/dev/null | head -n 1); "
        "USB_SYS=/sys/class/power_supply/battery/usb_temp; "
        "DT_DIR=/sys/firmware/devicetree/base/samsung_mobile_device/battery; "
        "if [ ! -f \"$DT_DIR/battery,temp_table_adc\" ]; then "
        "  FOUND=$(find /sys/firmware/devicetree/base -maxdepth 4 -name \"battery,temp_table_adc\" 2>/dev/null | head -n 1); "
        "  [ -n \"$FOUND\" ] && DT_DIR=${FOUND%/*}; "
        "fi; "
        "RAW=$(cat \"$RAW_PATH\" 2>/dev/null); [ -z \"$RAW\" ] && RAW=$(cat \"$RAW_PATH\" 2>/dev/null); "
        "ADC=$(cat \"$ADC_PATH\" 2>/dev/null); [ -z \"$ADC\" ] && ADC=$(cat \"$ADC_PATH\" 2>/dev/null); "
        "UIIO=\"\"; [ -n \"$USB_IIO\" ] && UIIO=$(cat \"$USB_IIO\" 2>/dev/null); "
        "USYS=$(cat \"$USB_SYS\" 2>/dev/null); "
        "echo \"RAW=$RAW\"; "
        "echo \"ADC=$ADC\"; "
        "echo \"USB_IIO_PATH=$USB_IIO\"; "
        "echo \"UIIO=$UIIO\"; "
        "echo \"USYS=$USYS\"; "
        "if [ -f \"$DT_DIR/battery,temp_table_adc\" ] && [ -f \"$DT_DIR/battery,temp_table_data\" ]; then "
        "  echo \"LUT_ADC=$(base64 \"$DT_DIR/battery,temp_table_adc\" 2>/dev/null | tr -d \"\\r\\n\")\"; "
        "  echo \"LUT_DATA=$(base64 \"$DT_DIR/battery,temp_table_data\" 2>/dev/null | tr -d \"\\r\\n\")\"; "
        "fi; "
        "if [ -f \"$DT_DIR/battery,usb_temp_table_adc\" ] && [ -f \"$DT_DIR/battery,usb_temp_table_data\" ]; then "
        "  echo \"ULUT_ADC=$(base64 \"$DT_DIR/battery,usb_temp_table_adc\" 2>/dev/null | tr -d \"\\r\\n\")\"; "
        "  echo \"ULUT_DATA=$(base64 \"$DT_DIR/battery,usb_temp_table_data\" 2>/dev/null | tr -d \"\\r\\n\")\"; "
        "fi";
    autorr r = adb_shell(serial, probe_cmd, root, 4.5);
    if (r.code != 0 || !*r.out)
        return;

    autolines ls = split_lines(r.out);
    kvent kv[32];
    size_t nk = parse_kv(&ls, kv, 32);

    const char *raw_s = kv_get(kv, nk, "RAW");
    bool has_raw_trigger = *raw_s != 0;

    lut batt_lut, usb_lut;
    bool have_batt = false, have_usb = false;
    double batt_temp = 0, usb_temp = 0;

    const char *adc_s = kv_get(kv, nk, "ADC");
    const char *la = kv_get(kv, nk, "LUT_ADC"), *ld = kv_get(kv, nk, "LUT_DATA");
    double adc_now;
    if (*adc_s && *la && *ld && parse_double(adc_s, &adc_now) && make_lut(la, ld, &batt_lut)) {
        double t = interpolate_adc_lut(adc_now, &batt_lut);
        if (t >= -20.0 && t <= 85.0 && (!has_ref || fabs(t - ref) <= 10.0)) {
            have_batt = true;
            batt_temp = t;
        }
    }

    const char *usb_iio_path = kv_get(kv, nk, "USB_IIO_PATH");
    const char *uiio = kv_get(kv, nk, "UIIO");
    const char *ua = kv_get(kv, nk, "ULUT_ADC"), *ud = kv_get(kv, nk, "ULUT_DATA");
    double u_now;
    if (*usb_iio_path && *uiio && *ua && *ud && parse_double(uiio, &u_now) && make_lut(ua, ud, &usb_lut)) {
        double t = interpolate_adc_lut(u_now, &usb_lut);
        if (t >= -20.0 && t <= 85.0) {
            have_usb = true;
            usb_temp = t;
        }
    }

    const char *usb_aux_path = have_usb ? usb_iio_path : (*kv_get(kv, nk, "USYS") ? usb_sys_path : NULL);

    // build both in slots, then order them depending on which one the person wants first
    sensor batt_s_store, usb_s_store;
    sensor *batt_s = NULL, *usb_s = NULL;
    sensor_list tmp = {NULL, 0, 0};

    if (have_batt) {
        batt_s = sensor_list_add(&tmp);
        batt_s->mode = mode_sysfs_lut;
        copy_str(batt_s->path, sizeof batt_s->path, batt_adc_path);
        if (has_raw_trigger)
            copy_str(batt_s->trigger_path, sizeof batt_s->trigger_path, batt_raw_path);
        if (usb_aux_path)
            copy_str(batt_s->aux_path, sizeof batt_s->aux_path, usb_aux_path);
        if (have_usb) {
            batt_s->has_aux_table = true;
            batt_s->aux_table = usb_lut;
        }
        copy_str(batt_s->aux_label, sizeof batt_s->aux_label, "usb");
        batt_s->has_table = true;
        batt_s->table = batt_lut;
        batt_s->use_root = root != NULL;
        batt_s->has_temp = true;
        batt_s->temp = batt_temp;
        snprintf(batt_s->label, sizeof batt_s->label, "batt_temp_adc (live 0.001" deg "c dt-lut%s)", rtag);
        batt_s_store = *batt_s;
        batt_s = &batt_s_store;
    }
    if (have_usb) {
        sensor *u = sensor_list_add(&tmp);
        u->mode = mode_sysfs_lut;
        copy_str(u->path, sizeof u->path, usb_iio_path);
        if (have_batt) {
            copy_str(u->aux_path, sizeof u->aux_path, batt_adc_path);
            u->has_aux_table = true;
            u->aux_table = batt_lut;
            if (has_raw_trigger)
                copy_str(u->aux_trigger_path, sizeof u->aux_trigger_path, batt_raw_path);
        }
        copy_str(u->aux_label, sizeof u->aux_label, "batt");
        u->has_table = true;
        u->table = usb_lut;
        u->use_root = root != NULL;
        u->has_temp = true;
        u->temp = usb_temp;
        snprintf(u->label, sizeof u->label, "usb_thm_iio (live 0.001" deg "c bottom-pcb dt-lut%s)", rtag);
        usb_s_store = *u;
        usb_s = &usb_s_store;
    }
    sensor_list_free(&tmp);

    sensor *first = prefer_usb ? usb_s : batt_s;
    sensor *second = prefer_usb ? batt_s : usb_s;
    if (first)
        *sensor_list_add(out) = *first;
    if (second)
        *sensor_list_add(out) = *second;

    double raw_v;
    if (has_raw_trigger && parse_double(raw_s, &raw_v)) {
        double scale = infer_scale(raw_v, 10.0, has_ref, ref, true);
        double temp = raw_v / scale;
        if (temp >= -20.0 && temp <= 85.0 && fabs(temp) >= 0.05 && (!has_ref || fabs(temp - ref) <= 10.0)) {
            sensor *s = sensor_list_add(out);
            s->mode = mode_sysfs;
            copy_str(s->path, sizeof s->path, batt_raw_path);
            if (usb_aux_path)
                copy_str(s->aux_path, sizeof s->aux_path, usb_aux_path);
            if (have_usb) {
                s->has_aux_table = true;
                s->aux_table = usb_lut;
            }
            copy_str(s->aux_label, sizeof s->aux_label, "usb");
            s->scale = scale;
            s->use_root = root != NULL;
            s->has_temp = true;
            s->temp = temp;
            snprintf(s->label, sizeof s->label, "power_supply/batt_temp_raw (live %s%s)", scale_resolution_label(scale, false, 0), rtag);
        }
    }
}

static void zone_to_sensor(const tzone *z, const root_info *root, const char *suffix, sensor *s)
{
    char rtag[40], extra[40] = "", type_l[64];
    root_tag(root, rtag, sizeof rtag);
    if (suffix && *suffix)
        snprintf(extra, sizeof extra, ", %s", suffix);
    copy_str(type_l, sizeof type_l, z->type);
    lower_inplace(type_l);
    memset(s, 0, sizeof *s);
    s->mode = mode_sysfs;
    snprintf(s->path, sizeof s->path, "/sys/class/thermal/thermal_zone%d/temp", z->zone);
    s->scale = z->scale;
    s->use_root = root != NULL;
    s->has_temp = true;
    s->temp = z->temp;
    s->zone = z->zone;
    snprintf(s->label, sizeof s->label, "thermal_zone%d (%s, %s%s%s)", z->zone, type_l, scale_resolution_label(z->scale, true, z->raw), rtag, extra);
}

static int cmp_zone(const void *x, const void *y)
{
    return ((const tzone *)x)->zone - ((const tzone *)y)->zone;
}

static zone_list probe_all_thermal_zones(const char *serial, const root_info *root, bool has_ref, double ref)
{
    const char *scan_cmd =
        "set -- /sys/class/thermal/thermal_zone*; "
        "if [ -e \"$1\" ]; then "
        "for z in \"$@\"; do "
        "v=$(cat \"$z/temp\" 2>/dev/null); "
        "if [ -n \"$v\" ]; then "
        "t=$(cat \"$z/type\" 2>/dev/null); "
        "n=${z##*thermal_zone}; "
        "echo \"$n|${t:-unknown}|$v\"; "
        "fi; "
        "done; "
        "else "
        "i=0; while [ $i -lt 200 ]; do "
        "z=\"/sys/class/thermal/thermal_zone$i\"; "
        "v=$(cat \"$z/temp\" 2>/dev/null); "
        "if [ -n \"$v\" ]; then "
        "t=$(cat \"$z/type\" 2>/dev/null); "
        "echo \"$i|${t:-unknown}|$v\"; "
        "fi; "
        "i=$((i + 1)); "
        "done; "
        "fi";
    zone_list zl = {NULL, 0};
    autorr r = adb_shell(serial, scan_cmd, root, 8.0);
    if (r.code == 0 && *r.out) {
        autolines ls = split_lines(r.out);
        size_t cap = 64;
        zl.v = xmalloc(cap * sizeof *zl.v);
        for (size_t i = 0; i < ls.n; i++) {
            char *bar = strchr(ls.v[i], '|');
            if (!bar)
                continue;
            *bar = 0;
            char *rest = bar + 1;
            char *last = strrchr(rest, '|');
            if (!last)
                continue;
            *last = 0;
            char *raw_s = last + 1;
            char zs[32];
            copy_str(zs, sizeof zs, ls.v[i]);
            trim_inplace(zs);
            trim_inplace(raw_s);
            if (!*zs || (*zs == '-' ? !is_digits(zs + 1) : !is_digits(zs)))
                continue;
            double raw;
            if (!parse_double(raw_s, &raw))
                continue;
            trim_inplace(rest);
            double scale = infer_scale(raw, 1000.0, has_ref, ref, false);
            double temp = raw / scale;
            if (temp < -20.0 || temp > 85.0)
                continue;
            if (zl.n == cap) {
                cap *= 2;
                zl.v = xrealloc(zl.v, cap * sizeof *zl.v);
            }
            tzone *z = &zl.v[zl.n++];
            z->zone = atoi(zs);
            copy_str(z->type, sizeof z->type, rest);
            z->raw = raw;
            z->scale = scale;
            z->temp = temp;
        }
        qsort(zl.v, zl.n, sizeof *zl.v, cmp_zone);
    }
    return zl;
}

typedef struct {
    int prio, high_res, zone;
    double diff;
    tzone z;
} scored;

static int cmp_scored(const void *x, const void *y)
{
    const scored *a = x, *b = y;
    if (a->prio != b->prio)
        return a->prio - b->prio;
    if (a->high_res != b->high_res)
        return a->high_res - b->high_res;
    if (a->diff != b->diff)
        return a->diff < b->diff ? -1 : 1;
    return a->zone - b->zone;
}

static void collect_sensor_candidates(const char *serial, const root_info *root, bool prefer_usb, sensor_list *cands, zone_list *zones, bool *has_ref, double *ref)
{
    battery_snap snap = get_battery_snapshot(serial);
    *has_ref = snap.has_temp;
    *ref = snap.temp;
    *zones = probe_all_thermal_zones(serial, root, *has_ref, *ref);

    probe_samsung_live_sensors(serial, root, *has_ref, *ref, prefer_usb, cands);

    static const char *exact[] = {"battery", "batt", "bat", "bms", "battery_therm", "batt_therm", "battery-therm", "batt-therm", "sec-battery", "main-battery"};
    static const char *bad[] = {"subbat", "sub_bat", "sub-bat", "chg", "charger", "usb", "wls", "wireless", "vbat", "ic", "quiet", "skin", "virtual", "dummy"};

    scored *sc = xmalloc((zones->n + 1) * sizeof *sc);
    size_t ns = 0;
    for (size_t i = 0; i < zones->n; i++) {
        const tzone *z = &zones->v[i];
        if (fabs(z->temp) < 0.05)
            continue;
        char low[64];
        copy_str(low, sizeof low, z->type);
        lower_inplace(low);
        bool skip = false;
        for (size_t k = 0; k < sizeof bad / sizeof *bad; k++)
            if (strstr(low, bad[k]))
                skip = true;
        if (skip)
            continue;
        double diff = *has_ref ? fabs(z->temp - *ref) : 0.0;
        if (*has_ref && diff > 10.0)
            continue;
        int high_res = strcmp(scale_resolution_label(z->scale, true, z->raw), "0.01" deg "c") == 0 ? 0 : 1;
        int prio = -1;
        for (size_t k = 0; k < sizeof exact / sizeof *exact; k++)
            if (!strcmp(low, exact[k]))
                prio = 0;
        if (prio < 0 && (strstr(low, "batt") || strstr(low, "bms") || !strcmp(low, "bat")))
            prio = 1;
        if (prio < 0)
            continue;
        sc[ns].prio = prio;
        sc[ns].high_res = high_res;
        sc[ns].diff = diff;
        sc[ns].zone = z->zone;
        sc[ns].z = *z;
        ns++;
    }
    qsort(sc, ns, sizeof *sc, cmp_scored);
    for (size_t i = 0; i < ns; i++)
        zone_to_sensor(&sc[i].z, root, "", sensor_list_add(cands));
    free(sc);

    autorr pr = adb_shell(serial, "cat \"/sys/class/power_supply/battery/temp\" 2>/dev/null", root, 3.0);
    double raw;
    if (pr.code == 0 && *pr.out) {
        autolines pl = split_lines(pr.out);
        char first[64];
        copy_str(first, sizeof first, pl.n ? pl.v[0] : "");
        trim_inplace(first);
        if (parse_double(first, &raw)) {
            double scale = infer_scale(raw, 10.0, *has_ref, *ref, true);
            double temp = raw / scale;
            if (temp >= -20.0 && temp <= 85.0 && fabs(temp) >= 0.05) {
                char rtag[40];
                root_tag(root, rtag, sizeof rtag);
                sensor *s = sensor_list_add(cands);
                s->mode = mode_sysfs;
                copy_str(s->path, sizeof s->path, "/sys/class/power_supply/battery/temp");
                s->scale = scale;
                s->use_root = root != NULL;
                s->has_temp = true;
                s->temp = temp;
                snprintf(s->label, sizeof s->label, "power_supply/battery (%s%s)", scale_resolution_label(scale, true, raw), rtag);
            }
        }
    }

    {
        autorr ts = adb_run(serial, 4.0, "shell", "dumpsys thermalservice", NULL);
        double tv;
        char tname[64];
        if (ts.code == 0 && *ts.out && parse_thermalservice_temp(ts.out, NULL, *has_ref, *ref, &tv, tname, sizeof tname)) {
            sensor *s = sensor_list_add(cands);
            s->mode = mode_thermalservice;
            s->use_root = false;
            copy_str(s->hal_name, sizeof s->hal_name, tname);
            s->has_temp = true;
            s->temp = tv;
            char nl[64];
            copy_str(nl, sizeof nl, tname);
            lower_inplace(nl);
            snprintf(s->label, sizeof s->label, "dumpsys thermalservice (%s, live hal)", nl);
        }
    }

    sensor *d = sensor_list_add(cands);
    d->mode = mode_dumpsys;
    d->scale = 10.0;
    d->has_temp = *has_ref;
    d->temp = *has_ref ? *ref : 0.0;
    copy_str(d->label, sizeof d->label, "dumpsys battery (cached 0.1" deg "c)");
}

static void fmt_temp(char *out, size_t cap, bool has, double t, bool wide)
{
    if (has)
        snprintf(out, cap, "%6.2f" deg "c", t);
    else
        snprintf(out, cap, wide ? "    n/a" : "   n/a ");
}

static void fmt_ref(char *out, size_t cap, bool has, double ref)
{
    if (has)
        snprintf(out, cap, "%.1f" deg "c", ref);
    else
        snprintf(out, cap, "n/a");
}

void dump_all_sensors(const char *serial, const root_info *root, bool prefer_usb)
{
    sensor_list cands = {NULL, 0, 0};
    zone_list zones;
    bool has_ref;
    double ref;
    collect_sensor_candidates(serial, root, prefer_usb, &cands, &zones, &has_ref, &ref);

    ui_title("sensor scan");
    ui_kv("device", "%s", serial);
    ui_kv("access", "%s", root ? root->label : "non-root (shell)");
    if (has_ref)
        ui_kv("reference", "%.1f" deg "c (dumpsys battery)", ref);

    ui_line("\n  recommended battery / bottom-pcb sensors:");
    for (size_t i = 0; i < cands.n; i++) {
        char t[32];
        fmt_temp(t, sizeof t, cands.v[i].has_temp, cands.v[i].temp, true);
        sbuf row, lab;
        sb_init(&row);
        sb_init(&lab);
        ui_pad_right(&lab, cands.v[i].label, 56);
        sb_printf(&row, "    [%zu] %s | %s", i + 1, lab.p, t);
        ui_line("%s", row.p);
        sb_free(&row);
        sb_free(&lab);
    }

    if (zones.n) {
        ui_line("\n  all readable thermal zones (%zu total):", zones.n);
        for (size_t i = 0; i < zones.n; i++) {
            const tzone *z = &zones.v[i];
            char low[64], flags[48] = "";
            copy_str(low, sizeof low, z->type);
            lower_inplace(low);
            bool b = strstr(low, "batt") || !strcmp(low, "bat") || strstr(low, "bms");
            bool near = has_ref && fabs(z->temp - ref) <= 2.5 && fabs(z->temp) >= 0.05;
            if (b || near)
                snprintf(flags, sizeof flags, "  <-- %s%s%s", b ? "batt" : "", b && near ? ", " : "", near ? "near ref" : "");
            sbuf name;
            sb_init(&name);
            ui_pad_right(&name, low, 26);
            ui_line("    thermal_zone%-3d | %s | %6.2f" deg "c (raw=%g)%s", z->zone, name.p, z->temp, z->raw, flags);
            sb_free(&name);
        }
    } else {
        ui_line("\n  thermal_zone sysfs: none readable (selinux blocked, enable root for shell in kernelsu)");
    }
    ui_line("%s", "");
    sensor_list_free(&cands);
    zone_list_free(&zones);
}

static const tzone *find_zone(const zone_list *zones, long znum)
{
    for (size_t i = 0; i < zones->n; i++)
        if (zones->v[i].zone == znum)
            return &zones->v[i];
    return NULL;
}

static void interactive_sensor_picker(sensor_list *cands, zone_list *zones, bool has_ref, double ref, const root_info *root, sensor *out)
{
    bool showing_all = false;
    char refs[32];
    fmt_ref(refs, sizeof refs, has_ref, ref);

    for (;;) {
        char prompt[160];
        if (!showing_all) {
            ui_info("thermal sensor options (ref: %s):", refs);
            for (size_t i = 0; i < cands->n; i++) {
                char t[32];
                fmt_temp(t, sizeof t, cands->v[i].has_temp, cands->v[i].temp, false);
                sbuf lab;
                sb_init(&lab);
                ui_pad_right(&lab, cands->v[i].label, 56);
                ui_line("  [%zu] %s | %s", i + 1, lab.p, t);
                sb_free(&lab);
            }
            char extra[48] = "";
            if (zones->n)
                snprintf(extra, sizeof extra, " / a=all %zu zones", zones->n);
            snprintf(prompt, sizeof prompt, "\nwhich thermal sensor? [enter=1 / 1-%zu%s / z<num>]: ", cands->n, extra);
        } else {
            ui_info("all %zu readable thermal zones (ref: %s):", zones->n, refs);
            for (size_t i = 0; i < zones->n; i++) {
                const tzone *z = &zones->v[i];
                char low[64];
                copy_str(low, sizeof low, z->type);
                lower_inplace(low);
                bool near = has_ref && fabs(z->temp - ref) <= 2.5 && fabs(z->temp) >= 0.05;
                sbuf name;
                sb_init(&name);
                ui_pad_right(&name, low, 26);
                ui_line("  z%-3d | %s | %6.2f" deg "c%s", z->zone, name.p, z->temp, near ? " *" : "");
                sb_free(&name);
            }
            snprintf(prompt, sizeof prompt, "\ntype zone number (e.g. 56 or z56), or 'b' to go back: ");
        }

        char ans[64];
        if (!ui_read_line(prompt, ans, sizeof ans)) {
            *out = cands->v[0];
            return;
        }
        trim_inplace(ans);
        lower_inplace(ans);

        if (!showing_all) {
            if (!*ans) {
                *out = cands->v[0];
                return;
            }
            if (!strcmp(ans, "a") && zones->n) {
                showing_all = true;
                continue;
            }
            if (is_digits(ans)) {
                long pick = strtol(ans, NULL, 10);
                if (pick >= 1 && (size_t)pick <= cands->n) {
                    *out = cands->v[pick - 1];
                    return;
                }
                ui_warn("pick a number between 1 and %zu.", cands->n);
                continue;
            }
            if (ans[0] == 'z' && is_digits(ans + 1)) {
                long znum = strtol(ans + 1, NULL, 10);
                const tzone *z = find_zone(zones, znum);
                if (z) {
                    zone_to_sensor(z, root, "picked", out);
                    return;
                }
                ui_warn("thermal_zone%ld isn't readable on this phone.", znum);
                continue;
            }
            ui_warn("type a number, 'a' for all thermal zones, or z<num> (like z56).");
        } else {
            if (!strcmp(ans, "b") || !strcmp(ans, "back") || !*ans) {
                showing_all = false;
                continue;
            }
            const char *cleaned = ans[0] == 'z' ? ans + 1 : ans;
            if (is_digits(cleaned)) {
                long znum = strtol(cleaned, NULL, 10);
                const tzone *z = find_zone(zones, znum);
                if (z) {
                    zone_to_sensor(z, root, "picked", out);
                    return;
                }
                ui_warn("thermal_zone%ld isn't in the readable list.", znum);
                continue;
            }
            ui_warn("type a zone number (like 56 or z56), or 'b' to go back.");
        }
    }
}

void discover_sensor(const char *serial, const root_info *root, bool has_zone, int zone, bool interactive, bool prefer_usb, sensor *out)
{
    if (has_zone) {
        battery_snap snap = get_battery_snapshot(serial);
        autofree char *cmd = xfmt("v=$(cat \"/sys/class/thermal/thermal_zone%d/temp\" 2>/dev/null); t=$(cat \"/sys/class/thermal/thermal_zone%d/type\" 2>/dev/null); echo \"$v|${t:-unknown}\"", zone, zone);
        autorr r = adb_shell(serial, cmd, root, 3.0);
        char *bar = strchr(r.out, '|');
        if (r.code == 0 && bar) {
            *bar = 0;
            double raw;
            char vs[64];
            copy_str(vs, sizeof vs, r.out);
            trim_inplace(vs);
            if (parse_double(vs, &raw)) {
                double scale = infer_scale(raw, 1000.0, snap.has_temp, snap.temp, false);
                double temp = raw / scale;
                if (temp >= -20.0 && temp <= 85.0) {
                    tzone z;
                    z.zone = zone;
                    copy_str(z.type, sizeof z.type, bar + 1);
                    trim_inplace(z.type);
                    z.raw = raw;
                    z.scale = scale;
                    z.temp = temp;
                    zone_to_sensor(&z, root, "forced", out);
                    return;
                }
            }
        }
        ui_warn("couldn't read thermal_zone%d, scanning all thermals instead...", zone);
    }

    if (!interactive) {
        battery_snap snap = get_battery_snapshot(serial);
        for (int attempt = 0; attempt < 2; attempt++) {
            sensor_list live = {NULL, 0, 0};
            probe_samsung_live_sensors(serial, root, snap.has_temp, snap.temp, prefer_usb, &live);
            if (live.n) {
                *out = live.v[0];
                sensor_list_free(&live);
                return;
            }
            sensor_list_free(&live);
            if (attempt == 0 && root)
                sleep_sec(0.35);
        }
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        sensor_list cands = {NULL, 0, 0};
        zone_list zones;
        bool has_ref;
        double ref;
        collect_sensor_candidates(serial, root, prefer_usb, &cands, &zones, &has_ref, &ref);
        if (interactive && isatty(STDIN_FILENO)) {
            interactive_sensor_picker(&cands, &zones, has_ref, ref, root, out);
            sensor_list_free(&cands);
            zone_list_free(&zones);
            return;
        }
        bool done = cands.v[0].mode != mode_dumpsys || !root || attempt == 1;
        *out = cands.v[0];
        sensor_list_free(&cands);
        zone_list_free(&zones);
        if (done)
            return;
        sleep_sec(0.45);
        is_phone_responsive(serial, 1);
    }
}
