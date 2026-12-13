#include "dimmer.h"

#include <string.h>

#include "util.h"

void dimmer_init(dimmer *d, const char *serial, bool enabled)
{
    memset(d, 0, sizeof *d);
    copy_str(d->serial, sizeof d->serial, serial);
    d->enabled = enabled;
}

void dimmer_dim(dimmer *d, const char *serial)
{
    if (!d->enabled || d->dimmed)
        return;
    if (serial && *serial)
        copy_str(d->serial, sizeof d->serial, serial);
    if (!*d->serial)
        return;

    {
        autorr r = adb_run(d->serial, 2.5, "shell",
                           "echo \"M=$(settings get system screen_brightness_mode 2>/dev/null)\"; "
                           "echo \"B=$(settings get system screen_brightness 2>/dev/null)\"",
                           NULL);
        if (r.code == 0 && *r.out) {
            autolines ls = split_lines(r.out);
            for (size_t i = 0; i < ls.n; i++) {
                char val[32];
                if (starts_with(ls.v[i], "M=")) {
                    copy_str(val, sizeof val, ls.v[i] + 2);
                    trim_inplace(val);
                    if (is_digits(val)) {
                        copy_str(d->saved_mode, sizeof d->saved_mode, val);
                        d->has_mode = true;
                    }
                } else if (starts_with(ls.v[i], "B=")) {
                    copy_str(val, sizeof val, ls.v[i] + 2);
                    trim_inplace(val);
                    if (is_digits(val)) {
                        copy_str(d->saved_level, sizeof d->saved_level, val);
                        d->has_level = true;
                    }
                }
            }
        }
    }
    autorr set = adb_run(d->serial, 2.5, "shell", "settings put system screen_brightness_mode 0; settings put system screen_brightness 12", NULL);
    d->dimmed = true;
}

void dimmer_restore(dimmer *d, const char *serial)
{
    if (!d->dimmed)
        return;
    const char *target = (serial && *serial) ? serial : d->serial;
    if (!*target)
        return;
    sbuf cmd;
    sb_init(&cmd);
    if (d->has_level)
        sb_printf(&cmd, "settings put system screen_brightness %s", d->saved_level);
    if (d->has_mode)
        sb_printf(&cmd, "%ssettings put system screen_brightness_mode %s", cmd.len ? "; " : "", d->saved_mode);
    if (cmd.len) {
        autorr r = adb_run(target, 2.5, "shell", cmd.p, NULL);
    }
    sb_free(&cmd);
    d->dimmed = false;
}
