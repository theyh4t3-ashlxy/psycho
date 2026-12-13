#include "adb.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "ui.h"
#include "util.h"

run_result adb_run(const char *serial, double timeout, ...)
{
    char *argv[32];
    size_t n = 0;
    argv[n++] = "adb";
    if (serial && *serial) {
        argv[n++] = "-s";
        argv[n++] = (char *)serial;
    }
    va_list ap;
    va_start(ap, timeout);
    const char *a;
    while ((a = va_arg(ap, const char *)) != NULL && n < 30)
        argv[n++] = (char *)a;
    va_end(ap);
    argv[n] = NULL;
    return proc_run(argv, timeout);
}

char *wrap_root_cmd(const char *cmd, const root_info *root)
{
    if (!root || root->mode == root_direct)
        return xstrdup(cmd);
    sbuf b;
    sb_init(&b);
    shell_quote(&b, root->bin);
    if (root->mode == root_su_c)
        sb_put(&b, " -c ");
    else
        sb_put(&b, " 0 sh -c ");
    shell_quote(&b, cmd);
    return sb_free_take(&b);
}

run_result adb_shell(const char *serial, const char *cmd, const root_info *root, double timeout)
{
    autofree char *wrapped = wrap_root_cmd(cmd, root);
    return adb_run(serial, timeout, "shell", wrapped, NULL);
}

static void identify_root_manager(const char *serial, const root_info *info, char *out, size_t cap)
{
    const char *detect =
        "if [ -d /data/adb/ksu ] || command -v ksud >/dev/null 2>&1; then echo kernelsu; "
        "elif [ -d /data/adb/ap ]; then echo apatch; "
        "elif command -v magisk >/dev/null 2>&1 || [ -d /data/adb/magisk ]; then echo magisk; "
        "else echo root; fi";
    autorr r = adb_shell(serial, detect, info, 3.0);
    copy_str(out, cap, "root");
    if (r.code == 0 && *r.out) {
        autolines ls = split_lines(r.out);
        if (ls.n) {
            char mgr[48];
            copy_str(mgr, sizeof mgr, ls.v[ls.n - 1]);
            trim_inplace(mgr);
            lower_inplace(mgr);
            if (!strcmp(mgr, "kernelsu") || !strcmp(mgr, "apatch") || !strcmp(mgr, "magisk") || !strcmp(mgr, "root"))
                copy_str(out, cap, mgr);
        }
    }
}

// true when the last non empty line of out is "0"
static bool last_line_is_zero(const char *out)
{
    autolines ls = split_lines(out);
    for (size_t i = ls.n; i-- > 0;) {
        char tmp[64];
        copy_str(tmp, sizeof tmp, ls.v[i]);
        trim_inplace(tmp);
        if (*tmp)
            return strcmp(tmp, "0") == 0;
    }
    return false;
}

