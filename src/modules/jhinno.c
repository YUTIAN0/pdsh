/*
 *****************************************************************************
 *  $Id$
 *****************************************************************************
 *  Copyright (C) 2001-2026.
 *  Written for pdsh integration with jhinno job scheduler.
 *
 *  This file is part of Pdsh, a parallel remote shell program.
 *  For details, see <http://www.llnl.gov/linux/pdsh/>.
 *
 *  Pdsh is free software; you can redistribute it and/or modify it under
 *  the terms of the GNU General Public License as published by the Free
 *  Software Foundation; either version 2 of the License, or (at your option)
 *  any later version.
 *
 *  Pdsh is distributed in the hope that it will be useful, but WITHOUT ANY
 *  WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 *  FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 *  details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with Pdsh; if not, write to the Free Software Foundation, Inc.,
 *  59 Temple Place, Suite 330, Boston, MA  02111-1307  USA.
\*****************************************************************************/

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

#include "src/common/hostlist.h"
#include "src/common/split.h"
#include "src/common/err.h"
#include "src/common/xmalloc.h"
#include "src/pdsh/mod.h"
#include "src/pdsh/opt.h"

#if STATIC_MODULES
#  define pdsh_module_info jhinno_module_info
#  define pdsh_module_priority jhinno_module_priority
#endif

int pdsh_module_priority = 10;

/*
 * Module operations
 */
static int mod_jhinno_init(void);
static int mod_jhinno_exit(void);
static hostlist_t mod_jhinno_wcoll(opt_t *opt);
static int jhinno_process_opt(opt_t *, int opt, char *arg);

static List job_list = NULL;
static int include_unknown = 0;  /* Include UNKNOWN status nodes when -j all */
static char *filter_expression = NULL;  /* Filter expression for -F option */

struct pdsh_module_operations jhinno_module_ops = {
    (ModInitF)       mod_jhinno_init,
    (ModExitF)       mod_jhinno_exit,
    (ModReadWcollF)  mod_jhinno_wcoll,
    (ModPostOpF)     NULL
};

/*
 * Module options
 */
struct pdsh_module_option jhinno_module_options[] = {
    { 'j', "jobid_or_group,...",
      "Run on nodes from jhinno job (number), node group, or resource request string. "
      "Use special value 'all' to get all normal nodes. "
      "Resource request strings use brackets: select[], order[], rusage[], span[]. "
      "e.g., -j 'select[mem>1000]' or -j 'select[gpus>0] rusage[gpu=1]'.",
      DSH | PCP, (optFunc) jhinno_process_opt
    },
    { 'F', "expression",
      "Filter nodes using jhosts -R (e.g., -F \"select[mem>1000]\")",
      DSH | PCP, (optFunc) jhinno_process_opt
    },
    { 'J', NULL,
      "Include hosts in unknown status when using -j all (default: skip them)",
      DSH | PCP, (optFunc) jhinno_process_opt
    },
    PDSH_OPT_TABLE_END
};

struct pdsh_module pdsh_module_info = {
    "misc",
    "jhinno",
    "yutian <yutian@yutian.icu>",
    "Target nodes from jhinno job scheduler via jjobs/jhosts",
    DSH | PCP,
    &jhinno_module_ops,
    NULL,
    &jhinno_module_options[0],
};

static int mod_jhinno_init(void)
{
    return 0;
}

static int mod_jhinno_exit(void)
{
    if (job_list)
        list_destroy(job_list);
    return 0;
}

/*
 * Check if string contains resource request keywords
 * Returns 1 if it's a resource request string, 0 otherwise
 */
static int _is_resource_request_string(const char *s)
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
typedef enum {
    VALIDATE_TOKEN = 0,     /* job id or node group name   */
    VALIDATE_EXPR  = 1      /* resource request expression */
} validate_mode_t;

static int _validate_string(const char *s, validate_mode_t mode)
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
static int _validate_query_string(const char *s)
{
    return _validate_string(s, VALIDATE_TOKEN);
}

/* resource request string / filter expression */
static int _validate_expr_string(const char *s)
{
    return _validate_string(s, VALIDATE_EXPR);
}

