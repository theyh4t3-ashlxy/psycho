#ifndef fingerprint_h
#define fingerprint_h

#include <stdbool.h>

#include "adb.h"

typedef struct {
    bool has_count;
    int count;
    bool has_max;
    int max_templates;
    bool enrolling;
    bool has_status;
    char status[64];
    bool has_cbge;
    long cbge;
} fp_info;

void parse_fingerprint_output(const char *out, fp_info *info);
fp_info get_fingerprint_info(const char *serial, const root_info *root);

int is_screen_on(const char *serial); // 1 on, 0 off, -1 unknown
bool is_device_locked(const char *serial);
bool wake_and_launch_enrollment(const char *serial, bool *locked, char *err, size_t err_cap);

typedef struct {
    bool unlocked;
    bool has_saved;
    int saved;
    bool enrolling;
    bool has_status;
    char status[64];
    bool has_cbge;
    long cbge;
} watcher_events;

typedef struct enroll_watcher enroll_watcher;

enroll_watcher *watcher_start(const char *serial, bool has_initial, int initial, const root_info *root, bool check_lock, double fp_interval);
void watcher_stop(enroll_watcher *w);
watcher_events watcher_poll(enroll_watcher *w);

#endif
