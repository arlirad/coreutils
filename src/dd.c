#include "common.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    DD_STATUS_DEFAULT = 0,
    DD_STATUS_NONE,
    DD_STATUS_NOXFER,
};

typedef struct {
    const char*        input;
    const char*        output;
    unsigned long long ibs;
    unsigned long long obs;
    unsigned long long count;
    unsigned long long skip;
    unsigned long long seek;
    int                has_count;
    int                status;
    int                notrunc;
    int                sync;
    int                noerror;
    int                sync_output;
    int                sync_data;
} dd_options;

static int print_help(void) {
    return cu_help(
        "dd", "[OPERAND]...",
        "Copy a file, converting and formatting according to the operands.\n"
        "\n"
        "  bs=BYTES        read and write up to BYTES bytes at a time\n"
        "                  (default: 512); overrides ibs and obs\n"
        "  count=N         copy only N input blocks\n"
        "  conv=CONVS      convert the file as per a comma separated list of\n"
        "                  conversions: notrunc, sync, noerror, fdatasync, fsync\n"
        "  ibs=BYTES       read up to BYTES bytes at a time (default: 512)\n"
        "  if=FILE         read from FILE instead of standard input\n"
        "  obs=BYTES       write BYTES bytes at a time (default: 512)\n"
        "  of=FILE         write to FILE instead of standard output\n"
        "  seek=N          skip N obs-sized blocks at the start of the output\n"
        "  skip=N          skip N ibs-sized blocks at the start of the input\n"
        "  status=LEVEL    the LEVEL of information to print to standard error:\n"
        "                  'none' suppresses everything but error messages,\n"
        "                  'noxfer' suppresses the final transfer statistics\n"
        "\n"
        "BYTES may be followed by one of these multiplicative suffixes:\n"
        "c=1, w=2, b=512, kB=1000, K=1024, MB=1000*1000, M=1024*1024, and so on\n"
        "for G, T, P and E; a product such as 2x512 is also accepted.");
}

/* Consume one unsigned number with an optional multiplicative suffix. */
static int parse_factor(const char** cursor, unsigned long long* result) {
    const char* text = *cursor;

    if (*text < '0' || *text > '9')
        return -1;

    errno = 0;

    char* end = NULL;

    unsigned long long value = strtoull(text, &end, 10);

    if (errno == ERANGE || end == text)
        return -1;

    unsigned long long multiplier = 1;

    if (strncmp(end, "kB", 2) == 0 || strncmp(end, "KB", 2) == 0) {
        multiplier = 1000;
        end += 2;
    }
    else if (strncmp(end, "MB", 2) == 0) {
        multiplier = 1000ULL * 1000;
        end += 2;
    }
    else if (strncmp(end, "GB", 2) == 0) {
        multiplier = 1000ULL * 1000 * 1000;
        end += 2;
    }
    else if (strncmp(end, "TB", 2) == 0) {
        multiplier = 1000ULL * 1000 * 1000 * 1000;
        end += 2;
    }
    else if (*end == 'K' || *end == 'k') {
        multiplier = 1024;

        ++end;
    }
    else if (*end == 'M') {
        multiplier = 1024ULL * 1024;

        ++end;
    }
    else if (*end == 'G') {
        multiplier = 1024ULL * 1024 * 1024;

        ++end;
    }
    else if (*end == 'T') {
        multiplier = 1024ULL * 1024 * 1024 * 1024;

        ++end;
    }
    else if (*end == 'P') {
        multiplier = 1024ULL * 1024 * 1024 * 1024 * 1024;

        ++end;
    }
    else if (*end == 'E') {
        multiplier = 1024ULL * 1024 * 1024 * 1024 * 1024 * 1024;

        ++end;
    }
    else if (*end == 'c') {
        ++end;
    }
    else if (*end == 'w') {
        multiplier = 2;

        ++end;
    }
    else if (*end == 'b') {
        multiplier = 512;

        ++end;
    }

    if (value > ULLONG_MAX / multiplier)
        return -1;

    *result = value * multiplier;
    *cursor = end;

    return 0;
}

static int parse_size(const char* text, unsigned long long* result) {
    const char* cursor = text;

    unsigned long long value = 0;

    if (parse_factor(&cursor, &value) != 0)
        return -1;

    while (*cursor == 'x') {
        ++cursor;

        unsigned long long factor = 0;

        if (parse_factor(&cursor, &factor) != 0)
            return -1;

        if (factor != 0 && value > ULLONG_MAX / factor)
            return -1;

        value *= factor;
    }

    if (*cursor != '\0')
        return -1;

    *result = value;

    return 0;
}

