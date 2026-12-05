/*
 *****************************************************************************
 *  jhinno_exclude.c -- -X host exclusion rules for the jhinno module.
 *
 *  Three rule shapes are supported (see jhinno_priv.h):
 *    bare word      -> status rule (exact + family match)
 *    COL OP VALUE   -> numeric column condition on jhosts -w output
 *    select[...]    -> expression rule (jhosts -R match set is subtracted)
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
#include "src/common/list.h"
#include "src/common/xmalloc.h"
#include "src/modules/jhinno_priv.h"

static List excl_rules = NULL;   /* List of excl_rule_t */

/*
 * Column-condition operators, longest first for prefix matching.
 */
static int _parse_excl_op(const char *s, excl_op_t *op, const char **rest)
{
    if (strncmp(s, ">=", 2) == 0) { *op = OP_GE; *rest = s + 2; return 1; }
    if (strncmp(s, "<=", 2) == 0) { *op = OP_LE; *rest = s + 2; return 1; }
    if (strncmp(s, "!=", 2) == 0) { *op = OP_NE; *rest = s + 2; return 1; }
    if (strncmp(s, "==", 2) == 0) { *op = OP_EQ; *rest = s + 2; return 1; }
    if (*s == '>') { *op = OP_GT; *rest = s + 1; return 1; }
    if (*s == '<') { *op = OP_LT; *rest = s + 1; return 1; }
    if (*s == '=') { *op = OP_EQ; *rest = s + 1; return 1; }
    return 0;
}

static int _valid_status_token(const char *s)
{
    if (s == NULL || *s == '\0')
        return 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char) *s;
        if (!isalnum(c) && c != '_' && c != '-')
            return 0;
    }
    return 1;
}

static int _valid_column_name(const char *s, size_t len)
{
    size_t i;
    if (len == 0)
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char) s[i];
        if (!isalnum(c) && c != '_')
            return 0;
    }
    return 1;
}

static void _excl_rule_free(void *x)
{
    excl_rule_t *r = (excl_rule_t *) x;

    if (r == NULL)
        return;
    if (r->name)
        free(r->name);
    free(r);
}

/*
 * Parse one -X spec (already split on commas) and append a rule.
 * Shapes:  NAME            -> status rule (family + exact match)
 *          COL OP VALUE    -> column condition (VALUE numeric, "-" == 0)
 *          select[...] ... -> expression rule
 * Returns 0 on success, -1 on invalid spec (message printed).
 */
static int _excl_rule_add(const char *spec)
{
    excl_rule_t *r;
    const char *opstr;
    excl_op_t op;
    char *endp;
    double val;
    size_t namelen;

    if (spec == NULL || *spec == '\0')
        return -1;

    /* Must never contain sequencing metacharacters */
    if (strpbrk(spec, "`;\n\r\\") != NULL) {
        err("%p: jhinno: invalid character in -X spec: '%s'\n", spec);
        return -1;
    }

    r = (excl_rule_t *) calloc(1, sizeof(*r));
    if (r == NULL) {
        err("%p: jhinno: out of memory\n");
        return -1;
    }
    r->col_idx = -1;

    if (jhinno_is_resource_request_string(spec)) {
        if (!jhinno_validate_expr_string(spec)) {
            err("%p: jhinno: invalid character in -X expression: '%s'\n", spec);
            free(r);
            return -1;
        }
        r->kind = EXCL_EXPR;
        r->name = strdup(spec);
    } else {
        /* Find an operator to detect the column form */
        const char *p;
        for (p = spec; *p != '\0'; p++) {
            if (_parse_excl_op(p, &op, &opstr)) {
                namelen = (size_t)(p - spec);
                if (!_valid_column_name(spec, namelen)) {
                    err("%p: jhinno: invalid column name in -X spec: '%s'\n", spec);
                    free(r);
                    return -1;
                }
                /* strip trailing '=' of '==' already handled; value follows */
                while (*opstr == ' ' || *opstr == '\t')
                    opstr++;
                errno = 0;
                val = strtod(opstr, &endp);
                if (endp == opstr || *endp != '\0') {
                    /* allow "-" placeholder for an empty resource value */
                    if (strcmp(opstr, "-") == 0)
                        val = 0.0;
                    else {
                        err("%p: jhinno: invalid numeric value in -X spec: '%s'\n", spec);
                        free(r);
                        return -1;
                    }
                }
                r->kind = EXCL_COLUMN;
                r->op = op;
                r->value = val;
                r->name = malloc(namelen + 1);
                if (r->name == NULL) {
                    err("%p: jhinno: out of memory\n");
                    free(r);
                    return -1;
                }
                memcpy(r->name, spec, namelen);
                r->name[namelen] = '\0';
                break;
            }
        }
        if (r->kind != EXCL_COLUMN && r->name == NULL) {
            /* bare status token */
            if (!_valid_status_token(spec)) {
                err("%p: jhinno: invalid character in -X status: '%s'\n", spec);
                free(r);
                return -1;
            }
            r->kind = EXCL_STATUS;
            r->name = strdup(spec);
        }
    }

    if (r->name == NULL) {
        err("%p: jhinno: out of memory\n");
        free(r);
        return -1;
    }

    if (excl_rules == NULL)
        excl_rules = list_create(_excl_rule_free);

    /* Exclude all matching hosts */
    if (list_append(excl_rules, r) == NULL) {
        err("%p: jhinno: failed to store -X rule\n");
        free(r->name);
        free(r);
        return -1;
    }
    return 0;
}

