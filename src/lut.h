#ifndef lut_h
#define lut_h

#include <stdbool.h>
#include <stddef.h>

#define lut_max 1024

typedef struct {
    size_t n;
    double adc[lut_max];
    double temp[lut_max];
} lut;

// decodes a base64 dump of big endian int32 values, returns count or -1 on bad input
long decode_dt_be32(const char *b64, int *out, size_t max);

bool build_adc_lut(const int *adc, size_t na, const int *data, size_t nd, lut *out);
double interpolate_adc_lut(double adc_val, const lut *l);

double infer_scale(double raw_val, double default_scale, bool has_ref, double ref_temp, bool is_power_supply);
const char *scale_resolution_label(double scale, bool has_raw, double raw_val);

#endif
