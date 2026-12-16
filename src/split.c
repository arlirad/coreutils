#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    MODE_LINES,
    MODE_BYTES,
    MODE_CHUNKS,
};

typedef struct {
    int  fd;
    char path[PATH_MAX];
} split_output;

static int                mode           = MODE_LINES;
static unsigned long long lines_per_file = 1000;
static unsigned long long bytes_per_file;
static long               chunks;
static int                chunks_by_lines;
static int                elide_empty;
static long               suffix_length = 2;
static int                numeric_suffixes;

static const char* additional_suffix = "";
static int         verbose;

static char          alphabetic_suffix[64];
static unsigned long numeric_value;

static void reset_suffix(void) {
    if (numeric_suffixes) {
        numeric_value = 0;
    }
    else {
        memset(alphabetic_suffix, 'a', (size_t) suffix_length);

        alphabetic_suffix[suffix_length] = '\0';
    }
}

/* Returns -1 once every suffix of the configured width has been used. */
static int next_suffix(void) {
    if (numeric_suffixes) {
        ++numeric_value;

        char buffer[64];

        int length =
            snprintf(buffer, sizeof buffer, "%0*lu", (int) suffix_length, numeric_value);

        return length < 0 || (size_t) length > (size_t) suffix_length ? -1 : 0;
    }

    for (long index = suffix_length - 1; index >= 0; --index) {
        if (alphabetic_suffix[index] != 'z') {
            ++alphabetic_suffix[index];

            return 0;
        }

        alphabetic_suffix[index] = 'a';
    }

    return -1;
}

static int make_suffix_text(char* buffer, size_t capacity) {
    if (numeric_suffixes) {
        int length =
            snprintf(buffer, capacity, "%0*lu", (int) suffix_length, numeric_value);

        return length < 0 || (size_t) length != (size_t) suffix_length ? -1 : 0;
    }

    return snprintf(buffer, capacity, "%s%s", alphabetic_suffix, additional_suffix) >=
                   (int) capacity
               ? -1
               : 0;
}

static int open_output(const char* prefix, split_output* output) {
    char text[PATH_MAX];

    if (make_suffix_text(text, sizeof text) != 0)
        return cu_error("split", "output file suffixes exhausted");

    if (snprintf(output->path, sizeof output->path, "%s%s", prefix, text) >=
        (int) sizeof output->path)
        return cu_error("split", "output file name is too long");

    output->fd = open(output->path, O_WRONLY | O_CREAT | O_TRUNC, 0666);

    if (output->fd < 0) {
        char message[PATH_MAX + 64];

        snprintf(message, sizeof message, "%s: %s", output->path, strerror(errno));

        return cu_error("split", message);
    }

    if (verbose) {
        char message[PATH_MAX + 32];

        snprintf(message, sizeof message, "creating file '%s'\n", output->path);

        if (cu_write_all(CU_STDOUT, message, strlen(message)) < 0)
            return 1;
    }

    return 0;
}

static int start_output(const char* prefix, split_output* output, int* started) {
    if (*started && next_suffix() != 0)
        return cu_error("split", "output file suffixes exhausted");

    *started = 1;

    return open_output(prefix, output);
}

static int finish_output(split_output* output) {
    int status = 0;

    if (output->fd >= 0) {
        if (close(output->fd) != 0)
            status = 1;

        output->fd = -1;
    }

    return status;
}

static int split_lines(int fd, const char* prefix) {
    char buffer[4096];

    split_output output = {-1, ""};

    int                started = 0;
    int                status  = 0;
    unsigned long long count   = 0;

    for (;;) {
        long got = cu_read_some(fd, buffer, sizeof buffer);
        if (got < 0)
            return cu_error("split", "read error");

        if (got == 0)
            break;

        size_t start = 0;

        for (long index = 0; index < got; ++index) {
            if (buffer[index] != '\n')
                continue;

            ++count;

            if (count < lines_per_file)
                continue;

            if (output.fd < 0 && start_output(prefix, &output, &started) != 0)
                return 1;

            if (cu_write_all(output.fd, buffer + start, (size_t) index + 1 - start) < 0)
                return 1;

            status |= finish_output(&output);

            count = 0;
            start = (size_t) index + 1;
        }

        if (start < (size_t) got) {
            if (output.fd < 0 && start_output(prefix, &output, &started) != 0)
                return 1;

            if (cu_write_all(output.fd, buffer + start, (size_t) got - start) < 0)
                return 1;
        }
    }

    return status | finish_output(&output);
}