bool adb_detect_root(const char *serial, const char *custom_su, bool disabled, root_info *out, char *hint, size_t hint_cap)
{
    if (hint_cap)
        hint[0] = 0;
    if (disabled)
        return false;

    {
        autorr r = adb_run(serial, 3.0, "shell", "id -u", NULL);
        if (r.code == 0 && !strcmp(r.out, "0")) {
            out->mode = root_direct;
            out->bin[0] = 0;
            copy_str(out->manager, sizeof out->manager, "adbd");
            copy_str(out->label, sizeof out->label, "root (adbd uid 0)");
            return true;
        }
    }

    char *cands[24];
    size_t nc = 0;
    char *owned[24];
    size_t no = 0;
    if (custom_su) {
        cands[nc++] = (char *)custom_su;
    } else {
        cands[nc++] = "su";
        const char *probe =
            "command -v su 2>/dev/null; "
            "for p in /system/bin/su /data/adb/ksu/bin/su /data/adb/ap/bin/su "
            "/data/local/tmp/su /sbin/su /system/xbin/su /vendor/bin/su /debug_ramdisk/su; do "
            "[ -e \"$p\" ] && echo \"$p\"; "
            "done";
        autorr r = adb_run(serial, 3.5, "shell", probe, NULL);
        if (r.code == 0 && *r.out) {
            autolines ls = split_lines(r.out);
            for (size_t i = 0; i < ls.n && nc < 24; i++) {
                char *p = xstrdup(ls.v[i]);
                trim_inplace(p);
                bool dup = !*p;
                for (size_t j = 0; j < nc && !dup; j++)
                    dup = !strcmp(cands[j], p);
                if (dup) {
                    free(p);
                } else {
                    cands[nc++] = p;
                    owned[no++] = p;
                }
            }
        }
    }

    bool found = false;
    for (size_t i = 0; i < nc && !found; i++) {
        sbuf q;
        sb_init(&q);
        shell_quote(&q, cands[i]);
        for (int m = 0; m < 2 && !found; m++) {
            autofree char *test = xfmt(m == 0 ? "%s -c 'id -u'" : "%s 0 sh -c 'id -u'", q.p);
            autorr r = adb_run(serial, 3.5, "shell", test, NULL);
            if (r.code == 0 && last_line_is_zero(r.out)) {
                out->mode = m == 0 ? root_su_c : root_su_0;
                copy_str(out->bin, sizeof out->bin, cands[i]);
                identify_root_manager(serial, out, out->manager, sizeof out->manager);
                snprintf(out->label, sizeof out->label, "%s%s (via %s)", strcmp(out->manager, "root") ? out->manager : "", strcmp(out->manager, "root") ? " root" : "root", cands[i]);
                found = true;
                break;
            }
            autofree char *combined = xfmt("%s %s", r.out, r.err);
            if (contains_ci(combined, "denied") || contains_ci(combined, "not allowed"))
                snprintf(hint, hint_cap, "%s found but permission denied (grant superuser to shell in kernelsu)", cands[i]);
        }
        sb_free(&q);
    }
    for (size_t i = 0; i < no; i++)
        free(owned[i]);
    if (found && hint_cap)
        hint[0] = 0;
    return found;
}

size_t parse_adb_devices_output(const char *out, adb_dev *devs, size_t max)
{
    size_t n = 0;
    bool started = false;
    autolines ls = split_lines(out);
    for (size_t i = 0; i < ls.n; i++) {
        char line[512];
        copy_str(line, sizeof line, ls.v[i]);
        trim_inplace(line);
        if (!*line)
            continue;
        if (!started) {
            if (strncasecmp(line, "list of devices attached", 24) == 0)
                started = true;
            continue;
        }
        if (line[0] == '*')
            continue;
        char a[serial_max], b[32];
        if (sscanf(line, "%127s %31s", a, b) == 2 && n < max) {
            copy_str(devs[n].serial, serial_max, a);
            copy_str(devs[n].state, sizeof devs[n].state, b);
            n++;
        }
    }
    return n;
}

size_t adb_list_devices(adb_dev *devs, size_t max)
{
    autorr r = adb_run(NULL, 4.0, "devices", "-l", NULL);
    if (r.code != 0)
        return 0;
    return parse_adb_devices_output(r.out, devs, max);
}

