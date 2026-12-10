// storage.h - append-only binary log

#ifndef STORAGE_H
#define STORAGE_H

#include <stdint.h>
#include <stddef.h>

enum sensor_type {
    SENSOR_DOOR = 1,
    SENSOR_TEMP = 2,
    SENSOR_SUPERVISOR = 3,  // process crash/restart events
};

struct record_header {
    uint64_t timestamp;
    uint8_t  sensor;
    uint16_t length;    // payload bytes that follow the header
    uint32_t checksum;  // covers header fields + payload
};

// Validates the log and truncates an incomplete trailing record.
int storage_open(const char *path);

int storage_append(enum sensor_type sensor, uint64_t timestamp,
                   const char *payload);

// Forces buffered records to disk (fsync).
int storage_flush(void);

void storage_close(void);

// calls fn once for every valid record in the log at path in order 
typedef void (*storage_record_fn)(uint64_t timestamp, enum sensor_type sensor,
                                   const char *payload, void *user_data);
int storage_for_each(const char *path, storage_record_fn fn, void *user_data);

#endif
