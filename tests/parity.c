/* reads one command per line from stdin and prints what the c code computes,
   tests/parity.py feeds the same inputs to the original python and diffs */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/adb.h"
#include "../src/fingerprint.h"
#include "../src/hud.h"
#include "../src/lut.h"
#include "../src/sensors.h"
#include "../src/util.h"

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return xstrdup("");
    char *buf = xmalloc(1 << 20);
    size_t n = fread(buf, 1, (1 << 20) - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

int main(void)
{
    char line[8192];
    history *h = malloc(sizeof *h);
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *save = NULL;
        char *cmd = strtok_r(line, " ", &save);
        if (!cmd)
            continue;
        if (!strcmp(cmd, "infer")) {
            double raw, def;
            char ref[32];
            int ps;
            sscanf(save, "%lf %lf %31s %d", &raw, &def, ref, &ps);
            bool has = strcmp(ref, "none") != 0;
            printf("%.6f\n", infer_scale(raw, def, has, has ? atof(ref) : 0, ps));
        } else if (!strcmp(cmd, "label")) {
            double scale;
            char raw[32];
            sscanf(save, "%lf %31s", &scale, raw);
            bool has = strcmp(raw, "none") != 0;
            printf("%s\n", scale_resolution_label(scale, has, has ? atof(raw) : 0));
        } else if (!strcmp(cmd, "rate")) {
            int n = atoi(save);
            hist_clear(h);
            for (int i = 0; i < n; i++) {
                double t, y;
                if (!fgets(line, sizeof line, stdin))
                    break;
                sscanf(line, "%lf %lf", &t, &y);
                hist_push(h, t, y);
            }
            double r;
            if (compute_rate(h, 6.0, &r))
                printf("%.6f\n", r);
            else
                printf("none\n");
        } else if (!strcmp(cmd, "split")) {
            char text[256];
            char dp[16];
            char *sp = strrchr(save, ' ');
            copy_str(dp, sizeof dp, sp + 1);
            *sp = 0;
            copy_str(text, sizeof text, save);
            char ip[64];
            int port;
            if (split_host_port(text, strcmp(dp, "none") ? atoi(dp) : 0, ip, sizeof ip, &port))
                printf("%s %d\n", ip, port);
            else
                printf("none\n");
        } else if (!strcmp(cmd, "quote")) {
            sbuf b;
            sb_init(&b);
            shell_quote(&b, save ? save : "");
            printf("%s\n", b.p);
            sb_free(&b);
        } else if (!strcmp(cmd, "fp")) {
            char *txt = slurp(save);
            fp_info fi;
            parse_fingerprint_output(txt, &fi);
            printf("%s %s %s %d %s\n", fi.has_count ? (snprintf(line, 32, "%d", fi.count), line) : "None", fi.has_max ? "max" : "nomax", fi.has_max ? (snprintf(line + 64, 32, "%d", fi.max_templates), line + 64) : "-", fi.enrolling, fi.has_status ? fi.status : "None");
            free(txt);
        } else if (!strcmp(cmd, "ts")) {
            char path[256], pref[64], ref[32];
            sscanf(save, "%255s %63s %31s", path, pref, ref);
            char *txt = slurp(path);
            double v;
            char name[64];
            bool has_ref = strcmp(ref, "none") != 0;
            bool ok = parse_thermalservice_temp(txt, strcmp(pref, "none") ? pref : NULL, has_ref, has_ref ? atof(ref) : 0, &v, name, sizeof name);
            if (ok)
                printf("%.4f %s\n", v, name);
            else
                printf("none\n");
            free(txt);
        } else if (!strcmp(cmd, "lut")) {
            char a[4096], d[4096];
            double x;
            sscanf(save, "%4095s %4095s %lf", a, d, &x);
            int adc[lut_max], data[lut_max];
            long na = decode_dt_be32(a, adc, lut_max), nd = decode_dt_be32(d, data, lut_max);
            static lut l;
            if (na > 0 && nd > 0 && build_adc_lut(adc, (size_t)na, data, (size_t)nd, &l))
                printf("%.6f\n", interpolate_adc_lut(x, &l));
            else
                printf("none\n");
        } else if (!strcmp(cmd, "devices")) {
            char *txt = slurp(save);
            adb_dev devs[32];
            size_t n = parse_adb_devices_output(txt, devs, 32);
            for (size_t i = 0; i < n; i++)
                printf("%s,%s;", devs[i].serial, devs[i].state);
            printf("\n");
            free(txt);
        }
        fflush(stdout);
    }
    return 0;
}
