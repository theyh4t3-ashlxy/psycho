#ifndef adb_h
#define adb_h

#include <stdbool.h>
#include <stddef.h>

#include "proc.h"

#define serial_max 128
#define tcp_port 5555

typedef enum { root_direct, root_su_c, root_su_0 } root_mode;

typedef struct {
    root_mode mode;
    char bin[160];
    char manager[24];
    char label[256];
} root_info;

typedef struct {
    char hw_serial[96];
    char label[256];
    bool has_battery;
    int battery_pct;
} device_info;

typedef struct {
    char serial[serial_max];
    char ip[64];
    bool wireless;
} tcpip_result;

typedef struct {
    char serial[serial_max];
    char state[32];
} adb_dev;

run_result adb_run(const char *serial, double timeout, ...) __attribute__((sentinel));
run_result adb_shell(const char *serial, const char *cmd, const root_info *root, double timeout);
char *wrap_root_cmd(const char *cmd, const root_info *root);

bool adb_detect_root(const char *serial, const char *custom_su, bool disabled, root_info *out, char *hint, size_t hint_cap);

size_t parse_adb_devices_output(const char *out, adb_dev *devs, size_t max);
size_t adb_list_devices(adb_dev *devs, size_t max);

bool split_host_port(const char *text, int default_port, char *ip, size_t ip_cap, int *port);
void format_tcp_target(char *out, size_t cap, const char *ip, int port);
bool is_tcp_serial(const char *serial);
bool is_wireless_serial(const char *serial);

bool is_phone_responsive(const char *serial, int tries);
bool get_hw_serial(const char *serial, char *out, size_t cap);
void probe_device_info(const char *serial, device_info *info);
bool connect_tcp(const char *target, int retries);
void setup_tcpip(const char *serial, const char *preferred_ip, tcpip_result *res);

void pick_device(const char *explicit_serial, const char *preferred_ip, bool force_usb, bool force_pick, char *out, size_t cap);

// false means ctrl+c landed while waiting
bool reconnect_device(const char *target, const char *known_ip, const char *hw_serial, bool allow_tcpip, char *out, size_t cap);

void detect_sleep_cmd(const char *serial, double interval, char *cmd, size_t cap, double *actual);

#endif
