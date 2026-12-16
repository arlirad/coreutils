#include "common.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <time.h>

static int         quiet;
static int         make_directory;
static int         dry_run;
static int         tmpdir_given;
static int         use_tmpdir;
static const char* tmpdir_argument;
static const char* suffix = "";

static unsigned long long random_state;

static unsigned long long next_random(void) {
    random_state ^= random_state >> 12;
    random_state ^= random_state << 25;
    random_state ^= random_state >> 27;

    return random_state * 2685821657736338717ULL;
}

static void seed_random(void) {
    struct timespec now = {0, 0};

    (void) clock_gettime(CLOCK_REALTIME, &now);

    random_state = (unsigned long long) getpid() * 0x9e3779b97f4a7c15ULL ^
                   (unsigned long long) now.tv_sec * 0xbf58476d1ce4e5b9ULL ^
                   (unsigned long long) now.tv_nsec ^ 0x94d049bb133111ebULL;
    if (random_state == 0)
        random_state = 0x2545f4914f6cdd1dULL;
}

static char random_character(void) {
    static const char alphabet[] =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

    return alphabet[next_random() % (sizeof alphabet - 1)];
}

static int print_help(void) {
    static const cu_option options[] = {
        {'d', "directory", NULL, "make a directory instead of a file"},
        {'q', "quiet", NULL, "suppress diagnostics about failed creation"},
        {'u', "dry-run", NULL, "do not create anything; merely print a name (unsafe)"},
        {'p', "tmpdir", "[=DIR]",
         "interpret TEMPLATE relative to DIR; if DIR is not\n"
         "                          specified, use $TMPDIR if set, else /tmp"},
        {'t', NULL, NULL, "interpret TEMPLATE as relative to $TMPDIR (deprecated)"},
        {0, "suffix", "SUFFIX",
         "append SUFFIX to TEMPLATE; SUFFIX must not\n"
         "                          contain a /"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("mktemp", "[OPTION]... [TEMPLATE]",
                           "Create a temporary file or directory, safely, and print its "
                           "name.\nTEMPLATE must contain at least 3 consecutive 'X's in "
                           "the last component.\nIf TEMPLATE is not specified, use "
                           "tmp.XXXXXXXXXX, and --tmpdir is implied.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    return cu_usage("mktemp", "[OPTION]... [TEMPLATE]");
}

static int failure(const char* template_name, const char* detail) {
    if (quiet)
        return 1;

    char message[PATH_MAX + 128];

    snprintf(message, sizeof message, "failed to create %s via template '%s': %s",
             make_directory ? "directory" : "file", template_name, detail);

    return cu_error("mktemp", message);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"directory", no_argument, NULL, 'd'},
        {"quiet", no_argument, NULL, 'q'},
        {"dry-run", no_argument, NULL, 'u'},
        {"tmpdir", optional_argument, NULL, 'p'},
        {"suffix", required_argument, NULL, 1000},
        {"help", no_argument, NULL, 1001},
        {"version", no_argument, NULL, 1002},
        {NULL, 0, NULL, 0},
    };

    quiet           = 0;
    make_directory  = 0;
    dry_run         = 0;
    tmpdir_given    = 0;
    use_tmpdir      = 0;
    tmpdir_argument = NULL;
    suffix          = "";

    optind = 0;

    cu_permute_arguments(argc, argv, "dqup::t", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "dqup::t", long_options, NULL)) != -1) {
        switch (option) {
        case 'd':
            make_directory = 1;

            break;
        case 'q':
            quiet = 1;

            break;
        case 'u':
            dry_run = 1;

            break;
        case 'p':
            tmpdir_given = 1;

            if (optarg != NULL)
                tmpdir_argument = optarg;
            else if (optind < argc)
                tmpdir_argument = argv[optind++];
            else
                tmpdir_argument = NULL;

            break;
        case 't':
            use_tmpdir = 1;

            break;
        case 1000:
            suffix = optarg;

            if (strchr(suffix, '/') != NULL)
                return cu_error("mktemp", "invalid suffix");

            break;
        case 1001:
            return print_help();
        case 1002:
            return cu_tool_version("mktemp");
        default:
            return usage();
        }
    }

    if (argc - optind > 1)
        return usage();

    const char* operand = optind < argc ? argv[optind] : NULL;

    char path[PATH_MAX];

    const char* directory = NULL;

    if (tmpdir_given)
        directory = tmpdir_argument;
    else if (use_tmpdir)
        directory = getenv("TMPDIR");

    if (directory == NULL && operand == NULL)
        directory = getenv("TMPDIR");

    if (directory == NULL || directory[0] == '\0')
        directory = tmpdir_given || use_tmpdir || operand == NULL ? "/tmp" : NULL;

    const char* template_name = operand != NULL ? operand : "tmp.XXXXXXXXXX";

    int length = directory != NULL
                     ? snprintf(path, sizeof path, "%s/%s", directory, template_name)
                     : snprintf(path, sizeof path, "%s", template_name);

    if (length < 0 || (size_t) length >= sizeof path)
        return failure(template_name, strerror(ENAMETOOLONG));

    size_t path_length = (size_t) length;
    size_t run         = 0;

    while (run < path_length && path[path_length - run - 1] == 'X') {
        ++run;
    }

    if (run < 3)
        return failure(template_name, "too few X's in template");

    if (path_length + strlen(suffix) >= sizeof path)
        return failure(template_name, strerror(ENAMETOOLONG));

    size_t suffix_offset = path_length;

    memcpy(path + path_length, suffix, strlen(suffix) + 1);

    seed_random();

    for (int attempt = 0; attempt < 100; ++attempt) {
        for (size_t index = 0; index < run; ++index) {
            path[suffix_offset - run + index] = random_character();
        }

        if (dry_run) {
            struct stat info;

            if (lstat(path, &info) != 0 && errno == ENOENT)
                return cu_puts(path) < 0 || cu_puts("\n") < 0;

            continue;
        }

        if (make_directory) {
            if (mkdir(path, 0700) == 0)
                return cu_puts(path) < 0 || cu_puts("\n") < 0;

            if (errno != EEXIST)
                return failure(template_name, strerror(errno));

            continue;
        }

        int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            if (close(fd) != 0)
                return failure(template_name, strerror(errno));

            return cu_puts(path) < 0 || cu_puts("\n") < 0;
        }

        if (errno != EEXIST)
            return failure(template_name, strerror(errno));
    }

    return failure(template_name, strerror(EEXIST));
}
