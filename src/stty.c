#include "common.h"
#include <sys/ioctl.h>

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <termios.h>

/*
 * stty - display or change terminal line settings.
 *
 * A practical subset of the POSIX/GNU interface: every flag, control
 * character and speed the Astia tty understands, the usual composite
 * modes (raw/cooked/cbreak/sane/parity/cs5..cs8/pass8), window rows and
 * columns, -a and -g output, and -g input.  Options the kernel has no
 * notion of (crtscts, cmspar, ...) are not silently accepted.
 */

enum flag_field { FIELD_IFLAG, FIELD_OFLAG, FIELD_CFLAG, FIELD_LFLAG };

typedef struct {
    const char* name;
    int         field;
    tcflag_t    bit;
} flag_spec;

static const flag_spec flags[] = {
    {"ignbrk", FIELD_IFLAG, IGNBRK},   {"brkint", FIELD_IFLAG, BRKINT},
    {"ignpar", FIELD_IFLAG, IGNPAR},   {"parmrk", FIELD_IFLAG, PARMRK},
    {"inpck", FIELD_IFLAG, INPCK},     {"istrip", FIELD_IFLAG, ISTRIP},
    {"inlcr", FIELD_IFLAG, INLCR},     {"igncr", FIELD_IFLAG, IGNCR},
    {"icrnl", FIELD_IFLAG, ICRNL},     {"iuclc", FIELD_IFLAG, IUCLC},
    {"ixon", FIELD_IFLAG, IXON},       {"ixany", FIELD_IFLAG, IXANY},
    {"ixoff", FIELD_IFLAG, IXOFF},     {"imaxbel", FIELD_IFLAG, IMAXBEL},
    {"iutf8", FIELD_IFLAG, IUTF8},

    {"opost", FIELD_OFLAG, OPOST},     {"olcuc", FIELD_OFLAG, OLCUC},
    {"onlcr", FIELD_OFLAG, ONLCR},     {"ocrnl", FIELD_OFLAG, OCRNL},
    {"onocr", FIELD_OFLAG, ONOCR},     {"onlret", FIELD_OFLAG, ONLRET},

    {"cs5", FIELD_CFLAG, CS5},         {"cs6", FIELD_CFLAG, CS6},
    {"cs7", FIELD_CFLAG, CS7},         {"cs8", FIELD_CFLAG, CS8},
    {"cstopb", FIELD_CFLAG, CSTOPB},   {"cread", FIELD_CFLAG, CREAD},
    {"parenb", FIELD_CFLAG, PARENB},   {"parodd", FIELD_CFLAG, PARODD},
    {"hupcl", FIELD_CFLAG, HUPCL},     {"clocal", FIELD_CFLAG, CLOCAL},

    {"isig", FIELD_LFLAG, ISIG},       {"icanon", FIELD_LFLAG, ICANON},
    {"xcase", FIELD_LFLAG, XCASE},     {"echo", FIELD_LFLAG, ECHO},
    {"echoe", FIELD_LFLAG, ECHOE},     {"echok", FIELD_LFLAG, ECHOK},
    {"echonl", FIELD_LFLAG, ECHONL},   {"noflsh", FIELD_LFLAG, NOFLSH},
    {"tostop", FIELD_LFLAG, TOSTOP},   {"echoctl", FIELD_LFLAG, ECHOCTL},
    {"echoprt", FIELD_LFLAG, ECHOPRT}, {"echoke", FIELD_LFLAG, ECHOKE},
    {"pendin", FIELD_LFLAG, PENDIN},   {"iexten", FIELD_LFLAG, IEXTEN},
};

typedef struct {
    const char* name;
    int         index;
} cc_spec;

static const cc_spec control_chars[] = {
    {"intr", VINTR},     {"quit", VQUIT},   {"erase", VERASE},     {"kill", VKILL},
    {"eof", VEOF},       {"eol", VEOL},     {"eol2", VEOL2},       {"swtch", VSWTC},
    {"start", VSTART},   {"stop", VSTOP},   {"susp", VSUSP},       {"rprnt", VREPRINT},
    {"werase", VWERASE}, {"lnext", VLNEXT}, {"discard", VDISCARD}, {"min", VMIN},
    {"time", VTIME},
};

typedef struct {
    unsigned int baud;
    speed_t      index;
} speed_spec;

static const speed_spec speeds[] = {
    {0, B0},         {50, B50},       {75, B75},         {110, B110},   {134, B134},
    {150, B150},     {200, B200},     {300, B300},       {600, B600},   {1200, B1200},
    {1800, B1800},   {2400, B2400},   {4800, B4800},     {9600, B9600}, {19200, B19200},
    {38400, B38400}, {57600, B57600}, {115200, B115200},
};

