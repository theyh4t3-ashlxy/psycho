#ifndef dimmer_h
#define dimmer_h

#include <stdbool.h>

#include "adb.h"

typedef struct {
    char serial[serial_max];
    bool enabled;
    bool has_mode, has_level, dimmed;
    char saved_mode[16];
    char saved_level[16];
} dimmer;

void dimmer_init(dimmer *d, const char *serial, bool enabled);
void dimmer_dim(dimmer *d, const char *serial);
void dimmer_restore(dimmer *d, const char *serial);

#endif
