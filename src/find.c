#include <astia/utils/mode.h>

#include "common.h"
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef enum { follow_never, follow_command_line, follow_always } follow_mode;

typedef struct {
    DIR*        directory;
    char*       path;
    char*       resolved;
    size_t      depth;
    struct stat info;
    int         followed;
} find_frame;

typedef struct {
    const char*        path;
    const char*        name;
    const struct stat* info;
    size_t             depth;
} find_entry;

enum find_operator { OP_AND, OP_OR, OP_NOT, OP_LEAF };

enum find_leaf {
    LEAF_TRUE,
    LEAF_FALSE,
    LEAF_NAME,
    LEAF_INAME,
    LEAF_PATH,
    LEAF_IPATH,
    LEAF_TYPE,
    LEAF_SIZE,
    LEAF_MTIME,
    LEAF_MMIN,
    LEAF_NEWER,
    LEAF_EMPTY,
    LEAF_PERM,
    LEAF_USER,
    LEAF_GROUP,
    LEAF_INUM,
    LEAF_LINKS,
    LEAF_READABLE,
    LEAF_WRITABLE,
    LEAF_EXECUTABLE,
    LEAF_SAMEFILE,
    LEAF_PRINT,
    LEAF_PRINT0,
    LEAF_EXEC,
    LEAF_DELETE,
    LEAF_PRUNE,
    LEAF_QUIT,
};

typedef struct find_node {
    int               op;
    struct find_node* left;
    struct find_node* right;

    int         leaf;
    const char* text;
    long        number;
    int         comparison; /* -1 less than, 0 exact, 1 greater than */
    mode_t      mode;
    int         mode_kind; /* 0 exact, 1 all bits, 2 any bits */
    long        unit;
    ino_t       inode;
    dev_t       device;
    uid_t       user;
    gid_t       group;
    struct stat reference;
    char**      command;
    int         command_argc;
} find_node;

static int prune_requested;
static int quit_requested;
static int error_seen;
static int depth_first;
static int found_action;

static const char* find_base_name(const char* path) {
    const char* end = path + strlen(path);

    while (end != path && end[-1] == '/') {
        --end;
    }

    while (end != path && end[-1] != '/') {
        --end;
    }

    return end;
}

static dev_t walk_root_device;

static int is_ancestor(const cu_stack* frames, const char* resolved) {
    const find_frame* items = (const find_frame*) frames->items;

    for (size_t index = 0; index < frames->count; ++index) {
        if (items[index].resolved != 0 && strcmp(items[index].resolved, resolved) == 0)
            return 1;
    }

    return 0;
}

static void close_find_frame(find_frame* frame) {
    closedir(frame->directory);
    free(frame->path);
    free(frame->resolved);

    frame->path     = 0;
    frame->resolved = 0;
}

static int case_fold(const char* text, char* buffer, size_t capacity) {
    size_t length = strlen(text);

    if (length + 1 > capacity)
        return -1;

    for (size_t index = 0; index <= length; ++index) {
        unsigned char value = (unsigned char) text[index];

        buffer[index] = (char) (value >= 'A' && value <= 'Z' ? value - 'A' + 'a' : value);
    }

    return 0;
}

static int glob_match(const char* pattern, const char* text, int insensitive) {
    if (!insensitive)
        return fnmatch(pattern, text, 0) == 0;

    char folded_pattern[PATH_MAX];
    char folded_text[PATH_MAX];

    if (case_fold(pattern, folded_pattern, sizeof folded_pattern) != 0 ||
        case_fold(text, folded_text, sizeof folded_text) != 0)
        return 0;

    return fnmatch(folded_pattern, folded_text, 0) == 0;
}

static int compare_number(long value, const find_node* node) {
    switch (node->comparison) {
    case -1:
        return value < node->number;
    case 1:
        return value > node->number;
    default:
        return value == node->number;
    }
}

