/*
 *****************************************************************************
 *  jhinno_parse.c -- jhosts/jjobs output parsing and node source queries
 *  for the jhinno module.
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

#include "src/common/err.h"
#include "src/common/hostlist.h"
#include "src/modules/jhinno_priv.h"

/*
 * Parse the stdout of "jhosts -w ..." (already opened via jhinno_run_cmd).
 *
 * Format: first line is a header; each data row is
 *     HOST_NAME STATUS JL/U MAX ...
 * Rows are skipped when their STATUS is "unknown"/"unk" (unless -J) and
 * when they match a -X status/column rule.
 *
 * apply_filters=0 parses every data row untouched (used for -X expression
 * difference queries, where the full match set is needed).
 *
 * Takes ownership of fp (closes it, like pclose).
 * Returns a new hostlist (possibly empty if the command produced no
 * usable rows), or NULL on a parse/alloc failure.
 */
hostlist_t jhinno_parse_jhosts_fp(FILE *fp, int apply_filters)
{
    char line[8192];  /* Large buffer for long host lists */
    char *colnames[64];
    int ncolnames = 0;
    hostlist_t hl = NULL;
    int rows_seen = 0;
    int ret;
    int rc;

    if (fp == NULL)
        return NULL;

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *fields[64];
        int nfields;

        /* Remove newline; skip empty lines */
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0')
            continue;

        nfields = jhinno_split_fields(line, fields, 64);
        if (nfields == 0)
            continue;

        /* First line is the header: column names for -X conditions */
        if (ncolnames == 0) {
            int i;
            if (nfields > 64)
                nfields = 64;
            for (i = 0; i < nfields; i++)
                colnames[i] = fields[i];
            ncolnames = nfields;
            if (apply_filters)
                jhinno_excl_resolve_columns(colnames, ncolnames);
            continue;
        }

        rows_seen++;

        if (apply_filters && nfields >= 2) {
            /* Default filter: skip unknown/unk unless -J */
            if (!jhinno_include_unknown &&
                (strcasecmp(fields[1], "unknown") == 0 ||
                 strcasecmp(fields[1], "unk") == 0)) {
                jhinno_hosts_excluded++;
                continue;
            }
            if (jhinno_row_excluded(fields, nfields)) {
                jhinno_hosts_excluded++;
                continue;
            }
        }

        if (hl == NULL) {
            hl = hostlist_create(fields[0]);
            if (hl == NULL) {
                err("%p: jhinno: Failed to create hostlist\n");
                jhinno_pclose_argv(fp);
                return NULL;
            }
        } else {
            ret = hostlist_push_host(hl, fields[0]);
            if (ret < 0) {
                err("%p: jhinno: Failed to add host to list\n");
                /* Continue with other hosts */
            }
        }
    }

    rc = jhinno_pclose_argv(fp);
    if (rc < 0)
        err("%p: jhinno: Failed to execute jhosts command\n");
    else if (rc > 0)
        err("%p: jhinno: jhosts command exited with status %d\n", rc);

    if (rc == 0 && rows_seen == 0)
        err("%p: jhinno: no host rows in jhosts output\n");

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
hostlist_t jhinno_jhosts_query(const char *nodegroup,
                                       const char *expr,
                                       int apply_filters)
{
    FILE *fp;

    if (nodegroup != NULL && !jhinno_validate_query_string(nodegroup)) {
        err("%p: jhinno: invalid character in node group: '%s'\n", nodegroup);
        return NULL;
    }
    if (expr != NULL && !jhinno_validate_expr_string(expr)) {
        err("%p: jhinno: invalid character in resource request string: '%s'\n",
            expr);
        return NULL;
    }

    if (nodegroup != NULL && expr != NULL)
        fp = jhinno_run_cmd_argv((char *const[]) {
            (char *) "jhosts", (char *) "-w", (char *) nodegroup,
            (char *) "-R", (char *) expr, NULL });
    else if (nodegroup != NULL)
        fp = jhinno_run_cmd("jhosts", "-w", nodegroup, NULL);
    else if (expr != NULL)
        fp = jhinno_run_cmd("jhosts", "-w", "-R", expr);
    else
        fp = jhinno_run_cmd("jhosts", "-w", NULL, NULL);

    if (fp == NULL) {
        err("%p: jhinno: Failed to execute jhosts command: %s\n",
            strerror(errno));
        return NULL;
    }

    return jhinno_parse_jhosts_fp(fp, apply_filters);
}

hostlist_t jhinno_wcoll_jhosts(const char *nodegroup,
                                       const char *expr)
{
    return jhinno_jhosts_query(nodegroup, expr, 1);
}

/*
 * Check if string is a pure number (job id)
 */
int jhinno_is_jobid_numeric(const char *s)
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
hostlist_t jhinno_wcoll_from_jobid(const char *jobid)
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

    if (!jhinno_validate_query_string(jobid)) {
        err("%p: jhinno: invalid character in jobid: '%s'\n", jobid);
        return NULL;
    }

    fp = jhinno_run_cmd("jjobs", "-o", "exec_host:4096", jobid);
    if (fp == NULL) {
        err("%p: jhinno: Failed to execute jjobs command: %s\n", strerror(errno));
        return NULL;
    }
    
    /* Skip header line */
    if (fgets(line, sizeof(line), fp) == NULL) {
        err("%p: jhinno: No output from jjobs\n");
        jhinno_pclose_argv(fp);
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
                jhinno_pclose_argv(fp);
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
                        jhinno_pclose_argv(fp);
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
        if (jhinno_pclose_argv(fp) != 0) {
            err("%p: jhinno: jjobs command failed\n");
        }
    }
    
    if (hl)
        hostlist_uniq(hl);
    
    return hl;
}
/*
 * Parse JH_HOSTS environment variable
 * Format: "hostname1 corecount hostname2 corecount hostname3 corecount..."
 * Example: "ev-hpc-test02 128 ev-hpc-test01 128"
 */
hostlist_t jhinno_wcoll_from_jh_hosts(void)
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
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