static int split_bytes(int fd, const char* prefix) {
    char buffer[4096];

    split_output output = {-1, ""};

    int                started   = 0;
    int                status    = 0;
    unsigned long long remaining = bytes_per_file;

    for (;;) {
        long got = cu_read_some(fd, buffer, sizeof buffer);
        if (got < 0)
            return cu_error("split", "read error");

        if (got == 0)
            break;

        size_t offset = 0;

        while (offset < (size_t) got) {
            if (output.fd < 0 && start_output(prefix, &output, &started) != 0)
                return 1;

            size_t available = (size_t) got - offset;

            size_t take = available < remaining ? available : (size_t) remaining;

            if (cu_write_all(output.fd, buffer + offset, take) < 0)
                return 1;

            offset += take;
            remaining -= take;

            if (remaining == 0) {
                status |= finish_output(&output);

                remaining = bytes_per_file;
            }
        }
    }

    return status | finish_output(&output);
}

static int split_chunks(int fd, const char* prefix) {
    char* data = NULL;

    size_t length = 0;

    if (cu_read_all(fd, &data, &length) != 0)
        return cu_error("split", "out of memory");

    int status = 0;

    int started = 0;

    if (chunks_by_lines) {
        size_t             position = 0;
        unsigned long long base     = length / (unsigned long long) chunks;
        unsigned long long extra    = length % (unsigned long long) chunks;

        for (long index = 0; index < chunks; ++index) {
            unsigned long long target = index + 1 == chunks
                                            ? length
                                            : base * (unsigned long long) (index + 1) +
                                                  ((unsigned long long) index + 1 < extra
                                                       ? (unsigned long long) index + 1
                                                       : extra);
            size_t             start  = position;

            while (position < length && position < target) {
                while (position < length && data[position] != '\n') {
                    ++position;
                }

                if (position < length)
                    ++position;
            }

            if (position != start || !elide_empty) {
                split_output output = {-1, ""};

                if (start_output(prefix, &output, &started) != 0 ||
                    cu_write_all(output.fd, data + start, position - start) < 0 ||
                    finish_output(&output) != 0) {
                    status = 1;

                    break;
                }
            }
        }
    }
    else {
        size_t base  = length / (size_t) chunks;
        size_t extra = length % (size_t) chunks;

        size_t offset = 0;

        for (long index = 0; index < chunks; ++index) {
            size_t take = base + ((size_t) index < extra ? 1 : 0);

            if (take != 0 || !elide_empty) {
                split_output output = {-1, ""};

                if (start_output(prefix, &output, &started) != 0 ||
                    cu_write_all(output.fd, data + offset, take) < 0 ||
                    finish_output(&output) != 0) {
                    status = 1;

                    break;
                }
            }

            offset += take;
        }
    }

    free(data);

    return status;
}

static int parse_size(const char* text, unsigned long long* value) {
    char* end = NULL;

    unsigned long long number = strtoull(text, &end, 10);

    if (end == text)
        return -1;

    unsigned long long multiplier = 1;

    switch (*end) {
    case 'b':
        multiplier = 512;

        ++end;

        break;
    case 'k':
    case 'K':
        multiplier = 1024;

        ++end;

        break;
    case 'm':
    case 'M':
        multiplier = 1024 * 1024;

        ++end;

        break;
    case 'g':
    case 'G':
        multiplier = 1024 * 1024 * 1024;

        ++end;

        break;
    }

    if (*end != '\0')
        return -1;

    *value = number * multiplier;

    return 0;
}