bool split_host_port(const char *text, int default_port, char *ip, size_t ip_cap, int *port)
{
    char t[256];
    copy_str(t, sizeof t, text);
    trim_inplace(t);
    if (!*t)
        return false;

    char host[200];
    const char *port_s = NULL;
    if (t[0] == '[') {
        char *rb = strchr(t, ']');
        if (!rb || rb == t + 1)
            return false;
        *rb = 0;
        copy_str(host, sizeof host, t + 1);
        if (rb[1] == ':') {
            port_s = rb + 2;
            if (!*port_s)
                return false;
        } else if (rb[1] != 0) {
            return false;
        }
    } else {
        size_t colons = 0;
        for (char *p = t; *p; p++)
            colons += *p == ':';
        if (colons == 1) {
            char *c = strchr(t, ':');
            *c = 0;
            copy_str(host, sizeof host, t);
            port_s = c + 1;
        } else {
            copy_str(host, sizeof host, t);
        }
    }

    unsigned char buf[16];
    char norm[64];
    if (inet_pton(AF_INET, host, buf) == 1)
        inet_ntop(AF_INET, buf, norm, sizeof norm);
    else if (inet_pton(AF_INET6, host, buf) == 1)
        inet_ntop(AF_INET6, buf, norm, sizeof norm);
    else
        return false;

    if (!port_s) {
        copy_str(ip, ip_cap, norm);
        *port = default_port;
        return true;
    }
    if (!is_digits(port_s) || strlen(port_s) > 6)
        return false;
    int p = atoi(port_s);
    if (p < 1 || p > 65535)
        return false;
    copy_str(ip, ip_cap, norm);
    *port = p;
    return true;
}

void format_tcp_target(char *out, size_t cap, const char *ip, int port)
{
    if (strchr(ip, ':'))
        snprintf(out, cap, "[%s]:%d", ip, port);
    else
        snprintf(out, cap, "%s:%d", ip, port);
}

bool is_tcp_serial(const char *serial)
{
    if (!serial || !*serial)
        return false;
    char ip[64];
    int port = 0;
    return split_host_port(serial, 0, ip, sizeof ip, &port) && port != 0;
}

bool is_wireless_serial(const char *serial)
{
    return serial && *serial && (is_tcp_serial(serial) || strstr(serial, "._adb-tls-connect._tcp"));
}

bool is_phone_responsive(const char *serial, int tries)
{
    for (int attempt = 0; attempt < tries; attempt++) {
        autorr r = adb_run(serial, 3.0, "shell", "echo", "ok", NULL);
        if (r.code == 0 && !strcmp(r.out, "ok"))
            return true;
        if (attempt < tries - 1)
            sleep_sec(0.35);
    }
    return false;
}

bool get_hw_serial(const char *serial, char *out, size_t cap)
{
    autorr r = adb_run(serial, 3.0, "shell", "getprop", "ro.serialno", NULL);
    if (r.code == 0 && *r.out) {
        copy_str(out, cap, r.out);
        return true;
    }
    return false;
}

typedef struct {
    char key[16];
    char val[160];
} kvp;

static const char *kvp_get(const kvp *kv, size_t n, const char *key)
{
    for (size_t i = 0; i < n; i++)
        if (!strcmp(kv[i].key, key))
            return kv[i].val;
    return "";
}