static int            terminal_fd = STDIN_FILENO;
static struct termios settings;
static int            changed;

static tcflag_t* field_of(struct termios* value, int field) {
    switch (field) {
    case FIELD_IFLAG:
        return &value->c_iflag;
    case FIELD_OFLAG:
        return &value->c_oflag;
    case FIELD_CFLAG:
        return &value->c_cflag;
    default:
        return &value->c_lflag;
    }
}

static const char* field_name(int field) {
    switch (field) {
    case FIELD_IFLAG:
        return "iflag";
    case FIELD_OFLAG:
        return "oflag";
    case FIELD_CFLAG:
        return "cflag";
    default:
        return "lflag";
    }
}

static speed_t speed_index(unsigned int baud) {
    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; ++i) {
        if (speeds[i].baud == baud)
            return speeds[i].index;
    }

    return (speed_t) -1;
}

static unsigned int speed_baud(speed_t index) {
    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; ++i) {
        if (speeds[i].index == index)
            return speeds[i].baud;
    }

    return 0;
}

static int report(const char* name, const char* what) {
    char detail[256];

    snprintf(detail, sizeof detail, "%s: %s", what, strerror(errno));

    return cu_error(name, detail);
}

static void print_control_char(unsigned char value) {
    if (value == _POSIX_VDISABLE) {
        fputs("<undef>", stdout);

        return;
    }

    if (value < 32) {
        printf("^%c", value + '@');

        return;
    }

    if (value == 127) {
        fputs("^?", stdout);

        return;
    }

    putchar(value);
}

static int parse_control_char(const char* text, unsigned char* out) {
    if (text == NULL)
        return -1;

    if (strcmp(text, "undef") == 0 || strcmp(text, "-") == 0) {
        *out = _POSIX_VDISABLE;

        return 0;
    }

    if (text[0] == '^') {
        if (text[1] == '\0') {
            *out = 0x1c;

            return 0;
        }

        if (text[2] != '\0')
            return -1;

        *out = text[1] == '?' ? 127 : (unsigned char) (text[1] & 0x1f);

        return 0;
    }

    if (text[0] >= '0' && text[0] <= '9') {
        char* end = NULL;

        long number = strtol(text, &end, 0);

        if (end == text || *end != '\0' || number < 0 || number > 255)
            return -1;

        *out = (unsigned char) number;

        return 0;
    }

    if (text[1] != '\0')
        return -1;

    *out = (unsigned char) text[0];

    return 0;
}

static tcflag_t flag_mask(const flag_spec* spec) {
    return spec->bit == CS5 || spec->bit == CS6 || spec->bit == CS7 || spec->bit == CS8
               ? CSIZE
               : spec->bit;
}

static void show_flags(int field) {
    const tcflag_t value = *field_of(&settings, field);

    int first = 1;

    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
        if (flags[i].field != field)
            continue;

        const tcflag_t mask = flag_mask(&flags[i]);

        if (mask == CSIZE && (value & CSIZE) != flags[i].bit)
            continue;

        if (!first)
            putchar(' ');

        if ((value & mask) != flags[i].bit)
            putchar('-');

        fputs(flags[i].name, stdout);

        first = 0;
    }
}

static void show_control_chars(void) {
    for (size_t i = 0; i < sizeof control_chars / sizeof control_chars[0]; ++i) {
        printf("%s = ", control_chars[i].name);
        print_control_char(settings.c_cc[control_chars[i].index]);
        fputs("; ", stdout);
    }

    putchar('\n');
}

static void show_all(void) {
    struct winsize window = {0};

    printf("speed %u baud;", speed_baud(cfgetospeed(&settings)));

    if (ioctl(terminal_fd, TIOCGWINSZ, &window) == 0)
        printf(" rows %u; columns %u;", window.ws_row, window.ws_col);

    printf(" line %u;\n", settings.c_line);

    show_control_chars();

    for (int field = FIELD_CFLAG; field >= FIELD_IFLAG; --field) {
        printf("%s: ", field_name(field));
        show_flags(field);
        putchar('\n');
    }
}

static void show_saved(void) {
    printf("%x:%x:%x:%x:%x:%x:", settings.c_iflag, settings.c_oflag, settings.c_cflag,
           settings.c_lflag, cfgetispeed(&settings), cfgetospeed(&settings));

    for (int i = 0; i < NCCS; ++i) {
        printf("%s%x", i == 0 ? "" : ":", settings.c_cc[i]);
    }

    putchar('\n');
}

