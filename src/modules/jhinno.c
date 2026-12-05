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

/*
 *  Main module interface for the jhinno module (option handling and the
 *  ModReadWcollF callback).  Supporting units:
 *    jhinno_exec.c    -- validation and fork/execvp command execution
 *    jhinno_parse.c   -- jhosts/jjobs output parsing and source queries
 *    jhinno_exclude.c -- -X exclusion rules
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

#include "src/common/hostlist.h"
#include "src/common/split.h"
#include "src/common/err.h"
#include "src/common/xmalloc.h"
#include "src/pdsh/mod.h"
#include "src/pdsh/opt.h"
#include "src/modules/jhinno_priv.h"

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
int jhinno_include_unknown = 0;  /* Include UNKNOWN status nodes when -j all */
static char *filter_expression = NULL;  /* Filter expression for -F option */
int jhinno_debug = 0;     /* Set from opt->debug: trace executed cmds */
int jhinno_hosts_excluded = 0;   /* Hosts dropped by -X / default filtering */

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
    { 'X', "spec,...",
      "Exclude hosts by status family (e.g. -X closed), column condition "
      "(e.g. -X \"NJOBS>0\", \"GPUS=0\", \"MAX<64\"), or resource expression "
      "(e.g. -X \"select[mem>1000]\" -- removes hosts matching it). "
      "Multiple specs may be comma-separated or given via repeated -X.",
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
    jhinno_excl_cleanup();
    return 0;
}

static int jhinno_process_opt(opt_t *pdsh_opts, int opt, char *arg)
{
    switch (opt) {
    case 'j':
        if (arg == NULL)
            return 0;

        /* -j takes either a plain token list (ids/groups) or a resource
         * request expression; validate per shape. */
        if (jhinno_is_resource_request_string(arg)) {
            if (!jhinno_validate_expr_string(arg)) {
                err("%p: jhinno: invalid character in -j expression: '%s'\n", arg);
                err("%p: jhinno: shell metacharacters (` ; \\ newline) are not allowed\n");
                return -1;
            }
        } else if (!jhinno_validate_query_string(arg)) {
            err("%p: jhinno: invalid character in -j argument: '%s'\n", arg);
            err("%p: jhinno: job ids and group names may contain only "
                "alphanumerics and , . _ - * [ ]\n");
            return -1;
        }

        /* Check for conflict with -F option */
        if (jhinno_is_resource_request_string(arg) && filter_expression != NULL) {
            err("%p: jhinno: Cannot specify resource request string with both -j and -F options\n");
            err("%p: jhinno: Use either '-j \"expression\"' OR '-j group -F \"expression\"', not both\n");
            return -1;
        }

        job_list = list_split_append(job_list, ",", arg);
        break;
    case 'F':  /* Filter expression for jhosts -R */
        if (arg != NULL && arg[0] != '\0') {
            if (!jhinno_validate_expr_string(arg)) {
                err("%p: jhinno: invalid character in -F expression: '%s'\n", arg);
                err("%p: jhinno: shell metacharacters (` ; \\ newline) are not allowed\n");
                return -1;
            }
            /* Check for conflict with -j option that already has a resource request string */
            if (job_list != NULL) {
                ListIterator li = list_iterator_create(job_list);
                char *job;
                while ((job = list_next(li))) {
                    if (job != NULL && jhinno_is_resource_request_string(job)) {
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
        jhinno_include_unknown = 1;
        break;
    case 'X':  /* exclude hosts by status / column condition / expression */
        if (jhinno_excl_specs_parse(arg) < 0)
            return -1;
        break;
    default:
        break;
    }
    return 0;
}

static hostlist_t mod_jhinno_wcoll(opt_t *opt)
{
    hostlist_t hl = NULL;
    hostlist_t tmp_hl = NULL;
    ListIterator li = NULL;
    char *job = NULL;
    const char *group_filter = filter_expression; /* expr applied to groups */
    int ret;
    const char *source_desc = "all";
    int need_row_check = 0;   /* a source without jhosts rows contributed */

    jhinno_debug = (opt != NULL && opt->debug) ? 1 : 0;

    if (job_list && opt->wcoll) {
        errx("%p: do not specify -j with any other node selection option.\n");
    }

    /* First, try JH_HOSTS environment variable */
    if (job_list == NULL) {
        hl = jhinno_wcoll_from_jh_hosts();
        if (hl != NULL) {
            source_desc = "JH_HOSTS";
            need_row_check = 1;
            goto finish;
        }
    }

    /* Then try JOBS_JOBID or -j options */
    if (job_list == NULL) {
        char *env_var = getenv("JOBS_JOBID");
        if (env_var != NULL) {
            source_desc = "JOBS_JOBID";
            /* Parse single jobid from env var */
            if (jhinno_is_resource_request_string(env_var)) {
                /* Same conflict rule as the -j resource string */
                if (filter_expression != NULL) {
                    errx("%p: jhinno: Cannot specify resource request string in "
                         "JOBS_JOBID together with the -F option\n");
                }
                if (!jhinno_validate_expr_string(env_var)) {
                    errx("%p: jhinno: invalid character in JOBS_JOBID: '%s'\n",
                         env_var);
                }
                hl = jhinno_wcoll_jhosts(NULL, env_var);
            } else if (jhinno_is_jobid_numeric(env_var)) {
                hl = jhinno_wcoll_from_jobid(env_var);
                need_row_check = 1;
            } else if (strcmp(env_var, "all") == 0) {
                hl = jhinno_wcoll_jhosts(NULL, filter_expression);
            } else {
                if (!jhinno_validate_query_string(env_var)) {
                    errx("%p: jhinno: invalid character in JOBS_JOBID: '%s'\n",
                         env_var);
                }
                hl = jhinno_wcoll_jhosts(env_var, group_filter);
            }
        }
    } else {
        source_desc = "-j list";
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
            if (job == NULL || !jhinno_is_resource_request_string(job))
                continue;

            if (!jhinno_validate_expr_string(job)) {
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

            if (jhinno_is_resource_request_string(job))
                continue;   /* already applied as group_filter */

            source_desc = job;   /* summary names the queried target */

            if (strcmp(job, "all") == 0) {
                tmp_hl = jhinno_wcoll_jhosts(NULL, group_filter);
            } else if (jhinno_is_jobid_numeric(job)) {
                tmp_hl = jhinno_wcoll_from_jobid(job);
                need_row_check = 1;
            } else {
                if (!jhinno_validate_query_string(job)) {
                    errx("%p: jhinno: invalid character in -j argument: '%s'\n",
                         job);
                }
                tmp_hl = jhinno_wcoll_jhosts(job, group_filter);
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
        if (hl == NULL && group_filter != NULL) {
            source_desc = group_filter;
            hl = jhinno_wcoll_jhosts(NULL, group_filter);
        }
    }

finish:
    if (hl) {
        /* Sources without their own jhosts rows (job ids, JH_HOSTS) need
         * one extra jhosts query so -X status/column rules can apply. */
        if (need_row_check)
            jhinno_excl_apply_row_rules(hl);

        /* -X expression rules subtract their jhosts -R match set. */
        jhinno_excl_apply_exprs(hl);

        /* Final deduplication to handle overlapping nodes from multiple sources */
        hostlist_uniq(hl);

        if (jhinno_hosts_excluded > 0)
            err("%p: jhinno: %d hosts from %s (%d excluded)\n",
                hostlist_count(hl), source_desc, jhinno_hosts_excluded);
        else
            err("%p: jhinno: %d hosts from %s\n",
                hostlist_count(hl), source_desc);
    }

    return hl;
}

/*

/*
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