void probe_device_info(const char *serial, device_info *info)
{
    const char *probe =
        "echo \"HW=$(getprop ro.serialno)\"; "
        "echo \"DEV=$(settings get global device_name 2>/dev/null)\"; "
        "echo \"MKT=$(getprop ro.product.marketname)\"; "
        "echo \"MAN=$(getprop ro.product.manufacturer)\"; "
        "echo \"MOD=$(getprop ro.product.model)\"; "
        "echo \"REL=$(getprop ro.build.version.release)\"; "
        "BAT=$(cat /sys/class/power_supply/battery/capacity 2>/dev/null); "
        "[ -z \"$BAT\" ] && BAT=$(dumpsys battery 2>/dev/null | sed -n \"s/^[[:space:]]*level:[[:space:]]*\\([0-9][0-9]*\\).*/\\1/p\" | head -n 1); "
        "echo \"BAT=$BAT\"";
    autorr r = adb_run(serial, 3.5, "shell", probe, NULL);
    kvp kv[16];
    size_t nk = 0;
    if (r.code == 0 && *r.out) {
        autolines ls = split_lines(r.out);
        for (size_t i = 0; i < ls.n && nk < 16; i++) {
            char *eq = strchr(ls.v[i], '=');
            if (!eq)
                continue;
            *eq = 0;
            char v[160];
            copy_str(v, sizeof v, eq + 1);
            trim_inplace(v);
            char *k = ls.v[i];
            trim_inplace(k);
            char vl[160];
            copy_str(vl, sizeof vl, v);
            lower_inplace(vl);
            if (*v && strcmp(vl, "null")) {
                copy_str(kv[nk].key, sizeof kv[nk].key, k);
                copy_str(kv[nk].val, sizeof kv[nk].val, v);
                nk++;
            }
        }
    }

    char model[160], manuf[160], mod_raw[160];
    const char *mkt = kvp_get(kv, nk, "MKT");
    const char *mod = kvp_get(kv, nk, "MOD");
    copy_str(model, sizeof model, *mkt ? mkt : (*mod ? mod : "android device"));
    copy_str(manuf, sizeof manuf, kvp_get(kv, nk, "MAN"));
    copy_str(mod_raw, sizeof mod_raw, mod);
    lower_inplace(mod_raw);

    char model_l[160], manuf_l[160];
    copy_str(model_l, sizeof model_l, model);
    lower_inplace(model_l);
    copy_str(manuf_l, sizeof manuf_l, manuf);
    lower_inplace(manuf_l);
    char full_model[330];
    if (*manuf && !starts_with(model_l, manuf_l))
        snprintf(full_model, sizeof full_model, "%s %s", manuf_l, model_l);
    else
        copy_str(full_model, sizeof full_model, model_l);

    char label[256];
    char dev_l[160];
    copy_str(dev_l, sizeof dev_l, kvp_get(kv, nk, "DEV"));
    lower_inplace(dev_l);
    if (*dev_l && strcmp(dev_l, full_model) && strcmp(dev_l, mod_raw))
        snprintf(label, sizeof label, "%.100s (%.140s)", dev_l, full_model);
    else
        copy_str(label, sizeof label, full_model);

    const char *bat = kvp_get(kv, nk, "BAT");
    info->has_battery = is_digits(bat);
    info->battery_pct = info->has_battery ? atoi(bat) : 0;
    const char *rel = kvp_get(kv, nk, "REL");
    char tail[96] = "";
    if (*rel && info->has_battery)
        snprintf(tail, sizeof tail, ", android %.60s, %d%%", rel, info->battery_pct);
    else if (*rel)
        snprintf(tail, sizeof tail, ", android %.60s", rel);
    else if (info->has_battery)
        snprintf(tail, sizeof tail, ", %d%%", info->battery_pct);
    snprintf(info->label, sizeof info->label, "%.160s%s", label, tail);
    const char *hw = kvp_get(kv, nk, "HW");
    copy_str(info->hw_serial, sizeof info->hw_serial, *hw ? hw : (serial ? serial : ""));
}

typedef struct {
    int prio;
    char iface[64];
    char ip[48];
} wifi_ip;

static int cmp_wifi(const void *x, const void *y)
{
    const wifi_ip *a = x, *b = y;
    if (a->prio != b->prio)
        return a->prio - b->prio;
    int c = strcmp(a->iface, b->iface);
    return c ? c : strcmp(a->ip, b->ip);
}

static size_t get_wifi_ips(const char *serial, wifi_ip *res, size_t max)
{
    autorr r = adb_run(serial, 4.0, "shell", "ip", "-4", "-o", "addr", "show", NULL);
    if (r.code != 0 || !*r.out)
        return 0;
    static const char *ignored[] = {"lo", "tun", "rmnet", "ccmni", "dummy", "v4-", "sit", "p2p"};
    static const char *wifi_names[] = {"wlan", "wifi", "swlan"};
    size_t n = 0;
    autolines ls = split_lines(r.out);
    for (size_t i = 0; i < ls.n && n < max; i++) {
        char line[512];
        copy_str(line, sizeof line, ls.v[i]);
        trim_inplace(line);
        char iface[64], ip[48];
        int used = 0;
        if (sscanf(line, "%*d: %63s inet %47[0-9.]/%n", iface, ip, &used) != 2 || used == 0)
            continue;
        bool skip = starts_with(ip, "127.");
        for (size_t k = 0; k < sizeof ignored / sizeof *ignored; k++)
            if (starts_with(iface, ignored[k]))
                skip = true;
        if (skip)
            continue;
        int prio = 1;
        for (size_t k = 0; k < sizeof wifi_names / sizeof *wifi_names; k++)
            if (starts_with(iface, wifi_names[k]))
                prio = 0;
        res[n].prio = prio;
        copy_str(res[n].iface, sizeof res[n].iface, iface);
        copy_str(res[n].ip, sizeof res[n].ip, ip);
        n++;
    }
    qsort(res, n, sizeof *res, cmp_wifi);
    return n;
}