static int parse_conversions(dd_options* options, const char* text) {
    while (*text != '\0') {
        const char* comma = strchr(text, ',');

        size_t length = comma != NULL ? (size_t) (comma - text) : strlen(text);

        if (length == 0)
            return -1;

        if (length == 7 && strncmp(text, "notrunc", length) == 0) {
            options->notrunc = 1;
        }
        else if (length == 4 && strncmp(text, "sync", length) == 0) {
            options->sync = 1;
        }
        else if (length == 7 && strncmp(text, "noerror", length) == 0) {
            options->noerror = 1;
        }
        else if (length == 5 && strncmp(text, "fsync", length) == 0) {
            options->sync_output = 1;
        }
        else if (length == 9 && strncmp(text, "fdatasync", length) == 0) {
            options->sync_output = 1;
            options->sync_data   = 1;
        }
        else {
            return -1;
        }

        if (comma == NULL)
            break;

        text = comma + 1;
    }

    return 0;
}

enum {
    OPERAND_OK = 0,
    OPERAND_UNKNOWN,
    OPERAND_NUMBER,
    OPERAND_CONVERSION,
    OPERAND_STATUS,
};

static int set_operand(dd_options* options, const char* operand) {
    const char* equals = strchr(operand, '=');

    size_t length = equals != NULL ? (size_t) (equals - operand) : strlen(operand);

    const char* value = equals != NULL ? equals + 1 : NULL;

#define DD_NAME(text) (length == strlen(text) && strncmp(operand, text, length) == 0)

    if (DD_NAME("if")) {
        if (value == NULL)
            return OPERAND_UNKNOWN;

        options->input = value;
    }
    else if (DD_NAME("of")) {
        if (value == NULL)
            return OPERAND_UNKNOWN;

        options->output = value;
    }
    else if (DD_NAME("bs") || DD_NAME("ibs") || DD_NAME("obs")) {
        unsigned long long size = 0;

        if (value == NULL || parse_size(value, &size) != 0)
            return OPERAND_NUMBER;

        if (DD_NAME("ibs"))
            options->ibs = size;
        else if (DD_NAME("obs"))
            options->obs = size;
        else
            options->ibs = options->obs = size;
    }
    else if (DD_NAME("count") || DD_NAME("skip") || DD_NAME("seek")) {
        unsigned long long number = 0;

        if (value == NULL || parse_size(value, &number) != 0)
            return OPERAND_NUMBER;

        if (DD_NAME("count")) {
            options->count     = number;
            options->has_count = 1;
        }
        else if (DD_NAME("skip")) {
            options->skip = number;
        }
        else {
            options->seek = number;
        }
    }
    else if (DD_NAME("status")) {
        if (value == NULL)
            return OPERAND_STATUS;

        if (strcmp(value, "none") == 0)
            options->status = DD_STATUS_NONE;
        else if (strcmp(value, "noxfer") == 0)
            options->status = DD_STATUS_NOXFER;
        else
            return OPERAND_STATUS;
    }
    else if (DD_NAME("conv")) {
        if (value == NULL || parse_conversions(options, value) != 0)
            return OPERAND_CONVERSION;
    }
    else {
        return OPERAND_UNKNOWN;
    }

#undef DD_NAME

    return OPERAND_OK;
}

static int write_zeros(int fd, unsigned long long length) {
    static const char zeros[4096];

    while (length > 0) {
        size_t chunk = length < sizeof zeros ? (size_t) length : sizeof zeros;

        if (cu_write_all(fd, zeros, chunk) < 0)
            return -1;

        length -= chunk;
    }

    return 0;
}