/*
 * Run a command (no shell!) capturing stdout, like popen(cmd, "r") but safe.
 * argv[0] must be the program name; argv is NULL-terminated.
 * Stderr is redirected to /dev/null (matching the previous 2>/dev/null).
 *
 * Returns a FILE* on success (caller must _pclose_argv it), NULL on failure.
 */
static FILE *_popen_argv(char *const argv[])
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
        /* exec failed -- report in the child so the caller's pclose sees a
         * message instead of just an exit status */
        fprintf(stderr, "jhinno: command not found or not executable: %s\n",
                argv[0]);
        _exit(255);
    }

    /* Parent */
    close(fds[1]);
    return fdopen(fds[0], "r");
}

/*
 * Close a stream opened by _popen_argv: reap the child and return its
 * exit status (like pclose).  Also notices exec failure (child exited 255).
 */
static int _pclose_argv(FILE *fp)
{
    int status = 0;
    pid_t pid;

    if (fp == NULL)
        return -1;

    pid = wait(&status);
    fclose(fp);

    if (pid < 0)
        return -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 255)
        return -1; /* exec failed in child */
    return status;
}

/*
 * Execute a command safely (no shell) and return a stream with its stdout.
 * argv is a NULL-terminated argument vector with argv[0] = command name
 * (resolved via execvp's own PATH search).  Stderr is discarded.
 *
 * Returns NULL if the command is not found or fork/pipe failed.
 */
static FILE *_jhinno_run_cmd_argv(char *const argv[])
{
    return _popen_argv(argv);
}

/*
 * Convenience wrapper: "cmdname [arg1] [arg2] [arg3]" with any trailing
 * args NULL (e.g. jobid, group name, or filter expression).
 */
static FILE *_jhinno_run_cmd(const char *cmdname, const char *arg1,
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

    fp = _jhinno_run_cmd_argv(argv);
    return fp;
}

static int jhinno_process_opt(opt_t *pdsh_opts, int opt, char *arg)
{
    switch (opt) {
    case 'j':
        if (arg == NULL)
            return 0;

        /* -j takes either a plain token list (ids/groups) or a resource
         * request expression; validate per shape. */
        if (_is_resource_request_string(arg)) {
            if (!_validate_expr_string(arg)) {
                err("%p: jhinno: invalid character in -j expression: '%s'\n", arg);
                err("%p: jhinno: shell metacharacters (` ; \\ newline) are not allowed\n");
                return -1;
            }
        } else if (!_validate_query_string(arg)) {
            err("%p: jhinno: invalid character in -j argument: '%s'\n", arg);
            err("%p: jhinno: job ids and group names may contain only "
                "alphanumerics and , . _ - * [ ]\n");
            return -1;
        }

        /* Check for conflict with -F option */
        if (_is_resource_request_string(arg) && filter_expression != NULL) {
            err("%p: jhinno: Cannot specify resource request string with both -j and -F options\n");
            err("%p: jhinno: Use either '-j \"expression\"' OR '-j group -F \"expression\"', not both\n");
            return -1;
        }

        job_list = list_split_append(job_list, ",", arg);
        break;
    case 'F':  /* Filter expression for jhosts -R */
        if (arg != NULL && arg[0] != '\0') {
            if (!_validate_expr_string(arg)) {
                err("%p: jhinno: invalid character in -F expression: '%s'\n", arg);
                err("%p: jhinno: shell metacharacters (` ; \\ newline) are not allowed\n");
                return -1;
            }
            /* Check for conflict with -j option that already has a resource request string */
            if (job_list != NULL) {
                ListIterator li = list_iterator_create(job_list);
                char *job;
                while ((job = list_next(li))) {
                    if (job != NULL && _is_resource_request_string(job)) {
                        err("%p: jhinno: Cannot specify resource request string with both -j and -F options\n");
                        err("%p: jhinno: Use either '-j \"expression\"' OR '-j group -F \"expression\"', not both\n");
                        list_iterator_destroy(li);
                        return -1;
                    }
                }
                list_iterator_destroy(li);
            }
            
            if (filter_expression != NULL) {
                free(filter_expression);
            }
            filter_expression = strdup(arg);
            if (filter_expression == NULL) {
                err("%p: jhinno: Failed to allocate memory for filter expression\n");
                return -1;
            }
        }
        break;
    case 'J':  /* include hosts in unknown status (e.g. with -j all) */
        include_unknown = 1;
        break;
    default:
        break;
    }
    return 0;
}