static void show_default(void) {
    printf("speed %u baud; line %u;\n", speed_baud(cfgetospeed(&settings)),
           settings.c_line);

    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
        if ((*field_of(&settings, flags[i].field) & flags[i].bit) == 0)
            printf("-%s ", flags[i].name);
    }

    putchar('\n');
}

static int apply_saved(const char* text) {
    enum { SAVED_FIELDS = 6 + NCCS };

    unsigned long values[SAVED_FIELDS];

    const char* cursor = text;

    int used = 0;

    while (used < SAVED_FIELDS && *cursor != '\0') {
        char* end = NULL;

        values[used] = strtoul(cursor, &end, 16);

        if (end == cursor)
            return -1;

        ++used;

        cursor = *end == ':' ? end + 1 : end;
    }

    if (*cursor != '\0' || used != SAVED_FIELDS)
        return -1;

    settings.c_iflag = (tcflag_t) values[0];
    settings.c_oflag = (tcflag_t) values[1];
    settings.c_cflag = (tcflag_t) values[2];
    settings.c_lflag = (tcflag_t) values[3];

    (void) cfsetispeed(&settings, (speed_t) values[4]);
    (void) cfsetospeed(&settings, (speed_t) values[5]);

    for (int i = 0; i < NCCS; ++i) {
        settings.c_cc[i] = (unsigned char) values[6 + i];
    }

    changed = 1;

    return 0;
}

static void make_sane(void) {
    settings.c_iflag = ICRNL | IXON;
    settings.c_oflag = OPOST | ONLCR;
    settings.c_cflag = CREAD | CS8;
    settings.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE;
    settings.c_line  = 0;

    for (int i = 0; i < NCCS; ++i) {
        settings.c_cc[i] = _POSIX_VDISABLE;
    }

    settings.c_cc[VINTR]  = 3;
    settings.c_cc[VQUIT]  = 28;
    settings.c_cc[VERASE] = 127;
    settings.c_cc[VKILL]  = 21;
    settings.c_cc[VEOF]   = 4;
    settings.c_cc[VSTART] = 17;
    settings.c_cc[VSTOP]  = 19;
    settings.c_cc[VSUSP]  = 26;
    settings.c_cc[VMIN]   = 1;
    settings.c_cc[VTIME]  = 0;

    (void) cfsetispeed(&settings, B38400);
    (void) cfsetospeed(&settings, B38400);
}

static int set_speed(const char* text) {
    char* end = NULL;

    unsigned long baud = strtoul(text, &end, 10);

    if (end == text || *end != '\0')
        return -1;

    const speed_t index = speed_index((unsigned int) baud);

    if (index == (speed_t) -1)
        return -1;

    (void) cfsetispeed(&settings, index);
    (void) cfsetospeed(&settings, index);

    changed = 1;

    return 0;
}

static int set_window(const char* name, const char* value) {
    struct winsize window = {0};

    (void) ioctl(terminal_fd, TIOCGWINSZ, &window);

    char* end = NULL;

    long number = strtol(value, &end, 10);

    if (end == value || *end != '\0' || number < 0 || number > 65535)
        return -1;

    if (strcmp(name, "rows") == 0)
        window.ws_row = (unsigned short) number;
    else
        window.ws_col = (unsigned short) number;

    return ioctl(terminal_fd, TIOCSWINSZ, &window) == 0 ? 0 : -1;
}

