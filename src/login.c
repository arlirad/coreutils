#include "common.h"
#if __has_include(<security/pam_appl.h>)
#include <security/pam_appl.h>
#define LOGIN_HAS_PAM 1
#else
#define LOGIN_HAS_PAM 0
#endif

#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* Read one line without its terminator.  Unlike read_name this accepts an
 * empty line and any byte: it serves answers such as a password. */
static int read_line(char* line, unsigned long size) {
    if (size == 0)
        return -1;

    unsigned long length = 0;

    for (;;) {
        char byte;
        long got = read(0, &byte, 1);

        if (got < 0) {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (got == 0 || byte == '\n' || byte == '\r')
            break;

        if (length + 1 >= size)
            return -1;

        line[length++] = byte;
    }

    line[length] = '\0';

    return 0;
}

static int read_name(char* name, unsigned long size) {
    if (size == 0)
        return -1;

    unsigned long length = 0;

    for (;;) {
        char byte;
        long got = read(0, &byte, 1);

        if (got < 0) {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (got == 0 || byte == '\n' || byte == '\r')
            break;

        /* Terminal line editing can leave escape sequences or pasted
         * control bytes in the stream: accept printable input only. */
        if (((unsigned char) byte < 0x20 && byte != '\t') || byte == 0x7f)
            return -1;

        if (length == 0 && (byte == ' ' || byte == '\t'))
            continue;

        if (length + 1 >= size)
            return -1;

        name[length++] = byte;
    }

    while (length > 0 && (name[length - 1] == ' ' || name[length - 1] == '\t')) {
        --length;
    }

    name[length] = '\0';

    return length == 0 || strchr(name, ':') != NULL ? -1 : 0;
}

#if LOGIN_HAS_PAM
/* Read a secret with terminal echo disabled.  A pipe or file keeps its
 * bytes untouched: there is no echo to suppress there. */
static int read_secret(char* answer, unsigned long size) {
    struct termios original;

    int echo_hidden = 0;

    if (isatty(0) && tcgetattr(0, &original) == 0) {
        struct termios hidden = original;

        hidden.c_lflag &= ~(tcflag_t) ECHO;
        echo_hidden = tcsetattr(0, TCSAFLUSH, &hidden) == 0;
    }

    int result = read_line(answer, size);

    if (echo_hidden) {
        tcsetattr(0, TCSAFLUSH, &original);
        cu_puts_fd(CU_STDOUT, "\n");
    }

    return result;
}

static char* duplicate(const char* text) {
    const size_t length = strlen(text) + 1;

    char* copy = malloc(length);

    if (copy != NULL)
        memcpy(copy, text, length);

    return copy;
}

/* The PAM conversation stays in login: authd decides the result, this reads
 * the answer from the terminal. */
static int login_conversation(int count, const struct pam_message** messages,
                              struct pam_response** responses, void* data) {
    (void) data;

    struct pam_response* reply = calloc((size_t) count, sizeof *reply);
    if (reply == NULL)
        return PAM_BUF_ERR;

    for (int index = 0; index < count; ++index) {
        if (messages[index]->msg_style == PAM_PROMPT_ECHO_OFF ||
            messages[index]->msg_style == PAM_PROMPT_ECHO_ON) {
            char answer[128];

            cu_puts_fd(CU_STDOUT, messages[index]->msg);

            const int read_result = messages[index]->msg_style == PAM_PROMPT_ECHO_OFF
                                        ? read_secret(answer, sizeof answer)
                                        : read_name(answer, sizeof answer);
            if (read_result != 0) {
                for (int done = 0; done < index; ++done) {
                    free(reply[done].resp);
                }

                free(reply);

                return PAM_CONV_ERR;
            }

            reply[index].resp = duplicate(answer);
        }
        else {
            cu_puts_fd(CU_STDOUT, messages[index]->msg);
            cu_puts_fd(CU_STDOUT, "\n");
        }
    }

    *responses = reply;

    return PAM_SUCCESS;
}
#endif

enum login_session_result {
    LOGIN_SESSION_OK = 0,
    LOGIN_SESSION_SETSID_FAILED,
    LOGIN_SESSION_GETPGRP_FAILED,
    LOGIN_SESSION_TCSETPGRP_FAILED,
};

static enum login_session_result establish_session(int terminal) {
    /* getty already runs the child as a session leader on its tty, so a
     * second setsid() would fail with EPERM.  Only create the session when
     * login was started outside one (e.g. from an existing shell). */
    if (getsid(0) != getpid() && setsid() != 0)
        return LOGIN_SESSION_SETSID_FAILED;

    pid_t process_group = getpgrp();
    if (process_group < 0)
        return LOGIN_SESSION_GETPGRP_FAILED;

    if (tcsetpgrp(terminal, process_group) != 0)
        return LOGIN_SESSION_TCSETPGRP_FAILED;

    return LOGIN_SESSION_OK;
}

static int report_session_error(enum login_session_result result) {
    switch (result) {
    case LOGIN_SESSION_SETSID_FAILED:
        return cu_error("login", "cannot create new session");
    case LOGIN_SESSION_GETPGRP_FAILED:
        return cu_error("login", "cannot read process group");
    case LOGIN_SESSION_TCSETPGRP_FAILED:
        return cu_error("login", "cannot attach session to controlling terminal");
    case LOGIN_SESSION_OK:
        break;
    }

    return 0;
}

static int collect_groups(const char* user, gid_t primary, gid_t groups[], int* count) {
    struct group* group;

    *count = 0;

    setgrent();

    while ((group = getgrent()) != NULL) {
        if (group->gr_gid == primary)
            continue;

        for (char** member = group->gr_mem; *member != NULL; ++member) {
            if (strcmp(*member, user) == 0) {
                if (*count == 16) {
                    endgrent();

                    return -1;
                }

                groups[(*count)++] = group->gr_gid;

                break;
            }
        }
    }

    endgrent();

    return 0;
}

int main(int argc, char** argv) {
    char name[256], home_env[320], shell_env[320], user_env[320];

    char* shell_argv[2];
    char* envp[5];
    gid_t groups[16];

    int group_count;

    struct passwd* account;

    if (argc != 1)
        return cu_usage("login", "");

    if (!isatty(0))
        return cu_error("login", "controlling terminal required");

    /* getty owns the tty: start the prompt on a clean screen. */
    cu_puts_fd(CU_STDOUT, "\033[H\033[2J");

    cu_puts_fd(CU_STDOUT, "login: ");

    if (read_name(name, sizeof name) != 0)
        return cu_error("login", "invalid username");

    account = getpwnam(name);
    if (account == NULL)
        return cu_error("login", "unknown local account");

#if LOGIN_HAS_PAM
    struct pam_conv conversation = {login_conversation, NULL};
    pam_handle_t*   pamh         = NULL;

    int status = pam_start("login", account->pw_name, &conversation, &pamh);
    if (status != PAM_SUCCESS)
        return cu_error("login", "cannot start authentication");

    status = pam_authenticate(pamh, 0);
    if (status == PAM_SUCCESS)
        status = pam_acct_mgmt(pamh, 0);

    if (status != PAM_SUCCESS) {
        const char* text = pam_strerror(pamh, status);

        pam_end(pamh, status);

        return cu_error("login", text);
    }

    if (pam_open_session(pamh, 0) != PAM_SUCCESS) {
        pam_end(pamh, PAM_SESSION_ERR);

        return cu_error("login", "cannot open the session");
    }
#else
    /* Without the authd shim no password can be checked: only an explicitly
     * passwordless account may log in. */
    if (account->pw_passwd[0] != '\0')
        return cu_error("login", "authentication is unavailable");
#endif

    if (collect_groups(account->pw_name, account->pw_gid, groups, &group_count) != 0)
        return cu_error("login", "too many supplementary groups");

    /* setgroups is privileged, so it precedes setgid/setuid. */
    if (setgroups(group_count, groups) != 0 || setgid(account->pw_gid) != 0 ||
        setuid(account->pw_uid) != 0)
        return cu_error("login", "cannot establish account credentials");

    enum login_session_result session = establish_session(0);
    if (session != LOGIN_SESSION_OK)
        return report_session_error(session);

    if (chdir(account->pw_dir) != 0)
        return cu_error("login", "cannot enter home directory");

    snprintf(home_env, sizeof home_env, "HOME=%s", account->pw_dir);
    snprintf(shell_env, sizeof shell_env, "SHELL=%s", account->pw_shell);
    snprintf(user_env, sizeof user_env, "USER=%s", account->pw_name);

    envp[0]       = home_env;
    envp[1]       = shell_env;
    envp[2]       = user_env;
    envp[3]       = "PATH=/bin";
    envp[4]       = NULL;
    shell_argv[0] = account->pw_shell;
    shell_argv[1] = NULL;

    execve(account->pw_shell, shell_argv, envp);

    return cu_error("login", "cannot exec user shell");
}