/*
 * Check if string is a pure number (job id)
 */
static int _is_jobid_numeric(const char *s)
{
    if (s == NULL || *s == '\0')
        return 0;
    
    while (*s) {
        if (!isdigit((unsigned char)*s))
            return 0;
        s++;
    }
    return 1;
}

/*
 * Parse jjobs output: "64*ev-hpc-compute098:64*ev-hpc-compute164"
 * Extract node names, ignore the numeric prefix (CPU count)
 */
static hostlist_t _jhinno_wcoll_from_jobid(const char *jobid)
{
    FILE *fp = NULL;
    char line[8192];  /* Large buffer for long host lists */
    char line_copy[8192];  /* Copy for strtok */
    hostlist_t hl = NULL;
    int ret;

    if (jobid == NULL) {
        err("%p: jhinno: jobid is NULL\n");
        return NULL;
    }

    if (!_validate_query_string(jobid)) {
        err("%p: jhinno: invalid character in jobid: '%s'\n", jobid);
        return NULL;
    }

    fp = _jhinno_run_cmd("jjobs", "-o", "exec_host:4096", jobid);
    if (fp == NULL) {
        err("%p: jhinno: Failed to execute jjobs command: %s\n", strerror(errno));
        return NULL;
    }
    
    /* Skip header line */
    if (fgets(line, sizeof(line), fp) == NULL) {
        err("%p: jhinno: No output from jjobs\n");
        _pclose_argv(fp);
        return NULL;
    }
    
    /* Read data line */
    if (fgets(line, sizeof(line), fp) != NULL) {
        /* Make a copy for strtok since it modifies the string */
        strncpy(line_copy, line, sizeof(line_copy) - 1);
        line_copy[sizeof(line_copy) - 1] = '\0';
        
        /* Remove newline */
        line_copy[strcspn(line_copy, "\n")] = '\0';
        
        /* Skip if still header */
        if (strstr(line_copy, "EXEC_HOST")) {
            if (fgets(line, sizeof(line), fp) == NULL) {
                err("%p: jhinno: No data line from jjobs\n");
                _pclose_argv(fp);
                return NULL;
            }
            strncpy(line_copy, line, sizeof(line_copy) - 1);
            line_copy[sizeof(line_copy) - 1] = '\0';
            line_copy[strcspn(line_copy, "\n")] = '\0';
        }
        
        /* Split by colon */
        char *token = strtok(line_copy, ":");
        while (token != NULL) {
            char hostname[256];
            char *sep;
            
            /* Skip whitespace */
            while (*token == ' ' || *token == '\t')
                token++;
            
            if (*token == '\0')
                continue;
            
            sep = strchr(token, '*');
            
            if (sep != NULL) {
                /* Format: "64*hostname" - extract hostname after '*' */
                size_t len = strlen(sep + 1);
                if (len == 0) {
                    token = strtok(NULL, ":");
                    continue;
                }
                len = (len < sizeof(hostname) - 1) ? len : sizeof(hostname) - 1;
                memcpy(hostname, sep + 1, len);
                hostname[len] = '\0';
            } else {
                /* No prefix, use as-is */
                size_t len = strlen(token);
                if (len == 0) {
                    token = strtok(NULL, ":");
                    continue;
                }
                len = (len < sizeof(hostname) - 1) ? len : sizeof(hostname) - 1;
                memcpy(hostname, token, len);
                hostname[len] = '\0';
            }
            
            /* Trim trailing whitespace from hostname */
            while (strlen(hostname) > 0 && 
                   (hostname[strlen(hostname) - 1] == ' ' || 
                    hostname[strlen(hostname) - 1] == '\t')) {
                hostname[strlen(hostname) - 1] = '\0';
            }
            
            /* Skip empty hostnames and "-" (waiting jobs) */
            if (strlen(hostname) > 0 && strcmp(hostname, "-") != 0) {
                if (hl == NULL) {
                    hl = hostlist_create(hostname);
                    if (hl == NULL) {
                        err("%p: jhinno: Failed to create hostlist\n");
                        _pclose_argv(fp);
                        return NULL;
                    }
                } else {
                    ret = hostlist_push_host(hl, hostname);
                    if (ret < 0) {
                        err("%p: jhinno: Failed to add host to list\n");
                        /* Continue with other hosts */
                    }
                }
            }
            
            token = strtok(NULL, ":");
        }
    }
    
    if (fp) {
        if (_pclose_argv(fp) != 0) {
            err("%p: jhinno: jjobs command failed\n");
        }
    }
    
    if (hl)
        hostlist_uniq(hl);
    
    return hl;
}