static int skip_input(int fd, unsigned long long blocks, unsigned long long block_size) {
    if (blocks == 0)
        return 0;

    if (blocks > ULLONG_MAX / block_size)
        return -1;

    unsigned long long bytes = blocks * block_size;

    off_t position = lseek(fd, (off_t) bytes, SEEK_SET);

    if (position >= 0 && (unsigned long long) position == bytes)
        return 0;

    char discard[4096];

    while (bytes > 0) {
        size_t wanted = bytes < sizeof discard ? (size_t) bytes : sizeof discard;

        long count = cu_read_some(fd, discard, wanted);

        if (count < 0) {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (count == 0)
            return 0;

        bytes -= (unsigned long long) count;
    }

    return 0;
}

static int seek_output(int fd, unsigned long long blocks, unsigned long long block_size,
                       unsigned long long* base) {
    *base = blocks * block_size;

    if (blocks == 0)
        return 0;

    if (lseek(fd, (off_t) *base, SEEK_SET) >= 0)
        return 0;

    if (errno != ESPIPE)
        return -1;

    return write_zeros(fd, *base);
}

/* Append data to the obs-sized output block, flushing whenever it fills. */
static int append_output(int fd, char* block, size_t* used, size_t capacity,
                         const char* data, size_t length, unsigned long long* full_blocks,
                         unsigned long long* copied) {
    while (length > 0) {
        size_t room = capacity - *used;
        size_t take = length < room ? length : room;

        memcpy(block + *used, data, take);

        *used += take;
        data += take;
        length -= take;

        if (*used == capacity) {
            if (cu_write_all(fd, block, capacity) < 0)
                return -1;

            *used = 0;

            ++*full_blocks;

            *copied += capacity;
        }
    }

    return 0;
}

int main(int argc, char** argv) {
    dd_options options;

    memset(&options, 0, sizeof options);

    options.ibs    = 512;
    options.obs    = 512;
    options.status = DD_STATUS_DEFAULT;

    for (int index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--help") == 0)
            return print_help();

        if (strcmp(argv[index], "--version") == 0)
            return cu_tool_version("dd");

        switch (set_operand(&options, argv[index])) {
        case OPERAND_OK:
            break;
        case OPERAND_UNKNOWN: {
            char detail[256];

            snprintf(detail, sizeof detail, "unrecognized operand '%s'", argv[index]);
            cu_error("dd", detail);
            cu_try_help("dd");

            return 1;
        }
        case OPERAND_NUMBER: {
            char detail[256];

            const char* value = strchr(argv[index], '=');

            value = value != NULL ? value + 1 : argv[index];

            snprintf(detail, sizeof detail, "invalid number: '%s'", value);
            cu_error("dd", detail);

            return 1;
        }
        case OPERAND_CONVERSION: {
            char detail[256];

            const char* value = strchr(argv[index], '=');

            value = value != NULL ? value + 1 : argv[index];

            snprintf(detail, sizeof detail, "invalid conversion: '%s'", value);
            cu_error("dd", detail);
            cu_try_help("dd");

            return 1;
        }
        case OPERAND_STATUS:
            cu_error("dd", "invalid status level");

            return 1;
        default:
            return 1;
        }
    }

    if (options.ibs == 0 || options.obs == 0) {
        cu_error("dd", "invalid number: '0'");

        return 1;
    }

    if (options.ibs > (unsigned long long) SSIZE_MAX ||
        options.obs > (unsigned long long) SSIZE_MAX) {
        cu_error("dd", "block size is too large");

        return 1;
    }

    const char* input_label  = "standard input";
    const char* output_label = "standard output";

    int infd = CU_STDIN;

    if (options.input != NULL && strcmp(options.input, "-") != 0) {
        input_label = options.input;
        infd        = open(options.input, O_RDONLY);

        if (infd < 0) {
            char detail[512];

            snprintf(detail, sizeof detail, "failed to open '%s': %s", options.input,
                     strerror(errno));
            cu_error("dd", detail);

            return 1;
        }
    }

    int outfd = CU_STDOUT;

    if (options.output != NULL && strcmp(options.output, "-") != 0) {
        output_label = options.output;
        outfd        = open(options.output, O_WRONLY | O_CREAT, 0666);

        if (outfd < 0) {
            char detail[512];

            snprintf(detail, sizeof detail, "failed to open '%s': %s", options.output,
                     strerror(errno));
            cu_error("dd", detail);

            if (infd != CU_STDIN)
                close(infd);

            return 1;
        }
    }

    int status = 0;

    if (skip_input(infd, options.skip, options.ibs) != 0) {
        char detail[512];

        snprintf(detail, sizeof detail, "%s: cannot skip to specified offset",
                 input_label);
        cu_error("dd", detail);
    }

    unsigned long long output_base = 0;

    if (options.seek > ULLONG_MAX / options.obs ||
        seek_output(outfd, options.seek, options.obs, &output_base) != 0) {
        char detail[512];

        snprintf(detail, sizeof detail, "failed to seek '%s': %s", output_label,
                 strerror(errno));
        cu_error("dd", detail);

        status = 1;
    }

    char* input_buffer  = malloc((size_t) options.ibs);
    char* output_buffer = malloc((size_t) options.obs);

    if (input_buffer == NULL || output_buffer == NULL) {
        cu_error("dd", "out of memory");
        free(input_buffer);
        free(output_buffer);

        return 1;
    }

    unsigned long long full_in     = 0;
    unsigned long long partial_in  = 0;
    unsigned long long full_out    = 0;
    unsigned long long partial_out = 0;
    unsigned long long copied      = 0;
    unsigned long long blocks_read = 0;
    size_t             output_used = 0;
    int                stop_copy   = status != 0;

    struct timespec started;
    struct timespec finished;

    (void) clock_gettime(CLOCK_MONOTONIC, &started);

    while (!stop_copy) {
        if (options.has_count && blocks_read >= options.count)
            break;

        long count = cu_read_some(infd, input_buffer, (size_t) options.ibs);
        if (count < 0) {
            int saved = errno;

            char detail[512];

            snprintf(detail, sizeof detail, "error reading '%s': %s", input_label,
                     strerror(saved));
            cu_error("dd", detail);

            status = 1;

            if (!options.noerror)
                break;

            if (options.has_count) {
                ++blocks_read;

                continue;
            }

            /* Without count, a persistently failing source would spin. */
            break;
        }

        if (count == 0)
            break;

        ++blocks_read;

        if (count == (long) options.ibs)
            ++full_in;
        else
            ++partial_in;

        size_t length = (size_t) count;

        if (options.sync && length < options.ibs) {
            memset(input_buffer + length, 0, (size_t) (options.ibs - length));

            length = (size_t) options.ibs;
        }

        if (append_output(outfd, output_buffer, &output_used, (size_t) options.obs,
                          input_buffer, length, &full_out, &copied) < 0) {
            char detail[512];

            snprintf(detail, sizeof detail, "error writing '%s': %s", output_label,
                     strerror(errno));
            cu_error("dd", detail);

            status    = 1;
            stop_copy = 1;
        }
    }

    if (output_used > 0) {
        if (cu_write_all(outfd, output_buffer, output_used) < 0) {
            char detail[512];

            snprintf(detail, sizeof detail, "error writing '%s': %s", output_label,
                     strerror(errno));
            cu_error("dd", detail);

            status = 1;
        }
        else {
            ++partial_out;

            copied += output_used;
        }
    }

    (void) clock_gettime(CLOCK_MONOTONIC, &finished);

    struct stat output_info;

    if (!options.notrunc && fstat(outfd, &output_info) == 0 &&
        S_ISREG(output_info.st_mode)) {
        if (ftruncate(outfd, (off_t) (output_base + copied)) < 0) {
            char detail[512];

            snprintf(detail, sizeof detail, "failed to truncate '%s': %s", output_label,
                     strerror(errno));
            cu_error("dd", detail);

            status = 1;
        }
    }

    if (options.sync_output &&
        (options.sync_data ? fdatasync(outfd) : fsync(outfd)) < 0) {
        char detail[512];

        snprintf(detail, sizeof detail, "%s failed for '%s': %s",
                 options.sync_data ? "fdatasync" : "fsync", output_label,
                 strerror(errno));
        cu_error("dd", detail);

        status = 1;
    }

    if (outfd != CU_STDOUT)
        status |= cu_close(outfd, "dd", output_label);

    if (infd != CU_STDIN)
        status |= cu_close(infd, "dd", input_label);

    free(input_buffer);
    free(output_buffer);

    if (options.status != DD_STATUS_NONE) {
        fprintf(stderr, "%llu+%llu records in\n%llu+%llu records out\n", full_in,
                partial_in, full_out, partial_out);

        if (options.status == DD_STATUS_DEFAULT) {
            double seconds = (double) (finished.tv_sec - started.tv_sec) +
                             (double) (finished.tv_nsec - started.tv_nsec) / 1000000000.0;
            if (seconds > 0)
                fprintf(stderr, "%llu bytes copied, %.6g s, %.1f kB/s\n", copied, seconds,
                        (double) copied / seconds / 1000.0);
            else
                fprintf(stderr, "%llu bytes copied\n", copied);
        }
    }

    return status;
}
