// storage.c

#include "storage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define MAX_PAYLOAD 1024 

#define WRITE_BUFFER_SIZE 4096

static int log_fd = -1;
static unsigned char write_buffer[WRITE_BUFFER_SIZE];
static size_t write_buffer_used = 0;

// Open the log, keep valid records, truncate an incomplete trailing record.
int storage_open(const char *path)
{
    if (log_fd >= 0) {
        close(log_fd);
        log_fd = -1;
    }
    write_buffer_used = 0;

    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        return -1;
    }

    log_fd = fd;
    if(validate_log() != 0) {
        close(log_fd);
        log_fd = -1;
        return -1;
    }

    return 0;
}

// Write one record (header + payload) to the end of the log.
int storage_append(enum sensor_type sensor, uint64_t timestamp,
                   const char *payload)
{
   if (log_fd < 0) {
        errno = EBADF;
        return -1;
    }

    size_t payload_len = strlen(payload);
    if (payload_len > MAX_PAYLOAD) {
        errno = EMSGSIZE;
        return -1;
    }

    struct record_header header;
    memset(&header, 0, sizeof(header));

    header.timestamp = timestamp;
    header.sensor = (uint8_t)sensor;
    header.length = (uint16_t)payload_len;
    header.checksum = checksum(&header, payload);

    size_t record_len = sizeof(header) + payload_len;
    if (write_buffer_used + record_len > sizeof(write_buffer)) {
        if (storage_flush() != 0) {
            return -1;
        }
    }

    memcpy(write_buffer + write_buffer_used, &header, sizeof(header));
    write_buffer_used += sizeof(header);
    memcpy(write_buffer + write_buffer_used, payload, payload_len);
    write_buffer_used += payload_len;

    return 0;
}

// fsync the log so buffered records reach the SD card.
int storage_flush(void)
{
    if (log_fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (write_buffer_used == 0) {
        return 0;
    }

    size _t written = 0;
    while (written < write_buffer_used) {
        ssize_t n = write(log_fd, write_buffer + written, write_buffer_used - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        written += (size-t) n;
    }
    write_buffer_used = 0;

    if (fsync(log_fd) != 0) {
        return -1;
    }
    return 0;
}

// Flush and close the log.
void storage_close(void)
{
    if (log_fd < 0) {
        return;
    }
    storage_flush();
    close(log_fd);
    log_fd=-1;
}