/*
 * Check whether a jhosts -w data row reports an unknown host status.
 * jhosts -w columns: HOST_NAME STATUS JL/U MAX ...
 * Hosts whose STATUS (2nd column) is "unknown"/"unk" are skipped unless
 * the user passed -J (include_unknown).  Any other status ("ok",
 * "unavail", "closed", ...) is accepted.
 *
 * This function continues the caller's strtok() tokenization (hostname
 * must be the pointer just returned by strtok) to fetch the status
 * field, so call it BEFORE any other strtok use.
 *
 * Returns 1 if the row should be skipped.
 */
static int _row_is_unknown_status(void)
{
    char *status;

    if (include_unknown)
        return 0;

    /* Continue tokenization: next field after hostname is the status */
    status = strtok(NULL, " \t");
    if (status == NULL)
        return 0;                        /* no status column: keep */

    return (strcasecmp(status, "unknown") == 0 ||
            strcasecmp(status, "unk") == 0);
}

/*
 * Parse the stdout of "jhosts -w ..." (already opened via _jhinno_run_cmd).
 *
 * Format: first line is a header; each data row is
 *     HOSTNAME STATUS JL/U MAX ...
 * Only the first column is kept.  Rows whose STATUS is "unknown" are
 * skipped unless -J was given (include_unknown).
 *
 * Takes ownership of fp (closes it, like pclose).
 * Returns a new hostlist (possibly empty if the command produced no
 * usable rows), or NULL on a parse/alloc failure.
 */
static hostlist_t _jhinno_parse_jhosts_fp(FILE *fp)
{
    char line[8192];  /* Large buffer for long host lists */
    hostlist_t hl = NULL;
    int line_num = 0;
    int ret;

    if (fp == NULL)
        return NULL;

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *hostname;

        line_num++;

        /* Skip first line (header) */
        if (line_num == 1)
            continue;

        /* Remove newline; skip empty lines */
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0')
            continue;

        /* Extract hostname (first field) */
        hostname = strtok(line, " \t");
        if (hostname == NULL || hostname[0] == '\0')
            continue;

        /* Skip hosts in unknown status unless -J was given */
        if (_row_is_unknown_status())
            continue;

        if (hl == NULL) {
            hl = hostlist_create(hostname);
            if (hl == NULL) {
                err("%p: jhinno: Failed to create hostlist\n");
                _pclose_argv(fp);
                return NULL;
            }
        } else {
            ret = hostlist_push_host(hl, hostname);
            if (ret < 0) {
                err("%p: jhinno: Failed to add host to list\n");
                /* Continue with other hosts */
            }
        }
    }

    if (_pclose_argv(fp) != 0)
        err("%p: jhinno: jhosts command failed\n");

    if (hl)
        hostlist_uniq(hl);

    return hl;
}

/*
 * Query jhosts for a set of hosts and parse the result.
 *
 *   nodegroup == NULL          -> "jhosts -w"          (all nodes)
 *   nodegroup != NULL          -> "jhosts -w <group>"
 *   expr      != NULL          -> append "-R <expr>"  (jhosts-side filter)
 *
 * The filter is applied by jhosts itself, so combining a node group
 * with a resource request expression yields the *intersection*
 * (hosts in the group matching the expression), as documented.
 *
 * Returns a new hostlist, or NULL on failure (bad args, command not
 * found, fork failure, or parse failure).
 */
