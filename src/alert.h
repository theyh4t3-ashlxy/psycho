#ifndef alert_h
#define alert_h

#include <stdbool.h>

// beep plus a desktop banner when title and body are given
void pc_alert_sound(bool urgent, const char *title, const char *body);

// pattern is one of gentle ready urgent warn cool done
void phone_alert(const char *serial, const char *title, const char *body, const char *pattern, bool enabled, bool blocking);

void clear_phone_notif(const char *serial);
void print_phone_alert_status(const char *serial, bool enabled);

#endif
