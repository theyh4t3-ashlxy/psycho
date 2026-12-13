#ifndef sensors_h
#define sensors_h

#include <stdbool.h>
#include <stddef.h>

#include "adb.h"
#include "lut.h"

typedef enum { mode_sysfs, mode_sysfs_lut, mode_thermalservice, mode_dumpsys } sensor_mode;

typedef struct {
    sensor_mode mode;
    char path[160];
    char trigger_path[160];
    char aux_path[160];
    char aux_trigger_path[160];
    bool has_aux_table;
    lut aux_table;
    char aux_label[16];
    double scale;
    bool has_table;
    lut table;
    char hal_name[64];
    bool use_root;
    bool has_temp;
    double temp;
    int zone;
    char label[256];
} sensor;

typedef struct {
    int zone;
    char type[64];
    double raw;
    double scale;
    double temp;
} tzone;

typedef struct {
    sensor *v;
    size_t n, cap;
} sensor_list;

typedef struct {
    tzone *v;
    size_t n;
} zone_list;

typedef struct {
    bool has_temp;
    double temp;
    bool has_level;
    int level;
    char charger[12];
} battery_snap;

void sensor_list_free(sensor_list *l);
void zone_list_free(zone_list *z);

battery_snap get_battery_snapshot(const char *serial);

// val and name are filled on success. preferred_name null means pick the best battery looking entry
bool parse_thermalservice_temp(const char *payload, const char *preferred_name, bool has_ref, double ref, double *val, char *name, size_t cap);

void probe_samsung_live_sensors(const char *serial, const root_info *root, bool has_ref, double ref, bool prefer_usb, sensor_list *out);

void dump_all_sensors(const char *serial, const root_info *root, bool prefer_usb);

void discover_sensor(const char *serial, const root_info *root, bool has_zone, int zone, bool interactive, bool prefer_usb, sensor *out);

#endif
