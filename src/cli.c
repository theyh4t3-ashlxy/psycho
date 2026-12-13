#include "cli.h"

#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui.h"
#include "util.h"

static void usage(FILE *f)
{
    fputs(
        "usage: recover [options]\n"
        "\n"
        "real-time adb thermal monitor for fingerprint enrollment.\n"
        "\n"
        "device:\n"
        "  --serial ID        explicit adb device serial (default: $ANDROID_SERIAL)\n"
        "  --ip ADDR          phone wifi ip, connects straight to :5555\n"
        "  --usb              stay on usb and skip tcpip 5555\n"
        "  --pick             always show the device picker, even with one phone\n"
        "\n"
        "sensor:\n"
        "  --pick-sensor      choose which thermal sensor or zone to monitor\n"
        "  --usb-sensor       use the bottom-pcb usb_thm sensor (next to the fp sensor)\n"
        "  --zone N           force a specific thermal_zone number\n"
        "  --su PATH          custom temp-root su binary (e.g. /data/local/tmp/su)\n"
        "  --no-root          skip root detection\n"
        "  --sensors          list every readable temp sensor and exit\n"
        "\n"
        "target:\n"
        "  --min C            window floor in celsius (default 23.40)\n"
        "  --max C            window ceiling in celsius (default 24.30)\n"
        "  --cool C           cool below this to arm (default 22.0 or min - 1.4)\n"
        "  --baseline C       reference temp for the delta readout\n"
        "  --interval SEC     poll interval (auto: 0.2 usb, 0.4 wifi, 0.5 dumpsys)\n"
        "\n"
        "display and alerts:\n"
        "  --easy, --simple   plain-english hud\n"
        "  --dim              dim the oled while enrolling, restored on exit\n"
        "  --no-color         disable ansi colors\n"
        "  --no-phone-alerts  skip phone vibration and notifications\n"
        "  --test-alert       fire a test buzz, banner and sensor check, then exit\n"
        "  --log FILE.csv     log live readings to a csv file\n"
        "  -h, --help         show this help\n",
        f);
}

static void bad_arg(const char *flag, const char *what, const char *val)
{
    fprintf(stderr, "recover: error: argument %s: invalid %s value: '%s'\n", flag, what, val);
    exit(2);
}

static double need_double(const char *flag, const char *val)
{
    double d;
    if (!parse_double(val, &d))
        bad_arg(flag, "float", val);
    return d;
}

void cli_parse(int argc, char **argv, options *o)
{
    memset(o, 0, sizeof *o);
    const char *env = getenv("ANDROID_SERIAL");
    if (env)
        copy_str(o->serial, sizeof o->serial, env);
    o->t_min = default_min;
    o->t_max = default_max;

    bool has_cool = false, has_baseline = false;
    double cool = 0, baseline = 0;

    enum { opt_pick_sensor = 256, opt_usb_sensor, opt_su, opt_no_root, opt_no_phone, opt_no_color, opt_dim, opt_sensors, opt_test, opt_log, opt_cool, opt_baseline, opt_interval, opt_zone, opt_simple };
    static const struct option longs[] = {
        {"serial", required_argument, 0, 's'},
        {"ip", required_argument, 0, 'i'},
        {"usb", no_argument, 0, 'u'},
        {"pick", no_argument, 0, 'p'},
        {"pick-sensor", no_argument, 0, opt_pick_sensor},
        {"usb-sensor", no_argument, 0, opt_usb_sensor},
        {"su", required_argument, 0, opt_su},
        {"no-root", no_argument, 0, opt_no_root},
        {"no-phone-alerts", no_argument, 0, opt_no_phone},
        {"no-color", no_argument, 0, opt_no_color},
        {"easy", no_argument, 0, 'e'},
        {"simple", no_argument, 0, opt_simple},
        {"dim", no_argument, 0, opt_dim},
        {"sensors", no_argument, 0, opt_sensors},
        {"test-alert", no_argument, 0, opt_test},
        {"log", required_argument, 0, opt_log},
        {"min", required_argument, 0, 'm'},
        {"max", required_argument, 0, 'M'},
        {"cool", required_argument, 0, opt_cool},
        {"baseline", required_argument, 0, opt_baseline},
        {"interval", required_argument, 0, opt_interval},
        {"zone", required_argument, 0, opt_zone},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0},
    };

    int c;
    while ((c = getopt_long(argc, argv, "h", longs, NULL)) != -1) {
        switch (c) {
        case 's': copy_str(o->serial, sizeof o->serial, optarg); break;
        case 'i': copy_str(o->ip, sizeof o->ip, optarg); break;
        case 'u': o->usb = true; break;
        case 'p': o->pick = true; break;
        case opt_pick_sensor: o->pick_sensor = true; break;
        case opt_usb_sensor: o->usb_sensor = true; break;
        case opt_su: copy_str(o->su, sizeof o->su, optarg); break;
        case opt_no_root: o->no_root = true; break;
        case opt_no_phone: o->no_phone_alerts = true; break;
        case opt_no_color: o->no_color = true; break;
        case 'e':
        case opt_simple: o->easy = true; break;
        case opt_dim: o->dim = true; break;
        case opt_sensors: o->sensors = true; break;
        case opt_test: o->test_alert = true; break;
        case opt_log: copy_str(o->log, sizeof o->log, optarg); break;
        case 'm': o->t_min = need_double("--min", optarg); break;
        case 'M': o->t_max = need_double("--max", optarg); break;
        case opt_cool:
            cool = need_double("--cool", optarg);
            has_cool = true;
            break;
        case opt_baseline:
            baseline = need_double("--baseline", optarg);
            has_baseline = true;
            break;
        case opt_interval:
            o->interval = need_double("--interval", optarg);
            o->has_interval = true;
            break;
        case opt_zone: {
            char *end;
            long z = strtol(optarg, &end, 10);
            if (!*optarg || *end)
                bad_arg("--zone", "int", optarg);
            o->zone = (int)z;
            o->has_zone = true;
            break;
        }
        case 'h':
            usage(stdout);
            exit(0);
        default:
            usage(stderr);
            exit(2);
        }
    }
    if (optind < argc) {
        fprintf(stderr, "recover: error: unrecognized arguments: %s\n", argv[optind]);
        exit(2);
    }

    if (!isfinite(o->t_min))
        ui_fatal("--min must be a finite number.");
    if (!isfinite(o->t_max))
        ui_fatal("--max must be a finite number.");
    if (o->t_min >= o->t_max)
        ui_fatal("--min (%g) has to be lower than --max (%g).", o->t_min, o->t_max);

    if (!has_cool) {
        o->cool = default_cool < o->t_min ? default_cool : round((o->t_min - 1.4) * 100.0) / 100.0;
    } else {
        if (!isfinite(cool))
            ui_fatal("--cool must be a finite number.");
        if (cool >= o->t_min)
            ui_fatal("--cool (%g) must be strictly lower than --min (%g) to avoid re-arm loops.", cool, o->t_min);
        o->cool = cool;
    }

    if (!has_baseline) {
        bool stock = o->t_min == default_min && o->t_max == default_max;
        o->baseline = stock ? default_baseline : (o->t_min + o->t_max) / 2.0;
    } else {
        if (!isfinite(baseline))
            ui_fatal("--baseline must be a finite number.");
        o->baseline = baseline;
    }

    if (o->has_interval && (!isfinite(o->interval) || o->interval <= 0))
        ui_fatal("--interval must be a positive number.");
    if (o->has_zone && o->zone < 0)
        ui_fatal("--zone must be >= 0.");
}