static hostlist_t _jhinno_wcoll_jhosts(const char *nodegroup,
                                       const char *expr)
{
    FILE *fp;

    if (nodegroup != NULL && !_validate_query_string(nodegroup)) {
        err("%p: jhinno: invalid character in node group: '%s'\n", nodegroup);
        return NULL;
    }
    if (expr != NULL && !_validate_expr_string(expr)) {
        err("%p: jhinno: invalid character in resource request string: '%s'\n",
            expr);
        return NULL;
    }

    if (nodegroup != NULL && expr != NULL)
        fp = _jhinno_run_cmd_argv((char *const[]) {
            (char *) "jhosts", (char *) "-w", (char *) nodegroup,
            (char *) "-R", (char *) expr, NULL });
    else if (nodegroup != NULL)
        fp = _jhinno_run_cmd("jhosts", "-w", nodegroup, NULL);
    else if (expr != NULL)
        fp = _jhinno_run_cmd("jhosts", "-w", "-R", expr);
    else
        fp = _jhinno_run_cmd("jhosts", "-w", NULL, NULL);

    if (fp == NULL) {
        err("%p: jhinno: Failed to execute jhosts command: %s\n",
            strerror(errno));
        return NULL;
    }

    return _jhinno_parse_jhosts_fp(fp);
}

/*
 * Parse JH_HOSTS environment variable
 * Format: "hostname1 corecount hostname2 corecount hostname3 corecount..."
 * Example: "ev-hpc-test02 128 ev-hpc-test01 128"
 */
static hostlist_t _jhinno_wcoll_from_jh_hosts(void)
{
    char *env_var = getenv("JH_HOSTS");
    hostlist_t hl = NULL;
    char *copy = NULL;
    char *token = NULL;
    int ret;
    int is_hostname = 1;  /* Start with hostname (odd position) */
    
    if (env_var == NULL || env_var[0] == '\0') {
        return NULL;
    }
    
    /* Make a copy since strtok modifies the string */
    copy = strdup(env_var);
    if (copy == NULL) {
        err("%p: jhinno: Failed to allocate memory for JH_HOSTS\n");
        return NULL;
    }
    
    /* Parse: hostname corecount hostname corecount ... */
    token = strtok(copy, " \t");
    while (token != NULL) {
        /* Every odd token is a hostname, even token is corecount (skip) */
        if (strlen(token) > 0) {
            if (is_hostname) {
                /* This is a hostname */
                if (hl == NULL) {
                    hl = hostlist_create(token);
                    if (hl == NULL) {
                        err("%p: jhinno: Failed to create hostlist\n");
                        free(copy);
                        return NULL;
                    }
                } else {
                    ret = hostlist_push_host(hl, token);
                    if (ret < 0) {
                        err("%p: jhinno: Failed to add host to list\n");
                    }
                }
                is_hostname = 0;  /* Next token is corecount */
            } else {
                /* This is corecount, skip it */
                is_hostname = 1;  /* Next token is hostname */
            }
        }
        
        token = strtok(NULL, " \t");
    }
    
    if (copy)
        free(copy);
    
    if (hl)
        hostlist_uniq(hl);
    
    return hl;
}

/*
 * Main function to get node list from various sources.
 *
 * NOTE: This is a ModReadWcollF callback -- it must return the hostlist
 * (or NULL), NOT an int.  The framework in src/pdsh/mod.c assigns the
 * return value directly to a hostlist_t, so returning -1 here would be
 * interpreted as a bogus pointer.  Fatal errors use errx() (exits).
 *
 * Source precedence (first hit wins):
 *   1. JH_HOSTS environment variable
 *   2. -j options / JOBS_JOBID environment variable
 */