bool connect_tcp(const char *target, int retries)
{
    {
        autorr st = adb_run(target, 2.0, "get-state", NULL);
        if (st.code == 0 && !strcmp(st.out, "device") && is_phone_responsive(target, 1))
            return true;
    }
    {
        autorr d = adb_run(NULL, 3.0, "disconnect", target, NULL);
    }
    for (int attempt = 0; attempt < retries; attempt++) {
        autorr r = adb_run(NULL, 3.0, "connect", target, NULL);
        autofree char *combined = xfmt("%s %s", r.out, r.err);
        if (r.code == 0 && (contains_ci(combined, "connected to") || contains_ci(combined, "already connected"))) {
            autorr st = adb_run(target, 2.5, "get-state", NULL);
            if (st.code == 0 && !strcmp(st.out, "device"))
                return true;
        }
        if (attempt < retries - 1)
            sleep_sec(0.8);
    }
    return false;
}

static void tcpip_keep(tcpip_result *res, const char *serial)
{
    copy_str(res->serial, sizeof res->serial, serial);
    res->ip[0] = 0;
    res->wireless = is_wireless_serial(serial);
}

void setup_tcpip(const char *serial, const char *preferred_ip, tcpip_result *res)
{
    bool was_usb = !is_wireless_serial(serial);
    if (is_tcp_serial(serial)) {
        char ip[64];
        int port;
        split_host_port(serial, tcp_port, ip, sizeof ip, &port);
        if (port == tcp_port) {
            copy_str(res->serial, sizeof res->serial, serial);
            copy_str(res->ip, sizeof res->ip, ip);
            res->wireless = true;
            return;
        }
    }

    wifi_ip ips[16];
    size_t nips = 0;
    int target_port = tcp_port;
    bool manual = false;
    if (preferred_ip && *preferred_ip) {
        char p_ip[64];
        int p_port;
        if (split_host_port(preferred_ip, tcp_port, p_ip, sizeof p_ip, &p_port)) {
            copy_str(ips[0].iface, sizeof ips[0].iface, "manual");
            copy_str(ips[0].ip, sizeof ips[0].ip, p_ip);
            nips = 1;
            target_port = p_port;
            manual = true;
        }
    }
    if (!manual)
        nips = get_wifi_ips(serial, ips, 16);

    if (!nips) {
        ui_warn("couldn't find a wifi ip on the phone (wifi off?), staying on current connection.");
        tcpip_keep(res, serial);
        return;
    }

    adb_dev devs[32];
    size_t nd = adb_list_devices(devs, 32);
    for (size_t i = 0; i < nips; i++) {
        char target[serial_max];
        format_tcp_target(target, sizeof target, ips[i].ip, target_port);
        for (size_t d = 0; d < nd; d++) {
            if (!strcmp(devs[d].state, "device") && !strcmp(devs[d].serial, target)) {
                ui_info("wireless adb already active on %s", target);
                copy_str(res->serial, sizeof res->serial, target);
                copy_str(res->ip, sizeof res->ip, ips[i].ip);
                res->wireless = true;
                return;
            }
        }
    }

    ui_info("enabling adb over tcp/ip on port %d...", target_port);
    {
        char port_s[16];
        snprintf(port_s, sizeof port_s, "%d", target_port);
        autorr r = adb_run(serial, 6.0, "tcpip", port_s, NULL);
        if (r.code != 0) {
            autofree char *why = xstrdup(*r.err ? r.err : "unknown error");
            lower_inplace(why);
            ui_warn("failed to enable tcpip %d (%s), staying on current connection.", target_port, why);
            tcpip_keep(res, serial);
            return;
        }
    }

    sleep_sec(1.5);

    for (size_t i = 0; i < nips; i++) {
        char target[serial_max];
        format_tcp_target(target, sizeof target, ips[i].ip, target_port);
        ui_info("connecting to %s (%s)...", target, ips[i].iface);
        if (connect_tcp(target, 5)) {
            if (was_usb)
                ui_info("locked onto wireless adb (%s). unplug usb now so charging doesn't warm the battery.", target);
            else
                ui_info("switched to persistent wireless adb (%s).", target);
            copy_str(res->serial, sizeof res->serial, target);
            copy_str(res->ip, sizeof res->ip, ips[i].ip);
            res->wireless = true;
            return;
        }
    }

    ui_warn("couldn't reach port %d over wifi (different subnet, firewall, or ap isolation?).", target_port);
    ui_info("waiting for original connection to come back...");
    for (int i = 0; i < 10; i++) {
        autorr st = adb_run(serial, 2.0, "get-state", NULL);
        if (st.code == 0 && !strcmp(st.out, "device"))
            break;
        sleep_sec(0.5);
    }
    tcpip_keep(res, serial);
}