static int parse_chunks(const char* text) {
    const char* number = text;

    chunks_by_lines = 0;

    if (text[0] == 'l' && text[1] == '/') {
        chunks_by_lines = 1;
        number          = text + 2;
    }
    else if (strchr(text, '/') != NULL) {
        return -1;
    }

    char* end = NULL;

    long value = strtol(number, &end, 10);

    if (end == number || *end != '\0' || value <= 0)
        return -1;

    chunks = value;

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', "suffix-length", "N", "use suffixes of length N"},
        {'b', "bytes", "SIZE", "put SIZE bytes per output file"},
        {'d', "numeric-suffixes", NULL, "use numeric suffixes instead of alphabetic"},
        {'e', "elide-empty-files", NULL, "do not generate empty output files with '-n'"},
        {'l', "lines", "NUMBER", "put NUMBER lines per output file"},
        {'n', "number", "CHUNKS", "generate CHUNKS output files; see below"},
        {0, "additional-suffix", "SUFFIX", "add an extra SUFFIX to file names"},
        {0, "verbose", NULL, "print a diagnostic just before each output file is opened"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "split", "[OPTION]... [FILE [PREFIX]]",
        "Output pieces of FILE to PREFIXaa, PREFIXab, ...; default size is 1000\n"
        "lines, and default PREFIX is 'x'.\n"
        "With no FILE, or when FILE is -, read standard input.\n"
        "\n"
        "CHUNKS may be:\n"
        "  N       split into N files based on size of input\n"
        "  l/N     split into N files without splitting lines",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("split", "[OPTION]... [FILE [PREFIX]]");

    return 1;
}

int main(int argc, char** argv) {
    mode              = MODE_LINES;
    lines_per_file    = 1000;
    bytes_per_file    = 0;
    chunks            = 0;
    chunks_by_lines   = 0;
    elide_empty       = 0;
    suffix_length     = 2;
    numeric_suffixes  = 0;
    additional_suffix = "";
    verbose           = 0;

    static const struct option long_options[] = {
        {"suffix-length", required_argument, NULL, 'a'},
        {"bytes", required_argument, NULL, 'b'},
        {"numeric-suffixes", no_argument, NULL, 'd'},
        {"elide-empty-files", no_argument, NULL, 'e'},
        {"lines", required_argument, NULL, 'l'},
        {"number", required_argument, NULL, 'n'},
        {"additional-suffix", required_argument, NULL, 1000},
        {"verbose", no_argument, NULL, 1001},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "a:b:del:n:hV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "a:b:del:n:hV", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            suffix_length = strtol(optarg, NULL, 10);
            if (suffix_length <= 0)
                return cu_error("split", "invalid suffix length");

            break;
        case 'b':
            if (parse_size(optarg, &bytes_per_file) != 0)
                return cu_error("split", "invalid number of bytes");

            mode = MODE_BYTES;

            break;
        case 'd':
            numeric_suffixes = 1;

            break;
        case 'e':
            elide_empty = 1;

            break;
        case 'l':
            lines_per_file = strtoull(optarg, NULL, 10);
            if (lines_per_file == 0)
                return cu_error("split", "invalid number of lines");

            mode = MODE_LINES;

            break;
        case 'n':
            if (parse_chunks(optarg) != 0)
                return cu_error("split", "invalid number of chunks");

            mode = MODE_CHUNKS;

            break;
        case 1000:
            additional_suffix = optarg;

            break;
        case 1001:
            verbose = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("split");
        default:
            return usage();
        }
    }

    if (argc - optind > 2)
        return usage();

    const char* input_path = optind < argc ? argv[optind] : "-";
    const char* prefix     = optind + 1 < argc ? argv[optind + 1] : "x";

    int input = strcmp(input_path, "-") == 0 ? CU_STDIN : open(input_path, O_RDONLY);

    if (input < 0) {
        char message[256];

        snprintf(message, sizeof message, "%s: %s", input_path, strerror(errno));

        return cu_error("split", message);
    }

    reset_suffix();

    int status;

    if (mode == MODE_BYTES)
        status = split_bytes(input, prefix);
    else if (mode == MODE_CHUNKS)
        status = split_chunks(input, prefix);
    else
        status = split_lines(input, prefix);

    if (input != CU_STDIN)
        status |= cu_close(input, "split", input_path) != 0 ? 1 : 0;

    return status;
}
