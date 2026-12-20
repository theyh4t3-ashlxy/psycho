#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli.h"
#include "monitor.h"
#include "ui.h"
#include "util.h"

static void on_signal(int sig)
{
    (void)sig;
    g_interrupted = 1;
}

int main(int argc, char **argv)
{
    // no restart flag on purpose, blocking reads should wake up when ctrl+c lands
    // sighup too, closing the terminal should still undo --dim
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    // colors are decided before parsing so validation errors are painted too
    ui_init(isatty(STDOUT_FILENO) && !getenv("NO_COLOR"));
    options o;
    cli_parse(argc, argv, &o);
    if (o.no_color)
        ui_init(false);
    return monitor_run(&o);
}
