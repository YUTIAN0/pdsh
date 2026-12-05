/*
 *****************************************************************************
 *  jhinno_priv.h -- shared declarations for the jhinno module compilation
 *  units (jhinno.c, jhinno_exec.c, jhinno_parse.c, jhinno_exclude.c).
 *
 *  Internal header: not installed.
 *****************************************************************************
 */

#ifndef _JHINNO_PRIV_H
#define _JHINNO_PRIV_H

#include <stdio.h>
#include "src/common/hostlist.h"
#include "src/common/list.h"

/* ---------------------------------------------------------------------
 *  Shared state (defined in jhinno.c)
 * ---------------------------------------------------------------------
 */
extern int jhinno_debug;           /* trace executed commands            */
extern int jhinno_hosts_excluded;  /* hosts dropped by -X / -J filtering */
extern int jhinno_include_unknown; /* keep "unknown" status hosts        */

/* ---------------------------------------------------------------------
 *  jhinno_exec.c -- validation and safe command execution
 * ---------------------------------------------------------------------
 */
typedef enum {
    VALIDATE_TOKEN = 0,     /* job id or node group name   */
    VALIDATE_EXPR  = 1      /* resource request expression */
} validate_mode_t;

int jhinno_is_resource_request_string(const char *s);
int jhinno_validate_string(const char *s, validate_mode_t mode);
int jhinno_validate_query_string(const char *s);
int jhinno_validate_expr_string(const char *s);

void jhinno_debug_cmd(const char *cmdname, char *const argv[]);
FILE *jhinno_popen_argv(char *const argv[]);
FILE *jhinno_run_cmd_argv(char *const argv[]);
FILE *jhinno_run_cmd(const char *cmdname, const char *arg1,
                     const char *arg2, const char *arg3);
/* Returns 0 on success, positive exit code, or -1 if not executable. */
int jhinno_pclose_argv(FILE *fp);
int jhinno_split_fields(char *line, char *fields[], int maxfields);

/* ---------------------------------------------------------------------
 *  jhinno_exclude.c -- -X exclusion rules
 * ---------------------------------------------------------------------
 */

/*
 * -X exclusion rules (one per comma-separated spec):
 *   bare word        -> status rule (matches status or its closed_* family)
 *   NAME OP VALUE    -> column condition on a jhosts -w column
 *   select[...]      -> expression rule (jhosts -R query, subtracted)
 */
typedef enum { EXCL_STATUS = 0, EXCL_COLUMN = 1, EXCL_EXPR = 2 } excl_kind_t;

typedef enum {
    OP_GT = 0, OP_LT, OP_GE, OP_LE, OP_EQ, OP_NE
} excl_op_t;

typedef struct {
    excl_kind_t kind;
    char *name;         /* status name, column name, or expression */
    excl_op_t op;       /* EXCL_COLUMN only */
    double value;       /* EXCL_COLUMN only */
    int col_idx;        /* resolved header column index, -1 = not found */
    int warned;         /* unknown-column warning already printed */
} excl_rule_t;

int  jhinno_excl_specs_parse(const char *arg);
void jhinno_excl_cleanup(void);
int  jhinno_have_row_rules(void);
void jhinno_excl_resolve_columns(char *const colnames[], int ncolnames);
int  jhinno_row_excluded(char *const fields[], int nfields);
void jhinno_excl_apply_row_rules(hostlist_t hl);
void jhinno_excl_apply_exprs(hostlist_t hl);

/* ---------------------------------------------------------------------
 *  jhinno_parse.c -- jhosts/jjobs output parsing and source queries
 * ---------------------------------------------------------------------
 */
hostlist_t jhinno_parse_jhosts_fp(FILE *fp, int apply_filters);
hostlist_t jhinno_jhosts_query(const char *nodegroup, const char *expr,
                               int apply_filters);
hostlist_t jhinno_wcoll_jhosts(const char *nodegroup, const char *expr);
int jhinno_is_jobid_numeric(const char *s);
hostlist_t jhinno_wcoll_from_jobid(const char *jobid);
hostlist_t jhinno_wcoll_from_jh_hosts(void);

#endif /* !_JHINNO_PRIV_H */

/*
 * vi: tabstop=4 shiftwidth=4 expandtab
 */