typedef struct {
    char serial[serial_max];
    char hw_serial[96];
    char label[256];
    char transport[256];
} choice;

typedef struct {
    char hw_serial[96];
    char label[256];
    char usb[serial_max];
    char tcp[serial_max];
} group;

static size_t build_device_choices(bool force_usb, choice *choices, size_t max, adb_dev *problems, size_t *nprob)
{
    adb_dev raw[32];
    size_t nraw = adb_list_devices(raw, 32);
    group groups[16];
    size_t ng = 0;
    *nprob = 0;

    for (size_t i = 0; i < nraw; i++) {
        if (strcmp(raw[i].state, "device")) {
            if (*nprob < 32)
                problems[(*nprob)++] = raw[i];
            continue;
        }
        device_info info;
        probe_device_info(raw[i].serial, &info);
        size_t gi = ng;
        for (size_t k = 0; k < ng; k++)
            if (!strcmp(groups[k].hw_serial, info.hw_serial))
                gi = k;
        if (gi == ng) {
            if (ng == 16)
                continue;
            copy_str(groups[ng].hw_serial, sizeof groups[ng].hw_serial, info.hw_serial);
            copy_str(groups[ng].label, sizeof groups[ng].label, info.label);
            groups[ng].usb[0] = groups[ng].tcp[0] = 0;
            ng++;
        }
        if (is_wireless_serial(raw[i].serial)) {
            if (!groups[gi].tcp[0] || is_tcp_serial(raw[i].serial))
                copy_str(groups[gi].tcp, serial_max, raw[i].serial);
        } else {
            copy_str(groups[gi].usb, serial_max, raw[i].serial);
        }
    }

    size_t nc = 0;
    for (size_t g = 0; g < ng && nc < max; g++) {
        choice *c = &choices[nc++];
        copy_str(c->hw_serial, sizeof c->hw_serial, groups[g].hw_serial);
        copy_str(c->label, sizeof c->label, groups[g].label);
        if (groups[g].tcp[0] && groups[g].usb[0]) {
            copy_str(c->serial, sizeof c->serial, force_usb ? groups[g].usb : groups[g].tcp);
            snprintf(c->transport, sizeof c->transport, "usb + wifi (%s)", groups[g].tcp);
        } else if (groups[g].tcp[0]) {
            copy_str(c->serial, sizeof c->serial, groups[g].tcp);
            snprintf(c->transport, sizeof c->transport, "wifi (%s)", groups[g].tcp);
        } else {
            copy_str(c->serial, sizeof c->serial, groups[g].usb);
            snprintf(c->transport, sizeof c->transport, "usb (%s)", groups[g].usb);
        }
    }
    return nc;
}

