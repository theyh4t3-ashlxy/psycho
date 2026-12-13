#ifndef cli_h
#define cli_h

#include <stdbool.h>

#define default_min 23.40
#define default_max 24.30
#define default_cool 22.00
#define default_baseline 23.97
#define default_usb_interval 0.2
#define default_wifi_interval 0.4
#define default_dumpsys_interval 0.5

typedef struct {
    char serial[128];
    char ip[64];
    char su[160];
    char log[512];
    bool usb, pick, pick_sensor, usb_sensor, no_root, no_phone_alerts, no_color, easy, dim, sensors, test_alert;
    double t_min, t_max, cool, baseline;
    bool has_interval;
    double interval;
    bool has_zone;
    int zone;
} options;

// exits on bad input or --help
void cli_parse(int argc, char **argv, options *o);

#endif
