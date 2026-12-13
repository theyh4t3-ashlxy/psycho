#ifndef stream_h
#define stream_h

#include <stdbool.h>
#include <stddef.h>

#include "adb.h"
#include "sensors.h"

#define stream_queue 256

typedef struct {
    double ts;
    bool has_temp;
    double temp;
    char charger[12];
    bool has_aux;
    double aux;
} sample;

typedef enum { rb_ok, rb_timeout, rb_closed, rb_intr } rb_status;

typedef struct temp_stream temp_stream;

temp_stream *stream_start(const char *serial, const sensor *sens, const char *sleep_cmd, const root_info *root);

// fills out with up to stream_queue samples. eof_seen means the adb pipe died after these
rb_status stream_read_batch(temp_stream *s, double timeout, sample *out, size_t *n, bool *eof_seen);

void stream_stop(temp_stream *s);

#endif