void pick_device(const char *explicit_serial, const char *preferred_ip, bool force_usb, bool force_pick, char *out, size_t cap)
{
    if (!which_bin("adb"))
        ui_fatal("adb not found in path. install android platform-tools first.");

    if (explicit_serial && *explicit_serial) {
        if (is_tcp_serial(explicit_serial))
            connect_tcp(explicit_serial, 2);
        autorr st = adb_run(explicit_serial, 3.0, "get-state", NULL);
        if (st.code == 0 && !strcmp(st.out, "device")) {
            copy_str(out, cap, explicit_serial);
            return;
        }
        autofree char *why = xstrdup(*st.err ? st.err : (*st.out ? st.out : "not found"));
        lower_inplace(why);
        ui_fatal("specified device %s isn't ready (%s).", explicit_serial, why);
    }

    if (preferred_ip && *preferred_ip) {
        char ip[64];
        int port;
        if (!split_host_port(preferred_ip, tcp_port, ip, sizeof ip, &port))
            ui_fatal("invalid --ip value: %s", preferred_ip);
        char target[serial_max];
        format_tcp_target(target, sizeof target, ip, port);
        ui_info("trying direct connect to %s...", target);
        if (connect_tcp(target, 3)) {
            copy_str(out, cap, target);
            return;
        }
        ui_warn("couldn't reach %s, scanning connected devices instead...", target);
    }

    bool warned_empty = false;
    for (;;) {
        if (g_interrupted)
            exit(130);
        choice choices[16];
        adb_dev problems[32];
        size_t nprob;
        size_t nc = build_device_choices(force_usb, choices, 16, problems, &nprob);

        if (!nc && !nprob) {
            if (!warned_empty) {
                ui_info("no adb devices yet. plug your phone in via usb with debugging on (or pass --ip <addr>)...");
                warned_empty = true;
            }
            sleep_sec(0.8);
            continue;
        }

        if (nc == 1 && !nprob && !force_pick) {
            ui_info("found %s via %s, using it automatically.", choices[0].label, choices[0].transport);
            copy_str(out, cap, choices[0].serial);
            return;
        }

        if (!isatty(STDIN_FILENO)) {
            if (nc == 1) {
                copy_str(out, cap, choices[0].serial);
                return;
            }
            ui_fatal("multiple or unready devices in non-interactive mode, pass --serial <id>.");
        }

        ui_info("devices found:");
        for (size_t i = 0; i < nc; i++) {
            sbuf idx;
            sb_init(&idx);
            char num[16];
            snprintf(num, sizeof num, "[%zu]", i + 1);
            ui_paint(&idx, ansi_bold ansi_cyan, num);
            ui_line("  %s %s  |  %s", idx.p, choices[i].label, choices[i].transport);
            sb_free(&idx);
        }
        for (size_t i = 0; i < nprob; i++) {
            const char *hint;
            char other[40];
            if (!strcmp(problems[i].state, "unauthorized")) {
                hint = "unauthorized, tap 'allow' on your phone then hit r";
            } else if (!strcmp(problems[i].state, "offline")) {
                hint = "offline, unplug/replug or type its ip to reconnect";
            } else {
                copy_str(other, sizeof other, problems[i].state);
                lower_inplace(other);
                hint = other;
            }
            ui_warn("%s  |  %s", problems[i].serial, hint);
        }

        char prompt[160];
        if (!nc)
            snprintf(prompt, sizeof prompt, "\nno ready phones yet. press enter/r to refresh, or type a wifi ip: ");
        else if (nc == 1)
            snprintf(prompt, sizeof prompt, "\nwhich phone is yours? [enter=1 / r=refresh / ip]: ");
        else
            snprintf(prompt, sizeof prompt, "\nwhich phone is yours? [1-%zu / r=refresh / ip]: ", nc);

        char ans[128];
        if (!ui_read_line(prompt, ans, sizeof ans)) {
            if (nc) {
                copy_str(out, cap, choices[0].serial);
                return;
            }
            exit(1);
        }
        trim_inplace(ans);

        if (!*ans && nc == 1) {
            copy_str(out, cap, choices[0].serial);
            return;
        }
        char low[128];
        copy_str(low, sizeof low, ans);
        lower_inplace(low);
        if (!strcmp(low, "r") || !strcmp(low, "refresh") || !*low) {
            warned_empty = false;
            continue;
        }
        if (is_digits(ans)) {
            long pick = strtol(ans, NULL, 10);
            if (pick >= 1 && (size_t)pick <= nc) {
                copy_str(out, cap, choices[pick - 1].serial);
                return;
            }
            ui_warn("pick a number between 1 and %zu.", nc);
            continue;
        }
        char ip[64];
        int port;
        if (split_host_port(ans, tcp_port, ip, sizeof ip, &port)) {
            char target[serial_max];
            format_tcp_target(target, sizeof target, ip, port);
            ui_info("connecting to %s...", target);
            if (connect_tcp(target, 3)) {
                copy_str(out, cap, target);
                return;
            }
            ui_warn("couldn't connect to %s (make sure tcpip %d is enabled on it).", target, port);
            continue;
        }
        ui_warn("didn't recognize that. type a number, 'r' to refresh, or an ip like 192.168.1.42.");
    }
}