int jhinno_excl_specs_parse(const char *arg)
{
    char *copy;
    char *tok;
    char *saveptr = NULL;
    int rc = 0;

    if (arg == NULL || *arg == '\0') {
        err("%p: jhinno: -X requires a spec argument\n");
        return -1;
    }

    copy = strdup(arg);
    if (copy == NULL) {
        err("%p: jhinno: out of memory\n");
        return -1;
    }

    for (tok = strtok_r(copy, ",", &saveptr);
         tok != NULL;
         tok = strtok_r(NULL, ",", &saveptr)) {
        if (_excl_rule_add(tok) < 0) {
            rc = -1;
            break;
        }
    }

    free(copy);
    return rc;
}

/*
 * ---------------------------------------------------------------------------
 *  -X row filtering: status family / column condition evaluation
 * ---------------------------------------------------------------------------
 */

/* Match a -X status rule against a STATUS field.
 * Exact match, or family match: rule "closed" matches "closed_Adm".
 * "unk"/"unknown" are synonyms (like the default unknown filter). */
static int _status_matches(const char *rule, const char *status)
{
    size_t rl;

    if (rule == NULL || status == NULL)
        return 0;
    if (strcasecmp(rule, status) == 0)
        return 1;

    rl = strlen(rule);
    if (strncasecmp(rule, status, rl) == 0 && status[rl] == '_')
        return 1;                          /* family: closed -> closed_* */

    if ((strcasecmp(rule, "unk") == 0 || strcasecmp(rule, "unknown") == 0) &&
        (strcasecmp(status, "unk") == 0 || strcasecmp(status, "unknown") == 0))
        return 1;

    return 0;
}

/* Parse a jhosts value field: "-" or empty means 0 (resource not present). */
static double _field_value(const char *s)
{
    char *endp;
    double v;

    if (s == NULL || *s == '\0' || strcmp(s, "-") == 0)
        return 0.0;
    v = strtod(s, &endp);
    if (endp == s)
        return 0.0;
    return v;
}

static int _op_matches(excl_op_t op, double a, double b)
{
    switch (op) {
    case OP_GT: return a >  b;
    case OP_LT: return a <  b;
    case OP_GE: return a >= b;
    case OP_LE: return a <= b;
    case OP_EQ: return a == b;
    case OP_NE: return a != b;
    }
    return 0;
}

/* Resolve column names of the jhosts -w header for all column rules. */
void jhinno_excl_resolve_columns(char *const colnames[], int ncolnames)
{
    ListIterator li;
    excl_rule_t *r;

    if (excl_rules == NULL)
        return;

    li = list_iterator_create(excl_rules);
    while ((r = list_next(li))) {
        int i;

        if (r->kind != EXCL_COLUMN || r->col_idx >= 0)
            continue;
        for (i = 0; i < ncolnames; i++) {
            if (strcasecmp(r->name, colnames[i]) == 0) {
                r->col_idx = i;
                break;
            }
        }
        if (r->col_idx < 0 && !r->warned) {
            err("%p: jhinno: -X column not found in jhosts output: %s\n",
                r->name);
            r->warned = 1;
        }
    }
    list_iterator_destroy(li);
}

/*
 * Evaluate one jhosts data row against the -X rules.
 * fields[0] is HOST_NAME, fields[1] is STATUS.
 * Returns 1 if the host should be excluded.
 */