static int entry_is_empty(const find_entry* entry) {
    if (S_ISREG(entry->info->st_mode))
        return entry->info->st_size == 0;

    if (!S_ISDIR(entry->info->st_mode))
        return 0;

    DIR* directory = opendir(entry->path);
    if (directory == 0)
        return 0;

    int empty = 1;

    struct dirent* item;

    while ((item = readdir(directory)) != 0) {
        if (strcmp(item->d_name, ".") != 0 && strcmp(item->d_name, "..") != 0) {
            empty = 0;

            break;
        }
    }

    closedir(directory);

    return empty;
}

static int mode_matches(mode_t actual, const find_node* node) {
    actual &= 07777;

    if (node->mode_kind == 1)
        return (actual & node->mode) == node->mode;

    if (node->mode_kind == 2)
        return (actual & node->mode) != 0;

    return actual == node->mode;
}

static void print_entry(const find_entry* entry, char terminator) {
    cu_puts(entry->path);
    cu_write_all(CU_STDOUT, &terminator, 1);
}

static int run_command(const find_node* node, const find_entry* entry) {
    pid_t child = fork();
    if (child < 0)
        return 0;

    if (child == 0) {
        char** arguments = malloc((size_t) (node->command_argc + 1) * sizeof(char*));
        if (arguments == 0)
            _exit(127);

        for (int index = 0; index < node->command_argc; ++index) {
            if (strcmp(node->command[index], "{}") == 0)
                arguments[index] = (char*) entry->path;
            else
                arguments[index] = node->command[index];
        }

        arguments[node->command_argc] = 0;

        execvp(arguments[0], arguments);

        _exit(127);
    }

    int status = 0;

    if (waitpid(child, &status, 0) != child)
        return 0;

    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int evaluate_leaf(const find_node* node, const find_entry* entry) {
    switch (node->leaf) {
    case LEAF_TRUE:
        return 1;
    case LEAF_FALSE:
        return 0;
    case LEAF_NAME:
        return glob_match(node->text, entry->name, 0);
    case LEAF_INAME:
        return glob_match(node->text, entry->name, 1);
    case LEAF_PATH:
        return glob_match(node->text, entry->path, 0);
    case LEAF_IPATH:
        return glob_match(node->text, entry->path, 1);
    case LEAF_TYPE: {
        const mode_t mode = entry->info->st_mode;

        switch (node->text[0]) {
        case 'b':
            return S_ISBLK(mode);
        case 'c':
            return S_ISCHR(mode);
        case 'd':
            return S_ISDIR(mode);
        case 'p':
            return S_ISFIFO(mode);
        case 'f':
            return S_ISREG(mode);
        case 'l':
            return S_ISLNK(mode);
        case 's':
            return S_ISSOCK(mode);
        default:
            return 0;
        }
    }
    case LEAF_SIZE:
        return compare_number((long) (((unsigned long) entry->info->st_size +
                                       (unsigned long) node->unit - 1) /
                                      (unsigned long) node->unit),
                              node);
    case LEAF_MTIME:
    case LEAF_MMIN: {
        struct timespec now;

        if (clock_gettime(CLOCK_REALTIME, &now) < 0)
            return 0;

        long seconds = (long) now.tv_sec - (long) entry->info->st_mtim.tv_sec;
        long unit    = node->leaf == LEAF_MTIME ? 86400 : 60;

        if (seconds < 0)
            seconds = 0;

        return compare_number(seconds / unit, node);
    }
    case LEAF_NEWER:
        return entry->info->st_mtim.tv_sec > node->reference.st_mtim.tv_sec ||
               (entry->info->st_mtim.tv_sec == node->reference.st_mtim.tv_sec &&
                entry->info->st_mtim.tv_nsec > node->reference.st_mtim.tv_nsec);
    case LEAF_EMPTY:
        return entry_is_empty(entry);
    case LEAF_PERM:
        return mode_matches(entry->info->st_mode, node);
    case LEAF_USER:
        return entry->info->st_uid == node->user;
    case LEAF_GROUP:
        return entry->info->st_gid == node->group;
    case LEAF_INUM:
        return compare_number((long) entry->info->st_ino, node);
    case LEAF_LINKS:
        return compare_number((long) entry->info->st_nlink, node);
    case LEAF_READABLE:
        return access(entry->path, R_OK) == 0;
    case LEAF_WRITABLE:
        return access(entry->path, W_OK) == 0;
    case LEAF_EXECUTABLE:
        return access(entry->path, X_OK) == 0;
    case LEAF_SAMEFILE:
        return entry->info->st_ino == node->inode && entry->info->st_dev == node->device;
    case LEAF_PRINT:
        print_entry(entry, '\n');

        return 1;
    case LEAF_PRINT0:
        print_entry(entry, '\0');

        return 1;
    case LEAF_EXEC:
        return run_command(node, entry);
    case LEAF_DELETE: {
        int status =
            S_ISDIR(entry->info->st_mode) ? rmdir(entry->path) : unlink(entry->path);
        if (status != 0) {
            cu_error("find", entry->path);

            error_seen = 1;

            return 0;
        }

        return 1;
    }
    case LEAF_PRUNE:
        prune_requested = 1;

        return 1;
    case LEAF_QUIT:
        quit_requested = 1;

        return 1;
    }

    return 0;
}

static int evaluate(const find_node* node, const find_entry* entry) {
    if (node == 0)
        return 1;

    switch (node->op) {
    case OP_AND:
        return evaluate(node->left, entry) && evaluate(node->right, entry);
    case OP_OR:
        return evaluate(node->left, entry) || evaluate(node->right, entry);
    case OP_NOT:
        return !evaluate(node->left, entry);
    default:
        return evaluate_leaf(node, entry);
    }
}

typedef struct {
    int         argc;
    char**      argv;
    int         index;
    int         maxdepth; /* -1 unlimited */
    int         mindepth;
    int         xdev;
    int         failed;
    follow_mode follow;
} find_parser;

static find_node* new_node(int op) {
    find_node* node = calloc(1, sizeof *node);
    if (node != 0)
        node->op = op;

    return node;
}

static find_node* new_leaf(int leaf) {
    find_node* node = new_node(OP_LEAF);
    if (node != 0)
        node->leaf = leaf;

    return node;
}

static find_node* join(int op, find_node* left, find_node* right) {
    find_node* node = new_node(op);
    if (node == 0)
        return 0;

    node->left  = left;
    node->right = right;

    return node;
}

static const char* peek(find_parser* parser) {
    return parser->index < parser->argc ? parser->argv[parser->index] : 0;
}

static const char* take(find_parser* parser) {
    return parser->index < parser->argc ? parser->argv[parser->index++] : 0;
}

static void parse_error(find_parser* parser, const char* text) {
    cu_error("find", text);

    parser->failed = 1;
}

static int parse_number_argument(const char* text, find_node* node) {
    node->comparison = 0;

    if (*text == '+' || *text == '-') {
        node->comparison = *text == '+' ? 1 : -1;

        ++text;
    }

    if (*text < '0' || *text > '9')
        return -1;

    char* end = 0;

    errno        = 0;
    node->number = strtol(text, &end, 10);

    if (errno != 0 || end == text)
        return -1;

    node->text = end; /* the suffix, if any */

    return 0;
}

static find_node* parse_expression(find_parser* parser);

static find_node* parse_primary(find_parser* parser) {
    const char* token = peek(parser);
    if (token == 0) {
        parse_error(parser, "missing expression");

        return 0;
    }

    if (strcmp(token, "(") == 0) {
        take(parser);

        find_node* inner = parse_expression(parser);

        const char* close = take(parser);

        if (close == 0 || strcmp(close, ")") != 0) {
            parse_error(parser, "expected ')'");

            return 0;
        }

        return inner;
    }

    if (strcmp(token, "!") == 0 || strcmp(token, "-not") == 0) {
        take(parser);

        find_node* inner = parse_primary(parser);
        if (inner == 0)
            return 0;

        find_node* node = new_node(OP_NOT);
        if (node == 0)
            return 0;

        node->left = inner;

        return node;
    }

    take(parser);

    find_node* node = 0;

    if (strcmp(token, "-true") == 0)
        return new_leaf(LEAF_TRUE);

    if (strcmp(token, "-false") == 0)
        return new_leaf(LEAF_FALSE);

    if (strcmp(token, "-name") == 0 || strcmp(token, "-iname") == 0 ||
        strcmp(token, "-path") == 0 || strcmp(token, "-ipath") == 0) {
        const char* argument = take(parser);
        if (argument == 0) {
            parse_error(parser, "missing argument");

            return 0;
        }

        int leaf = strcmp(token, "-name") == 0    ? LEAF_NAME
                   : strcmp(token, "-iname") == 0 ? LEAF_INAME
                   : strcmp(token, "-path") == 0  ? LEAF_PATH
                                                  : LEAF_IPATH;

        node = new_leaf(leaf);

        if (node == 0)
            return 0;

        node->text = argument;

        return node;
    }

    if (strcmp(token, "-type") == 0) {
        const char* argument = take(parser);

        if (argument == 0 || argument[1] != '\0' || strchr("bcdpfls", argument[0]) == 0) {
            parse_error(parser, "invalid argument to -type");

            return 0;
        }

        node = new_leaf(LEAF_TYPE);
        if (node != 0)
            node->text = argument;

        return node;
    }

    if (strcmp(token, "-size") == 0 || strcmp(token, "-mtime") == 0 ||
        strcmp(token, "-mmin") == 0 || strcmp(token, "-inum") == 0 ||
        strcmp(token, "-links") == 0) {
        const char* argument = take(parser);

        node = new_leaf(strcmp(token, "-size") == 0    ? LEAF_SIZE
                        : strcmp(token, "-mtime") == 0 ? LEAF_MTIME
                        : strcmp(token, "-mmin") == 0  ? LEAF_MMIN
                        : strcmp(token, "-inum") == 0  ? LEAF_INUM
                                                       : LEAF_LINKS);

        if (node == 0 || argument == 0 || parse_number_argument(argument, node) != 0) {
            parse_error(parser, "invalid numeric argument");

            return 0;
        }

        node->unit = 1;

        if (node->leaf == LEAF_SIZE) {
            const char* suffix = node->text;

            if (*suffix == 'c') {
                node->unit = 1;
            }
            else if (*suffix == 'w') {
                node->unit = 2;
            }
            else if (*suffix == 'b' || *suffix == '\0') {
                node->unit = 512;
            }
            else if (*suffix == 'k') {
                node->unit = 1024;
            }
            else if (*suffix == 'M') {
                node->unit = 1024 * 1024;
            }
            else if (*suffix == 'G') {
                node->unit = 1024 * 1024 * 1024;
            }
            else {
                parse_error(parser, "invalid argument to -size");

                return 0;
            }

            if (*suffix != '\0' && suffix[1] != '\0') {
                parse_error(parser, "invalid argument to -size");

                return 0;
            }
        }
        else if (*(node->text) != '\0') {
            parse_error(parser, "invalid numeric argument");

            return 0;
        }

        return node;
    }

    if (strcmp(token, "-newer") == 0 || strcmp(token, "-samefile") == 0) {
        const char* argument = take(parser);

        if (argument == 0 || stat(argument, &(struct stat){0}) != 0) {
            parse_error(parser, "cannot stat the reference file");

            return 0;
        }

        node = new_leaf(strcmp(token, "-newer") == 0 ? LEAF_NEWER : LEAF_SAMEFILE);
        if (node == 0)
            return 0;

        if (stat(argument, &node->reference) != 0) {
            parse_error(parser, "cannot stat the reference file");

            return 0;
        }

        node->inode  = node->reference.st_ino;
        node->device = node->reference.st_dev;

        return node;
    }

    if (strcmp(token, "-perm") == 0) {
        const char* argument = take(parser);
        if (argument == 0) {
            parse_error(parser, "missing argument to -perm");

            return 0;
        }

        node = new_leaf(LEAF_PERM);
        if (node == 0)
            return 0;

        if (*argument == '-') {
            node->mode_kind = 1;

            ++argument;
        }
        else if (*argument == '/') {
            node->mode_kind = 2;

            ++argument;
        }

        if (cu_parse_mode(argument, 0, 0, &node->mode) != 0) {
            parse_error(parser, "invalid mode for -perm");

            return 0;
        }

        return node;
    }

    if (strcmp(token, "-user") == 0 || strcmp(token, "-group") == 0) {
        const char* argument = take(parser);
        if (argument == 0) {
            parse_error(parser, "missing argument");

            return 0;
        }

        node = new_leaf(strcmp(token, "-user") == 0 ? LEAF_USER : LEAF_GROUP);
        if (node == 0)
            return 0;

        if (strcmp(token, "-user") == 0) {
            struct passwd* account = getpwnam(argument);
            if (account != 0) {
                node->user = account->pw_uid;
            }
            else {
                char* end = 0;

                node->user = (uid_t) strtoul(argument, &end, 10);

                if (end == argument || *end != '\0') {
                    parse_error(parser, "invalid user");

                    return 0;
                }
            }
        }
        else {
            struct group* group = getgrnam(argument);
            if (group != 0) {
                node->group = group->gr_gid;
            }
            else {
                char* end = 0;

                node->group = (gid_t) strtoul(argument, &end, 10);

                if (end == argument || *end != '\0') {
                    parse_error(parser, "invalid group");

                    return 0;
                }
            }
        }

        return node;
    }

    if (strcmp(token, "-empty") == 0)
        return new_leaf(LEAF_EMPTY);

    if (strcmp(token, "-readable") == 0)
        return new_leaf(LEAF_READABLE);

    if (strcmp(token, "-writable") == 0)
        return new_leaf(LEAF_WRITABLE);

    if (strcmp(token, "-executable") == 0)
        return new_leaf(LEAF_EXECUTABLE);

    if (strcmp(token, "-print") == 0) {
        found_action = 1;

        return new_leaf(LEAF_PRINT);
    }

    if (strcmp(token, "-print0") == 0) {
        found_action = 1;

        return new_leaf(LEAF_PRINT0);
    }

    if (strcmp(token, "-prune") == 0)
        return new_leaf(LEAF_PRUNE);

    if (strcmp(token, "-quit") == 0) {
        found_action = 1;

        return new_leaf(LEAF_QUIT);
    }

    if (strcmp(token, "-delete") == 0) {
        found_action = 1;
        depth_first  = 1;

        return new_leaf(LEAF_DELETE);
    }

    if (strcmp(token, "-exec") == 0) {
        int first = parser->index;

        while (parser->index < parser->argc &&
               strcmp(parser->argv[parser->index], ";") != 0) {
            ++parser->index;
        }

        if (parser->index == parser->argc || parser->index == first) {
            parse_error(parser, "-exec needs a command ending with ';'");

            return 0;
        }

        node = new_leaf(LEAF_EXEC);
        if (node == 0)
            return 0;

        node->command      = parser->argv + first;
        node->command_argc = parser->index - first;

        ++parser->index; /* the ';' */

        found_action = 1;

        return node;
    }

    if (strcmp(token, "-maxdepth") == 0 || strcmp(token, "-mindepth") == 0) {
        const char* argument = take(parser);

        if (argument == 0 || argument[0] < '0' || argument[0] > '9') {
            parse_error(parser, "invalid depth");

            return 0;
        }

        if (strcmp(token, "-maxdepth") == 0) {
            if (parser->maxdepth < 0)
                parser->maxdepth = atoi(argument);
        }
        else {
            parser->mindepth = atoi(argument);
        }

        return new_leaf(LEAF_TRUE);
    }

    if (strcmp(token, "-depth") == 0) {
        depth_first = 1;

        return new_leaf(LEAF_TRUE);
    }

    if (strcmp(token, "-xdev") == 0 || strcmp(token, "-mount") == 0) {
        parser->xdev = 1;

        return new_leaf(LEAF_TRUE);
    }

    if (strcmp(token, "-H") == 0 || strcmp(token, "-L") == 0 ||
        strcmp(token, "-P") == 0) {
        parser->follow = token[1] == 'H'   ? follow_command_line
                         : token[1] == 'L' ? follow_always
                                           : follow_never;

        return new_leaf(LEAF_TRUE);
    }

    if (strcmp(token, "-a") == 0 || strcmp(token, "-and") == 0 ||
        strcmp(token, "-o") == 0 || strcmp(token, "-or") == 0) {
        parse_error(parser, "unexpected operator");

        return 0;
    }

    if (token[0] == '-') {
        char message[256];

        snprintf(message, sizeof message, "unknown predicate '%s'", token);
        parse_error(parser, message);
    }
    else {
        char message[256];

        snprintf(message, sizeof message, "paths must precede expression: '%s'", token);
        parse_error(parser, message);
    }

    return 0;
}

static find_node* parse_and(find_parser* parser) {
    find_node* left = parse_primary(parser);

    while (left != 0 && !parser->failed) {
        const char* token = peek(parser);

        if (token == 0 || strcmp(token, ")") == 0 || strcmp(token, "-o") == 0 ||
            strcmp(token, "-or") == 0)
            break;

        if (strcmp(token, "-a") == 0 || strcmp(token, "-and") == 0)
            take(parser);

        find_node* right = parse_primary(parser);
        if (right == 0)
            break;

        left = join(OP_AND, left, right);
    }

    return left;
}

static find_node* parse_expression(find_parser* parser) {
    find_node* left = parse_and(parser);

    while (left != 0 && !parser->failed) {
        const char* token = peek(parser);

        if (token == 0 || (strcmp(token, "-o") != 0 && strcmp(token, "-or") != 0))
            break;

        take(parser);

        find_node* right = parse_and(parser);
        if (right == 0)
            break;

        left = join(OP_OR, left, right);
    }

    return left;
}

static int enter_path(const char* path, const find_parser* parser, size_t depth,
                      const find_node* expression, cu_stack* frames) {
    struct stat info;

    const int follow_path = parser->follow == follow_always ||
                            (parser->follow == follow_command_line && depth == 0);

    if ((follow_path ? stat(path, &info) : lstat(path, &info)) < 0) {
        cu_error("find", path);

        error_seen = 1;

        return 1;
    }

    find_entry entry = {path, find_base_name(path), &info, depth};

    prune_requested = 0;

    /* -depth evaluates directories after their children; files are always
     * evaluated on the way in. */
    if ((!depth_first || !S_ISDIR(info.st_mode)) && depth >= (size_t) parser->mindepth)
        (void) evaluate(expression, &entry);

    if (quit_requested)
        return 0;

    if (depth == 0)
        walk_root_device = info.st_dev;

    if (!S_ISDIR(info.st_mode) || prune_requested)
        return 0;

    if (parser->xdev && depth > 0 && info.st_dev != walk_root_device)
        return 0;

    if (parser->maxdepth >= 0 && depth >= (size_t) parser->maxdepth)
        return 0;

    char* resolved = 0;

    if (parser->follow == follow_always) {
        resolved = realpath(path, 0);
        if (resolved == 0)
            return 1;

        if (is_ancestor(frames, resolved)) {
            free(resolved);

            cu_error("find", "filesystem loop detected");

            error_seen = 1;

            return 1;
        }
    }

    DIR* directory = opendir(path);
    if (directory == 0) {
        free(resolved);

        cu_error("find", path);

        error_seen = 1;

        return 1;
    }

    size_t length = strlen(path);

    char* owned = malloc(length + 1);

    if (owned == 0) {
        closedir(directory);
        free(resolved);

        return 1;
    }

    memcpy(owned, path, length + 1);

    find_frame frame = {directory, owned, resolved, depth, info, follow_path};

    if (cu_stack_push(frames, &frame) < 0) {
        closedir(directory);
        free(owned);
        free(resolved);

        return 1;
    }

    return 0;
}

static int walk_path(const char* path, find_parser* parser, const find_node* expression) {
    cu_stack frames;

    cu_stack_init(&frames, sizeof(find_frame));

    int status = enter_path(path, parser, 0, expression, &frames);

    while (frames.count != 0 && !quit_requested) {
        find_frame* frame = (find_frame*) cu_stack_top(&frames);

        errno = 0;

        struct dirent* item = readdir(frame->directory);

        if (item == 0) {
            if (errno != 0) {
                cu_error("find", frame->path);

                status = 1;
            }

            if (depth_first) {
                find_entry entry = {frame->path, find_base_name(frame->path),
                                    &frame->info, frame->depth};

                if (frame->depth >= (size_t) parser->mindepth)
                    (void) evaluate(expression, &entry);
            }

            close_find_frame(frame);
            cu_stack_pop(&frames);

            continue;
        }

        if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
            continue;

        char* child = cu_child_path(frame->path, item->d_name);
        if (child == 0) {
            status = 1;

            break;
        }

        status |= enter_path(child, parser, frame->depth + 1, expression, &frames);

        free(child);
    }

    while (frames.count != 0) {
        find_frame* frame = (find_frame*) cu_stack_top(&frames);

        close_find_frame(frame);
        cu_stack_pop(&frames);
    }

    cu_stack_destroy(&frames);

    return status;
}

static int find_print_help(void) {
    static const cu_option options[] = {
        {'H', NULL, NULL, "follow symbolic links on the command line"},
        {'L', NULL, NULL, "follow all symbolic links"},
        {'P', NULL, NULL, "never follow symbolic links (default)"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "find", "[-HLP] [PATH...] [EXPRESSION]",
        "Search the directory tree for files.  Expression primaries: -name, -iname,\\n"
        "-path, -ipath, -type, -size, -mtime, -mmin, -newer, -empty, -perm, -user,\\n"
        "-group, -inum, -links, -readable, -writable, -executable, -samefile,\\n"
        "-print, -print0, -exec CMD ;, -delete, -prune, -quit, -true, -false.\\n"
        "Operators: ! / -not, -a / -and (implicit), -o / -or, ( ).  Global options:\\n"
        "-maxdepth, -mindepth, -depth, -xdev.",
        options, sizeof options / sizeof options[0]);
}

/* Compatibility entry for the tree-walk test: print every entry of PATH. */
static int find_walk(const char* path, follow_mode follow) {
    find_parser parser = {0};

    parser.maxdepth = -1;
    parser.follow   = follow;

    find_node* expression = new_leaf(LEAF_PRINT);

    if (expression == 0)
        return 1;

    int status = walk_path(path, &parser, expression);

    free(expression);

    return status;
}

int main(int argc, char** argv) {
    int first_expression = 1;

    find_parser parser = {0};

    parser.argc     = argc;
    parser.argv     = argv;
    parser.maxdepth = -1;
    parser.follow   = follow_never;

    while (first_expression < argc) {
        const char* value = argv[first_expression];

        if (strcmp(value, "-H") == 0 || strcmp(value, "-L") == 0 ||
            strcmp(value, "-P") == 0) {
            parser.follow = value[1] == 'H'   ? follow_command_line
                            : value[1] == 'L' ? follow_always
                                              : follow_never;

            ++first_expression;

            continue;
        }

        if (value[0] == '-' || strcmp(value, "!") == 0 || strcmp(value, "(") == 0)
            break;

        ++first_expression;
    }

    if (first_expression < argc && cu_arg_is(argv[first_expression], 0, "--help"))
        return find_print_help();

    if (first_expression < argc && cu_arg_is(argv[first_expression], 0, "--version"))
        return cu_tool_version("find");

    int path_count = 0;

    for (int index = 1; index < first_expression; ++index) {
        const char* value = argv[index];

        if (strcmp(value, "-H") == 0 || strcmp(value, "-L") == 0 ||
            strcmp(value, "-P") == 0)
            continue;

        ++path_count;
    }

    parser.index = first_expression;

    find_node* expression = 0;

    if (first_expression < argc) {
        expression = parse_expression(&parser);

        if (expression == 0 || parser.failed || parser.index != argc) {
            if (!parser.failed)
                cu_error("find", "unexpected trailing expression");

            return 1;
        }
    }
    else {
        expression = new_leaf(LEAF_TRUE);
    }

    if (!found_action) {
        expression = join(OP_AND, expression, new_leaf(LEAF_PRINT));
        if (expression == 0)
            return 1;
    }

    int status = 0;

    if (path_count == 0) {
        status = walk_path(".", &parser, expression);
    }
    else {
        for (int index = 1; index < first_expression; ++index) {
            const char* value = argv[index];

            if (strcmp(value, "-H") == 0 || strcmp(value, "-L") == 0 ||
                strcmp(value, "-P") == 0)
                continue;

            status |= walk_path(value, &parser, expression);
        }
    }

    return error_seen ? 1 : status;
}
