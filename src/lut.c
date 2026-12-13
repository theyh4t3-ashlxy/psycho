#include "lut.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

// strict like python's b64decode, whitespace skipped, padding required
static long b64_decode(const char *s, unsigned char *out, size_t max)
{
    size_t n = 0;
    unsigned acc = 0;
    int bits = 0, pad = 0, count = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c == '=') {
            pad++;
            count++;
            continue;
        }
        int v = b64_val(c);
        if (v < 0 || pad)
            return -1;
        count++;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= max)
                return -1;
            out[n++] = (unsigned char)((acc >> bits) & 0xff);
        }
    }
    if (count % 4 != 0 || pad > 2)
        return -1;
    return (long)n;
}

long decode_dt_be32(const char *b64, int *out, size_t max)
{
    unsigned char *raw = malloc(max * 4 + 8);
    if (!raw)
        return -1;
    long n = b64_decode(b64, raw, max * 4 + 8);
    if (n <= 0 || n % 4 != 0 || (size_t)(n / 4) > max) {
        free(raw);
        return -1;
    }
    for (long i = 0; i < n / 4; i++) {
        unsigned u = ((unsigned)raw[i * 4] << 24) | ((unsigned)raw[i * 4 + 1] << 16) | ((unsigned)raw[i * 4 + 2] << 8) | raw[i * 4 + 3];
        out[i] = (int)u;
    }
    free(raw);
    return n / 4;
}

typedef struct {
    double a, t;
} pair;

static int cmp_pair(const void *x, const void *y)
{
    const pair *p = x, *q = y;
    if (p->a != q->a)
        return p->a < q->a ? -1 : 1;
    if (p->t != q->t)
        return p->t < q->t ? -1 : 1;
    return 0;
}

bool build_adc_lut(const int *adc, size_t na, const int *data, size_t nd, lut *out)
{
    if (!adc || !data || na != nd || na < 4 || na > lut_max)
        return false;
    double max_abs = 0;
    for (size_t i = 0; i < nd; i++)
        if (fabs((double)data[i]) > max_abs)
            max_abs = fabs((double)data[i]);
    double t_scale = max_abs >= 5000 ? 1000.0 : (max_abs >= 150 ? 10.0 : 1.0);

    pair *p = malloc(na * sizeof *p);
    if (!p)
        return false;
    for (size_t i = 0; i < na; i++) {
        p[i].a = (double)adc[i];
        p[i].t = (double)data[i] / t_scale;
    }
    qsort(p, na, sizeof *p, cmp_pair);
    for (size_t i = 0; i + 1 < na; i++) {
        if (p[i].a >= p[i + 1].a) {
            free(p);
            return false;
        }
    }
    out->n = na;
    for (size_t i = 0; i < na; i++) {
        out->adc[i] = p[i].a;
        out->temp[i] = p[i].t;
    }
    free(p);
    return true;
}

double interpolate_adc_lut(double adc_val, const lut *l)
{
    if (adc_val <= l->adc[0])
        return l->temp[0];
    if (adc_val >= l->adc[l->n - 1])
        return l->temp[l->n - 1];
    size_t lo = 0, hi = l->n - 1;
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (l->adc[mid] <= adc_val)
            lo = mid;
        else
            hi = mid;
    }
    double a0 = l->adc[lo], t0 = l->temp[lo];
    double a1 = l->adc[hi], t1 = l->temp[hi];
    return t0 + ((adc_val - a0) / (a1 - a0)) * (t1 - t0);
}

double infer_scale(double raw_val, double default_scale, bool has_ref, double ref_temp, bool is_power_supply)
{
    double abs_v = fabs(raw_val);
    if (abs_v == 0)
        return default_scale;

    if (fabs(raw_val - round(raw_val)) > 1e-6 && abs_v < 150)
        return 1.0;

    if (is_power_supply) {
        if (abs_v >= 1000000)
            return 1000000.0;
        if (abs_v >= 5000)
            return 1000.0;
        if (abs_v >= 1000) {
            if (has_ref && fabs(raw_val / 100.0 - ref_temp) < fabs(raw_val / 1000.0 - ref_temp))
                return 100.0;
            return 1000.0;
        }
        return 10.0;
    }

    if (abs_v >= 1000000)
        return 1000000.0;
    if (abs_v >= 5000)
        return 1000.0;
    if (abs_v >= 1000) {
        if (has_ref) {
            if (fabs(raw_val / 1000.0 - ref_temp) <= fabs(raw_val / 100.0 - ref_temp))
                return 1000.0;
            return 100.0;
        }
        return 1000.0;
    }
    if (abs_v >= 100) {
        if (has_ref && ref_temp < 4.0 && fabs(raw_val / 1000.0 - ref_temp) < fabs(raw_val / 10.0 - ref_temp))
            return 1000.0;
        return 10.0;
    }
    if (has_ref && ref_temp < 12.0) {
        if (fabs(raw_val / 10.0 - ref_temp) < fabs(raw_val - ref_temp))
            return 10.0;
    }
    if (abs_v > 85)
        return 10.0;
    return 1.0;
}

const char *scale_resolution_label(double scale, bool has_raw, double raw_val)
{
    if (scale >= 1000.0) {
        if (has_raw && fabs(raw_val - round(raw_val)) < 1e-6 && (long)round(raw_val) % 100 == 0)
            return "0.1\xc2\xb0" "c";
        return "0.01\xc2\xb0" "c";
    }
    if (scale >= 100.0)
        return "0.01\xc2\xb0" "c";
    if (scale >= 10.0)
        return "0.1\xc2\xb0" "c";
    return "1\xc2\xb0" "c";
}
