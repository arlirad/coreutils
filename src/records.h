#pragma once

/*
 * Shared whole-input readers for the line-oriented tools.
 *
 * These are static inline so every tool that includes the header keeps its
 * own copy without tripping -Wunused-function.
 */

typedef struct {
    char*  data;
    size_t length;
} cu_record;

typedef struct {
    cu_record* records;
    size_t     count;
    size_t     capacity;
} cu_record_list;

typedef struct {
    char*  data;
    size_t length;
    size_t capacity;
} cu_buffer;

static inline void cu_buffer_init(cu_buffer* buffer) {
    buffer->data     = NULL;
    buffer->length   = 0;
    buffer->capacity = 0;
}

static inline void cu_buffer_free(cu_buffer* buffer) {
    free(buffer->data);

    cu_buffer_init(buffer);
}

static inline int cu_buffer_append(cu_buffer* buffer, const char* data, size_t length) {
    if (buffer->length + length > buffer->capacity) {
        size_t next = buffer->capacity == 0 ? 4096 : buffer->capacity;

        while (next < buffer->length + length) {
            next *= 2;
        }

        char* grown = realloc(buffer->data, next);
        if (grown == NULL)
            return -1;

        buffer->data     = grown;
        buffer->capacity = next;
    }

    memcpy(buffer->data + buffer->length, data, length);

    buffer->length += length;

    return 0;
}

static inline int cu_buffer_push(cu_buffer* buffer, char value) {
    return cu_buffer_append(buffer, &value, 1);
}

/* Write the buffered bytes to FD and empty the buffer. */
static inline int cu_buffer_flush(cu_buffer* buffer, int fd) {
    if (buffer->length != 0 && cu_write_all(fd, buffer->data, buffer->length) < 0)
        return -1;

    buffer->length = 0;

    return 0;
}

static inline void cu_record_list_init(cu_record_list* list) {
    list->records  = NULL;
    list->count    = 0;
    list->capacity = 0;
}

static inline void cu_record_list_free(cu_record_list* list) {
    for (size_t index = 0; index < list->count; ++index) {
        free(list->records[index].data);
    }

    free(list->records);

    cu_record_list_init(list);
}

static inline int cu_record_list_add(cu_record_list* list, const char* data,
                                     size_t length) {
    if (list->count == list->capacity) {
        size_t next = list->capacity == 0 ? 64 : list->capacity * 2;

        cu_record* grown = realloc(list->records, next * sizeof *grown);

        if (grown == NULL)
            return -1;

        list->records  = grown;
        list->capacity = next;
    }

    char* copy = malloc(length == 0 ? 1 : length);
    if (copy == NULL)
        return -1;

    memcpy(copy, data, length);

    list->records[list->count].data   = copy;
    list->records[list->count].length = length;

    ++list->count;

    return 0;
}

/* Read every TERMINATOR-delimited record from FD.  The terminator is stripped
 * and a final unterminated record is kept; records may contain NUL bytes. */
static inline int cu_read_records(int fd, char terminator, cu_record_list* list) {
    char chunk[4096];

    char* pending = NULL;

    size_t pending_length   = 0;
    size_t pending_capacity = 0;

    for (;;) {
        long got = cu_read_some(fd, chunk, sizeof chunk);
        if (got < 0) {
            free(pending);

            return -1;
        }

        if (got == 0)
            break;

        for (long index = 0; index < got; ++index) {
            if (pending_length == pending_capacity) {
                size_t next = pending_capacity == 0 ? 256 : pending_capacity * 2;

                char* grown = realloc(pending, next);

                if (grown == NULL) {
                    free(pending);

                    return -1;
                }

                pending          = grown;
                pending_capacity = next;
            }

            pending[pending_length++] = chunk[index];

            if (chunk[index] != terminator)
                continue;

            if (cu_record_list_add(list, pending, pending_length - 1) != 0) {
                free(pending);

                return -1;
            }

            pending_length = 0;
        }
    }

    if (pending_length != 0 && cu_record_list_add(list, pending, pending_length) != 0) {
        free(pending);

        return -1;
    }

    free(pending);

    return 0;
}

/* Read all of FD into a malloc'd buffer (NULL when empty). */
static inline int cu_read_all(int fd, char** data, size_t* length) {
    char* buffer = NULL;

    size_t used     = 0;
    size_t capacity = 0;

    for (;;) {
        if (used == capacity) {
            size_t next = capacity == 0 ? 8192 : capacity * 2;

            char* grown = realloc(buffer, next);

            if (grown == NULL) {
                free(buffer);

                return -1;
            }

            buffer   = grown;
            capacity = next;
        }

        long got = cu_read_some(fd, buffer + used, capacity - used);
        if (got < 0) {
            free(buffer);

            return -1;
        }

        if (got == 0)
            break;

        used += (size_t) got;
    }

    *data   = buffer;
    *length = used;

    return 0;
}