static hostlist_t mod_jhinno_wcoll(opt_t *opt)
{
    hostlist_t hl = NULL;
    hostlist_t tmp_hl = NULL;
    ListIterator li = NULL;
    char *job = NULL;
    const char *group_filter = filter_expression; /* expr applied to groups */
    int ret;

    if (job_list && opt->wcoll) {
        errx("%p: do not specify -j with any other node selection option.\n");
    }

    /* First, try JH_HOSTS environment variable */
    if (job_list == NULL) {
        hl = _jhinno_wcoll_from_jh_hosts();
        if (hl != NULL)
            return hl;
    }

    /* Then try JOBS_JOBID or -j options */
    if (job_list == NULL) {
        char *env_var = getenv("JOBS_JOBID");
        if (env_var != NULL) {
            /* Parse single jobid from env var */
            if (_is_resource_request_string(env_var)) {
                /* Same conflict rule as the -j resource string */
                if (filter_expression != NULL) {
                    errx("%p: jhinno: Cannot specify resource request string in "
                         "JOBS_JOBID together with the -F option\n");
                }
                if (!_validate_expr_string(env_var)) {
                    errx("%p: jhinno: invalid character in JOBS_JOBID: '%s'\n",
                         env_var);
                }
                hl = _jhinno_wcoll_jhosts(NULL, env_var);
            } else if (_is_jobid_numeric(env_var)) {
                hl = _jhinno_wcoll_from_jobid(env_var);
            } else if (strcmp(env_var, "all") == 0) {
                hl = _jhinno_wcoll_jhosts(NULL, filter_expression);
            } else {
                if (!_validate_query_string(env_var)) {
                    errx("%p: jhinno: invalid character in JOBS_JOBID: '%s'\n",
                         env_var);
                }
                hl = _jhinno_wcoll_jhosts(env_var, group_filter);
            }
        }
    } else {
        /*
         * Process the -j list.  A resource request expression inside the
         * list ("c9A75,select[mem>1000]") is NOT queried as a separate
         * all-nodes query: it is applied as a jhosts -R filter to the
         * other entries, so the result is "hosts in the group matching
         * the expression" (intersection), as documented.  Two passes:
         * first pull any expression out of the list (it may appear
         * before or after the groups it filters), then query.
         */
        li = list_iterator_create(job_list);
        if (li == NULL) {
            errx("%p: jhinno: Failed to create iterator\n");
        }

        /* Pass 1: extract (and validate) the resource request expression */
        while ((job = list_next(li))) {
            if (job == NULL || !_is_resource_request_string(job))
                continue;

            if (!_validate_expr_string(job)) {
                errx("%p: jhinno: invalid character in -j expression: '%s'\n",
                     job);
            }
            if (group_filter != NULL && strcmp(group_filter, job) != 0) {
                errx("%p: jhinno: only one resource request string is "
                     "allowed in the -j list\n");
            }
            group_filter = job;
        }
        list_iterator_destroy(li);

        /* Pass 2: query every non-expression entry with the filter */
        li = list_iterator_create(job_list);
        if (li == NULL) {
            errx("%p: jhinno: Failed to create iterator\n");
        }

        while ((job = list_next(li))) {
            if (job == NULL || job[0] == '\0')
                continue;

            if (_is_resource_request_string(job))
                continue;   /* already applied as group_filter */

            if (strcmp(job, "all") == 0) {
                tmp_hl = _jhinno_wcoll_jhosts(NULL, group_filter);
            } else if (_is_jobid_numeric(job)) {
                tmp_hl = _jhinno_wcoll_from_jobid(job);
            } else {
                if (!_validate_query_string(job)) {
                    errx("%p: jhinno: invalid character in -j argument: '%s'\n",
                         job);
                }
                tmp_hl = _jhinno_wcoll_jhosts(job, group_filter);
            }

            if (tmp_hl) {
                if (hl == NULL) {
                    hl = tmp_hl;
                } else {
                    ret = hostlist_push_list(hl, tmp_hl);
                    if (ret < 0) {
                        err("%p: jhinno: Failed to merge hostlists\n");
                    }
                    hostlist_destroy(tmp_hl);
                    tmp_hl = NULL;
                }
            }
        }
        list_iterator_destroy(li);

        /*
         * Expression-only list ("-j select[mem>1000]"): no group to
         * filter, so the expression is a standalone all-nodes query
         * (README.jhinno "Resource Request Strings" examples 1-6).
         */
        if (hl == NULL && group_filter != NULL)
            hl = _jhinno_wcoll_jhosts(NULL, group_filter);
    }

    if (hl)
        /* Final deduplication to handle overlapping nodes from multiple sources */
        hostlist_uniq(hl);

    return hl;
}

/*
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