/* Apply one setting word; returns 1 when it consumed the following argument. */
static int apply_setting(const char* word, const char* next) {
    int clear = 0;

    const char* name = word;

    if (name[0] == '-') {
        clear = 1;

        ++name;
    }

    if (strcmp(name, "raw") == 0) {
        if (clear) {
            make_sane();
        }
        else {
            cfmakeraw(&settings);

            settings.c_cc[VMIN]  = 1;
            settings.c_cc[VTIME] = 0;
        }

        changed = 1;

        return 0;
    }

    if (strcmp(name, "sane") == 0) {
        if (clear)
            cfmakeraw(&settings);
        else
            make_sane();

        changed = 1;

        return 0;
    }

    if (strcmp(name, "cbreak") == 0) {
        settings.c_lflag &= (tcflag_t) ~ICANON;
        settings.c_cc[VMIN]  = 1;
        settings.c_cc[VTIME] = 0;
        changed              = 1;

        return 0;
    }

    if (strcmp(name, "evenp") == 0 || strcmp(name, "parity") == 0) {
        settings.c_cflag &= (tcflag_t) ~(CSIZE | PARODD);
        settings.c_cflag |= CS7;

        if (clear)
            settings.c_cflag &= (tcflag_t) ~PARENB;
        else
            settings.c_cflag |= PARENB;

        changed = 1;

        return 0;
    }

    if (strcmp(name, "oddp") == 0) {
        settings.c_cflag &= (tcflag_t) ~CSIZE;
        settings.c_cflag |= CS7 | PARODD;

        if (clear)
            settings.c_cflag &= (tcflag_t) ~(PARENB | PARODD);
        else
            settings.c_cflag |= PARENB;

        changed = 1;

        return 0;
    }

    if (strcmp(name, "pass8") == 0) {
        settings.c_cflag &= (tcflag_t) ~(CSIZE | PARENB);
        settings.c_cflag |= CS8;
        settings.c_iflag &= (tcflag_t) ~ISTRIP;
        changed = 1;

        return 0;
    }

    if (strcmp(name, "rows") == 0 || strcmp(name, "cols") == 0 ||
        strcmp(name, "columns") == 0) {
        if (next == NULL || set_window(name, next) != 0)
            return -1;

        return 1;
    }

    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
        if (strcmp(flags[i].name, name) != 0)
            continue;

        tcflag_t*      target = field_of(&settings, flags[i].field);
        const tcflag_t mask   = flag_mask(&flags[i]);

        if (clear)
            *target &= (tcflag_t) ~mask;
        else
            *target = (*target & (tcflag_t) ~mask) | flags[i].bit;

        changed = 1;

        return 0;
    }

    for (size_t i = 0; i < sizeof control_chars / sizeof control_chars[0]; ++i) {
        if (strcmp(control_chars[i].name, name) != 0)
            continue;

        unsigned char value = 0;

        if (clear)
            value = _POSIX_VDISABLE;
        else if (next == NULL || parse_control_char(next, &value) != 0)
            return -1;

        settings.c_cc[control_chars[i].index] = value;
        changed                               = 1;

        return clear ? 0 : 1;
    }

    if (name[0] >= '0' && name[0] <= '9')
        return set_speed(name) == 0 ? 0 : -1;

    return -1;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', NULL, NULL, "show every setting"},
        {'g', NULL, NULL, "show settings in a form stty can read back"},
        {'F', "file", "DEVICE", "operate on DEVICE instead of standard input"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("stty", "[-a|-g] [-F DEVICE] [SETTING]...",
                           "Display or change terminal line settings.\n"
                           "SETTING is a flag (echo, -icanon), a composite mode "
                           "(raw, sane, cs8), a control\ncharacter (erase ^?), a "
                           "speed (9600) or a window size (rows N).",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"all", no_argument, NULL, 'a'},        {"save", no_argument, NULL, 'g'},
        {"file", required_argument, NULL, 'F'}, {"help", no_argument, NULL, 1001},
        {"version", no_argument, NULL, 1002},   {NULL, 0, NULL, 0},
    };

    int show  = 0;
    int saved = 0;
    int option;

    const char* device = NULL;

    while ((option = getopt_long(argc, argv, "agF:", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            show = 1;

            break;
        case 'g':
            saved = 1;

            break;
        case 'F':
            device = optarg;

            break;
        case 1001:
            return print_help();
        case 1002:
            return cu_tool_version("stty");
        default:
            cu_try_help("stty");

            return EXIT_FAILURE;
        }
    }

    if (device != NULL) {
        terminal_fd = open(device, O_RDWR);
        if (terminal_fd < 0)
            return report("stty", device);
    }

    if (tcgetattr(terminal_fd, &settings) != 0)
        return report("stty", "standard input");

    if (optind == argc) {
        if (saved)
            show_saved();
        else if (show)
            show_all();
        else
            show_default();

        return EXIT_SUCCESS;
    }

    for (int i = optind; i < argc; ++i) {
        if (!show && !saved && strchr(argv[i], ':') != NULL && apply_saved(argv[i]) == 0)
            continue;

        const char* next = i + 1 < argc ? argv[i + 1] : NULL;

        const int used = apply_setting(argv[i], next);

        if (used < 0) {
            char detail[128];

            snprintf(detail, sizeof detail, "invalid setting '%s'", argv[i]);

            return cu_error("stty", detail);
        }

        i += used;
    }

    if (changed && tcsetattr(terminal_fd, TCSANOW, &settings) != 0)
        return report("stty", "standard input");

    if (saved)
        show_saved();
    else if (show)
        show_all();

    return EXIT_SUCCESS;
}
