#include "common.h"

#include <pwd.h>

int main(int argc, char** argv) {
    static const cu_option options[] = {
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    struct passwd* account;

    if (argc > 1) {
        if (cu_is_help(argv[1]))
            return cu_help_options("whoami", "", "Print the effective account name.",
                                   options, sizeof options / sizeof options[0]);

        if (cu_is_version(argv[1]))
            return cu_tool_version("whoami");

        return cu_usage("whoami", "");
    }

    account = getpwuid((uid_t) geteuid());
    if (account == NULL)
        return cu_error("whoami", "cannot resolve effective account");

    return cu_puts(account->pw_name) < 0 || cu_puts("\n") < 0;
}
