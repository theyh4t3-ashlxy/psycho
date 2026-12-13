#ifndef proc_h
#define proc_h

#include <stdbool.h>
#include <sys/types.h>

typedef struct {
    int code;
    char *out;
    char *err;
} run_result;

void run_result_free(run_result *r);

#define autorr run_result __attribute__((cleanup(run_result_free)))

// runs argv, captures stdout and stderr (both trimmed). code is -1 on timeout or spawn failure
run_result proc_run(char *const argv[], double timeout);

typedef struct {
    pid_t pid;
    int fd;
} proc_stream;

bool proc_stream_open(proc_stream *ps, char *const argv[]);
// kills and reaps the child, leaves the fd open so a reader can see eof first
void proc_stream_terminate(proc_stream *ps);
void proc_stream_close(proc_stream *ps);

#endif