int jhinno_row_excluded(char *const fields[], int nfields)
{
    ListIterator li;
    excl_rule_t *r;
    int exclude = 0;

    if (excl_rules == NULL || nfields < 2)
        return 0;

    li = list_iterator_create(excl_rules);
    while ((r = list_next(li))) {
        if (r->kind == EXCL_STATUS) {
            if (_status_matches(r->name, fields[1])) {
                exclude = 1;
                break;
            }
        } else if (r->kind == EXCL_COLUMN) {
            if (r->col_idx < 0 || r->col_idx >= nfields)
                continue;               /* unknown column: never matches */
            if (_op_matches(r->op, _field_value(fields[r->col_idx]), r->value)) {
                exclude = 1;
                break;
            }
        }
        /* EXCL_EXPR is applied later as a hostlist difference */
    }
    list_iterator_destroy(li);
    return exclude;
}

int jhinno_have_row_rules(void)
{
    ListIterator li;
    excl_rule_t *r;
    int found = 0;

    if (excl_rules == NULL)
        return 0;

    li = list_iterator_create(excl_rules);
    while ((r = list_next(li))) {
        if (r->kind == EXCL_STATUS || r->kind == EXCL_COLUMN) {
            found = 1;
            break;
        }
    }
    list_iterator_destroy(li);
    return found;
}
/*
 * Apply -X status/column rules to a hostlist built from a source that has
 * no jhosts rows of its own (job ids, JH_HOSTS): query "jhosts -w <hosts>"
 * once and drop every host whose row matches a rule.  Hosts missing from
 * the jhosts output are kept (no information, no exclusion).
 */
void jhinno_excl_apply_row_rules(hostlist_t hl)
{
    char *argv[1024];
    int argc = 0;
    FILE *fp;
    char line[8192];
    char *colnames[64];
    int ncolnames = 0;

    if (hl == NULL || !jhinno_have_row_rules())
        return;

    argv[argc++] = (char *) "jhosts";
    argv[argc++] = (char *) "-w";

    {
        hostlist_iterator_t hi = hostlist_iterator_create(hl);
        char *host;
        while ((host = hostlist_next(hi)) && argc < 1022) {
            argv[argc++] = host;   /* owned copies; freed below */
        }
        hostlist_iterator_destroy(hi);
    }
    argv[argc] = NULL;

    if (argc <= 2)                  /* no hosts to check */
        goto free_argv;

    fp = jhinno_run_cmd_argv(argv);
    if (fp == NULL) {
        err("%p: jhinno: Failed to execute jhosts command: %s\n",
            strerror(errno));
        goto free_argv;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *fields[64];
        int nfields;

        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0')
            continue;

        nfields = jhinno_split_fields(line, fields, 64);
        if (nfields == 0)
            continue;

        if (ncolnames == 0) {
            int i;
            for (i = 0; i < nfields && i < 64; i++)
                colnames[i] = fields[i];
            ncolnames = i;
            jhinno_excl_resolve_columns(colnames, ncolnames);
            continue;
        }

        if (jhinno_row_excluded(fields, nfields)) {
            if (hostlist_delete_host(hl, fields[0]) > 0)
                jhinno_hosts_excluded++;
        }
    }
    jhinno_pclose_argv(fp);

free_argv:
    while (argc > 2)
        free(argv[--argc]);
}
void jhinno_excl_apply_exprs(hostlist_t hl)
{
    ListIterator li;
    excl_rule_t *r;

    if (hl == NULL || excl_rules == NULL)
        return;

    li = list_iterator_create(excl_rules);
    while ((r = list_next(li))) {
        hostlist_t matched;
        hostlist_iterator_t hi;
        char *host;

        if (r->kind != EXCL_EXPR)
            continue;

        /* Match set is computed without -J/-X filters so exclusion
         * covers every host the expression matches. */
        matched = jhinno_jhosts_query(NULL, r->name, 0);
        if (matched == NULL)
            continue;

        hi = hostlist_iterator_create(matched);
        while ((host = hostlist_next(hi))) {
            if (hostlist_delete_host(hl, host) > 0)
                jhinno_hosts_excluded++;
            free(host);
        }
        hostlist_iterator_destroy(hi);
        hostlist_destroy(matched);
    }
    list_iterator_destroy(li);
}

void jhinno_excl_cleanup(void)
{
    if (excl_rules) {
        list_destroy(excl_rules);
        excl_rules = NULL;
    }
}

/*
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
