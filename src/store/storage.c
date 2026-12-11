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

static ssize_t read_fully(int fd, void *buf, size_t count)
{
    size_t total = 0;
    unsigned char *p = buf;

    while (total < count) {
        ssize_t n = read(fd, p + total, count - total);
        if (n<0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break; //EOF
        }
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static uint32_t checksum(const struct record_header *header, const char *payload) {
    uint32_t hash = 2166136261u;
    const unsigned char *bytes;

    bytes = (const unsigned char *)&header->timestamp;
    for (size_t i = 0; i < sizeof(header->timestamp); i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }

    hash ^= header->sensor;
    hash *= 16777619u;

    bytes = (const unsigned char *)&header->length;
    for (size_t i = 0; i < sizeof(header->length); i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }

    for (uint16_t i = 0; i < header->length; i++) {
        hash ^= (unsigned char)payload[i];
        hash *= 16777619u;
    }

    return hash;
}

// Reads every record in log_fd from the start, stopping at the first one
// that's incomplete (cut off mid-write) or corrupted (checksum doesn't
// match). Truncates the file right there, everything before it is kept
static int validate_log(void)
{
    off_t file_size = lseek(log_fd, 0, SEEK_END);
    if (file_size < 0 || lseek(log_fd, 0, SEEK_SET) < 0) {
        return -1;
    }

    off_t good_end = 0;
    for (;;) {
        struct record_header header;
        ssize_t n = read_fully(log_fd, &header, sizeof(header));
        if (n < 0) {
            return -1;
        }
        if (n < (ssize_t)sizeof(header)) {
            break;   // incomplete trailing header
        }
        if (header.length > MAX_PAYLOAD) {
            break;   // not a size we'd ever actually write - corrupt
        }

        char payload[MAX_PAYLOAD];
        n = read_fully(log_fd, payload, header.length);
        if (n < 0) {
            return -1;
        }
        if (n < (ssize_t)header.length) {
            break;   // incomplete trailing payload
        }

        if (checksum(&header, payload) != header.checksum) {
            break;   // corrupted record
        }

        good_end += (off_t)(sizeof(header) + header.length);
    }

    if (good_end < file_size) {
        fprintf(stderr,
                "storage: log had %lld trailing incomplete/corrupted byte(s) "
                "after offset %lld - truncating; every record before that "
                "is kept\n",
                (long long)(file_size - good_end), (long long)good_end);
        if (ftruncate(log_fd, good_end) != 0) {
            return -1;
        }
    }

    return lseek(log_fd, 0, SEEK_END) < 0 ? -1 : 0;
}


// Open the log, keep valid records, truncate an incomplete trailing record.
int storage_open(const char *path)
{
    if (log_fd >= 0) {
        close(log_fd);
        log_fd = -1;
    }
    write_buffer_used = 0;

    int fd = open(path, O_RDWR | O_CREAT | O_APPEND, 0644);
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

    size_t written = 0;
    while (written < write_buffer_used) {
        ssize_t n = write(log_fd, write_buffer + written, write_buffer_used - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        written += (size_t) n;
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

// Calls fn once for every valid record in the log at path, oldest first.
// Uses its own read-only fd, so log_fd is untouched. Stops at the first
// incomplete or corrupted record, same rule as validate_log, but never truncates.
int storage_for_each(const char *path, storage_record_fn fn, void *user_data)
{
    if (fn == NULL) {
        errno = EINVAL;
        return -1;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    for (;;) {
        struct record_header header;
        ssize_t n = read_fully(fd, &header, sizeof(header));
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n < (ssize_t)sizeof(header)) {
            break;   // end of log, or incomplete trailing header
        }
        if (header.length > MAX_PAYLOAD) {
            break;   // not a size we'd ever actually write - corrupt
        }

        char payload[MAX_PAYLOAD + 1];
        n = read_fully(fd, payload, header.length);
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n < (ssize_t)header.length) {
            break;   // incomplete trailing payload
        }

        if (checksum(&header, payload) != header.checksum) {
            break;   // corrupted record
        }

        payload[header.length] = '\0';   // terminator isn't stored on disk
        fn(header.timestamp, (enum sensor_type)header.sensor, payload, user_data);
    }

    close(fd);
    return 0;
}