bool reconnect_device(const char *target, const char *known_ip, const char *hw_serial, bool allow_tcpip, char *out, size_t cap)
{
    ui_warn("disconnected from %s, waiting for it to come back (keeping armed state)...", target);
    while (!g_interrupted) {
        if (is_tcp_serial(target)) {
            if (connect_tcp(target, 1)) {
                ui_info("reconnected to %s.", target);
                copy_str(out, cap, target);
                return true;
            }
        } else {
            autorr st = adb_run(target, 2.0, "get-state", NULL);
            if (st.code == 0 && !strcmp(st.out, "device")) {
                ui_info("reconnected to %s.", target);
                copy_str(out, cap, target);
                return true;
            }
        }

        adb_dev devs[32];
        size_t nd = adb_list_devices(devs, 32);
        for (size_t i = 0; i < nd; i++) {
            if (strcmp(devs[i].state, "device") || !strcmp(devs[i].serial, target))
                continue;
            if (hw_serial && *hw_serial) {
                char hw[96];
                if (!get_hw_serial(devs[i].serial, hw, sizeof hw) || strcmp(hw, hw_serial))
                    continue;
            }
            if (!is_wireless_serial(devs[i].serial) && allow_tcpip) {
                ui_info("spotted your phone on usb (%s), re-enabling tcpip %d...", devs[i].serial, tcp_port);
                tcpip_result res;
                setup_tcpip(devs[i].serial, known_ip, &res);
                copy_str(out, cap, res.serial);
                return true;
            }
            ui_info("reconnected via %s.", devs[i].serial);
            copy_str(out, cap, devs[i].serial);
            return true;
        }
        sleep_sec(0.5);
    }
    return false;
}

void detect_sleep_cmd(const char *serial, double interval, char *cmd, size_t cap, double *actual)
{
    char iv[32];
    snprintf(iv, sizeof iv, "%.2f", interval);
    for (int i = 0; i < 2; i++) {
        autorr r = adb_run(serial, 3.0, "shell", "sleep", iv, NULL);
        if (r.code == 0) {
            snprintf(cmd, cap, "sleep %s", iv);
            *actual = interval;
            return;
        }
        if (r.code != -1)
            break;
    }
    char usec[32];
    snprintf(usec, sizeof usec, "%d", (int)(interval * 1000000.0));
    autorr r = adb_run(serial, 3.0, "shell", "usleep", usec, NULL);
    if (r.code == 0) {
        snprintf(cmd, cap, "usleep %s", usec);
        *actual = interval;
        return;
    }
    copy_str(cmd, cap, "sleep 1");
    *actual = 1.0;
}
