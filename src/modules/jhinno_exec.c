/*
 *****************************************************************************
 *  jhinno_exec.c -- argument validation and safe command execution for the
 *  jhinno module.  All external commands run via fork/execvp (never a shell).
 *****************************************************************************
 */

#if HAVE_CONFIG_H
#  include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>

#include "src/common/err.h"
#include "src/common/xmalloc.h"
#include "src/modules/jhinno_priv.h"

/*
 * Check if string contains resource request keywords
 * Returns 1 if it's a resource request string, 0 otherwise
 */
int jhinno_is_resource_request_string(const char *s)
{
    if (s == NULL || *s == '\0')
        return 0;

    /* Check for resource request segments: select[], order[], rusage[], span[] */
    if (strstr(s, "select[") != NULL || strstr(s, "SELECT[") != NULL ||
        strstr(s, "order[") != NULL || strstr(s, "ORDER[") != NULL ||
        strstr(s, "rusage[") != NULL || strstr(s, "RUSAGE[") != NULL ||
        strstr(s, "span[") != NULL || strstr(s, "SPAN[") != NULL) {
        return 1;
    }

    return 0;
}
/*
 * Validate that a user-supplied argument contains only characters that are
 * meaningful in jhinno job ids, node groups, or resource request strings.
 *
 * This is defense in depth: arguments are passed to execvp() without any
 * shell, so metacharacters can not be executed anyway -- but a strict
 * allowlist keeps hostile input away from jjobs/jhosts argument parsing
 * and catches quoting mistakes early.
 *
 * VALIDATE_TOKEN (job id or node group name):
 *   alnum , . _ - * [ ] only.  No whitespace, no shell operators at all.
 * VALIDATE_EXPR (resource request string / -F expression):
 *   additionally allows ( ) > < = ! & | : space tab " ' @ % ^ $ ? /
 *   (expression syntax like select[mem>1000 && gpus>0] rusage[gpu=2:mem=16G])
 *
 * Both modes reject the sequencing/substitution metacharacters
 *   ` ; \ newline CR
 * and any other unlisted character.
 */
void jhinno_debug_cmd(const char *cmdname, char *const argv[])
{
    int i;

    if (!jhinno_debug)
        return;

    err("%p: jhinno: exec: %s", cmdname);
    for (i = 1; argv[i] != NULL; i++)
        err(" %s", argv[i]);
    err("\n");
}

int jhinno_validate_string(const char *s, validate_mode_t mode)
{
    if (s == NULL || *s == '\0')
        return 0;

    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char) *s;

        if (isalnum(c))
            continue;
        switch (c) {
        /* characters common to both modes */
        case '[': case ']': case ',': case '.': case '*': case '_': case '-':
            continue;
        /* expression-only characters */
        case '(': case ')':
        case '>': case '<': case '=': case '!':
        case '&': case '|': case ':':
        case ' ': case '\t':
        case '"': case '\'': case '@': case '%': case '^': case '$': case '?':
        case '/':
            if (mode == VALIDATE_EXPR)
                continue;
            return 0;
        /* Sequencing / substitution metacharacters -- always reject: */
        case '`': case ';': case '\n': case '\r': case '\\':
            return 0;
        default:
            return 0;
        }
    }
    return 1;
}

/* plain token: job id or node group name */
int jhinno_validate_query_string(const char *s)
{
    return jhinno_validate_string(s, VALIDATE_TOKEN);
}

/* resource request string / filter expression */
int jhinno_validate_expr_string(const char *s)
{
    return jhinno_validate_string(s, VALIDATE_EXPR);
}
/*
 * Run a command (no shell!) capturing stdout, like popen(cmd, "r") but safe.
 * argv[0] must be the program name; argv is NULL-terminated.
 * Stderr is redirected to /dev/null (matching the previous 2>/dev/null).
 *
 * Returns a FILE* on success (caller must jhinno_pclose_argv it), NULL on failure.
 */
FILE *jhinno_popen_argv(char *const argv[])
{
    int fds[2];
    pid_t pid;

    if (pipe(fds) < 0) {
        err("%p: jhinno: pipe: %s\n", strerror(errno));
        return NULL;
    }

    pid = fork();
    if (pid < 0) {
        err("%p: jhinno: fork: %s\n", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return NULL;
    }

    if (pid == 0) {
        /* Child: stdout -> pipe write end, stderr -> /dev/null */
        int devnull;
        int errfd;

        /* Keep a handle to the real stderr so exec failures are visible
         * (the command's own stderr is discarded below). */
        errfd = dup(STDERR_FILENO);

        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0)
            _exit(255);
        close(fds[1]);

        devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        execvp(argv[0], argv);
        /* exec failed -- report through the saved stderr */
        if (errfd >= 0) {
            char msg[256];
            int n = snprintf(msg, sizeof(msg),
                             "jhinno: command not found or not executable: %s\n",
                             argv[0]);
            if (n > 0)
                (void) write(errfd, msg,
                             (n < (int) sizeof(msg)) ? n : (int) sizeof(msg) - 1);
        }
        _exit(255);
    }

    /* Parent */
    close(fds[1]);
    return fdopen(fds[0], "r");
}

/*
 * Close a stream opened by jhinno_popen_argv: reap the child and return its
 * exit code (like pclose's decoded status).  Also notices exec failure
 * (child exited 255).
 *
 * Returns 0 on success, a positive exit code on command failure, or
 * -1 if the command could not be executed at all.
 */
int jhinno_pclose_argv(FILE *fp)
{
    int status = 0;
    pid_t pid;

    if (fp == NULL)
        return -1;

    pid = wait(&status);
    fclose(fp);

    if (pid < 0)
        return -1;
    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code == 255)
            return -1; /* exec failed in child */
        return code;
    }
    return -1; /* signaled or otherwise abnormal */
}

/*
 * Execute a command safely (no shell) and return a stream with its stdout.
 * argv is a NULL-terminated argument vector with argv[0] = command name
 * (resolved via execvp's own PATH search).  Stderr is discarded.
 *
 * Returns NULL if the command is not found or fork/pipe failed.
 */
FILE *jhinno_run_cmd_argv(char *const argv[])
{
    jhinno_debug_cmd(argv[0], argv);
    return jhinno_popen_argv(argv);
}

/*
 * Convenience wrapper: "cmdname [arg1] [arg2] [arg3]" with any trailing
 * args NULL (e.g. jobid, group name, or filter expression).
 */
FILE *jhinno_run_cmd(const char *cmdname, const char *arg1,
                             const char *arg2, const char *arg3)
{
    char *argv[6];
    int i = 0;
    FILE *fp;

    argv[i++] = (char *) cmdname;
    if (arg1 != NULL)
        argv[i++] = (char *) arg1;
    if (arg2 != NULL)
        argv[i++] = (char *) arg2;
    if (arg3 != NULL)
        argv[i++] = (char *) arg3;
    argv[i] = NULL;

    fp = jhinno_run_cmd_argv(argv);
    return fp;
}

/* Split a jhosts -w line into whitespace-separated fields. */
int jhinno_split_fields(char *line, char *fields[], int maxfields)
{
    int n = 0;
    char *tok;
    char *saveptr = NULL;

    for (tok = strtok_r(line, " \t", &saveptr);
         tok != NULL && n < maxfields;
         tok = strtok_r(NULL, " \t", &saveptr)) {
        fields[n++] = tok;
    }
    return n;
}

/*
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
