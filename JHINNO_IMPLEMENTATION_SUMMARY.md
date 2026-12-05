# JHINNO Module Implementation Summary

> This document reflects jhinno module **v1.5**. For user-facing usage
> documentation see `README.jhinno` (English) and `README_jhinno_cn.md`
> (Chinese); this file is the implementation overview.

## Overview

The `jhinno` module integrates pdsh with the JHINNO (景行) Unischeduler
job scheduler. It builds pdsh's working collective (wcoll) from
`jjobs` and `jhosts` commands, supporting job IDs, node groups,
all-nodes queries and resource request expressions.

## Implementation Details

### Files Created/Modified

1. **`src/modules/jhinno.c` + `jhinno_exec.c`/`jhinno_parse.c`/
   `jhinno_exclude.c`/`jhinno_priv.h`** — module source code (split in v1.5,
   one concern per unit)
   - Job ID, node group, all-nodes and resource-expression queries
   - fork/execvp command execution (no shell involved)
   - Strict input validation for all user-supplied arguments
   - `-F` filter and `-J` include-unknown options
   - JOBS_JOBID / JH_HOSTS environment variable support

2. **`config/ac_jhinno.m4`** — autoconf support
   - `--with-jhinno` configure flag; checks for jjobs/jhosts
   - Defines HAVE_JHINNO and enables the static-module build

3. **`tests/t1004-jhinno.sh`** — integration tests (9 cases)
   - Requires a real (or mocked) jjobs/jhosts; skips otherwise

4. **`tests/t9001-jhinno-security.sh`** — security & semantics tests
   - Injection-vector cases (metacharacters must be rejected)
   - Group + filter intersection semantics (`-j group -F expr`,
     `-j group,expr`, standalone expression, JOBS_JOBID variant)

5. **Documentation** — `README.jhinno`, `README_jhinno_cn.md`,
   `README.modules` entry

## Features Implemented

### 1. Query by Numeric Job ID
```bash
pdsh -j 64882 hostname
```
- Runs `jjobs -o exec_host:4096 <jobid>`
- Parses output format: `64*ev-hpc-compute098:64*ev-hpc-compute164`
- Extracts node names, ignoring the CPU-count prefix
- Waiting jobs (EXEC_HOST `-`) are filtered out

### 2. Query by Job Group
```bash
pdsh -j c9A75 hostname
```
- Runs `jhosts -w <group>` and parses the `HOST_NAME STATUS ...` rows

### 3. Query All Nodes
```bash
pdsh -j all hostname
```
- Runs `jhosts -w`
- Hosts whose STATUS is "unknown"/"unk" are skipped by default

### 4. Include Unknown Hosts (-J)
```bash
pdsh -j all -J hostname
```
- `-J` keeps hosts in unknown status
- (The long option `--jhinno-include-unknown` from v1.1 was never
  functional — pdsh's getopt has no long-option support — and was
  replaced by `-J` in v1.4)

### 5. Host Exclusion (-X, v1.5)
```bash
pdsh -j all -X closed hostname
pdsh -j all -X "NJOBS>0" hostname
pdsh -j all -X "select[mem>1000]" hostname
pdsh -j c9A75 -X "closed,NJOBS>0" hostname
```
- Three spec shapes, detected per comma-separated item:
  - bare word -> status rule (exact + family: `closed` matches `closed_*`)
  - `COLUMN OP VALUE` -> numeric column condition on `jhosts -w` output
  - `select[...]` -> expression rule (jhosts -R match set is subtracted)
- Applies to every source. Job-id / JH_HOSTS sources get one extra
  `jhosts -w <hosts>` query so row rules can match.
- Column rules resolve column indices from the jhosts header (case-
  insensitive); unknown columns warn once and match nothing.

### 6. Resource Request Expressions
```bash
pdsh -j "select[mem>1000]" hostname
pdsh -j all -F "select[gpus>0]" hostname
pdsh -j "c9A75,select[mem>1000]" hostname
```
- `select[] order[] rusage[] span[]` segments supported
- `-F <expr>` appends `-R <expr>` to the jhosts invocation
- Combined with a group (`-j group -F expr` or `-j group,expr`) the
  expression is applied *inside* the group (intersection)
- A standalone expression in `-j` is an all-nodes `-R` query
- A resource request string may not be combined with `-F` (error)

### 7. Environment Variables
```bash
export JOBS_JOBID=64882        # job id, group, "all" or expression
export JH_HOSTS="node1 128 node2 256"
```
- JH_HOSTS takes precedence over JOBS_JOBID when both are set and
  neither `-j` was given

### 8. Multiple Sources
```bash
pdsh -j 64882,c9A75,all hostname
```
- Comma-separated list; results merged and deduplicated
- At most one resource request expression per list; it filters the
  other entries

## Architecture

```
jhinno.c (382 lines)              -- module interface
├── mod_jhinno_init()/exit()      - lifecycle
├── mod_jhinno_wcoll()            - ModReadWcollF callback (returns hostlist_t)
└── jhinno_process_opt()          - option processing (-j / -F / -J / -X)

jhinno_exec.c (270 lines)         -- validation and command execution
├── jhinno_validate_string()      - token/expression allowlist
├── jhinno_is_resource_request_string() / jhinno_is_jobid_numeric()
├── jhinno_popen_argv()/jhinno_pclose_argv()  - fork/execvp pipe helpers
├── jhinno_run_cmd()/jhinno_run_cmd_argv()    - argv builders
├── jhinno_debug_cmd()            - -d command tracing
└── jhinno_split_fields()         - jhosts -w row tokenizer

jhinno_parse.c (395 lines)        -- output parsing and source queries
├── jhinno_parse_jhosts_fp()      - single parser for all jhosts -w output
├── jhinno_jhosts_query()/jhinno_wcoll_jhosts()
├── jhinno_wcoll_from_jobid()     - jjobs query + N*host parsing
└── jhinno_wcoll_from_jh_hosts()  - JH_HOSTS env parsing

jhinno_exclude.c (482 lines)      -- -X exclusion rules
├── jhinno_excl_specs_parse()     - spec parsing (status / column / expr)
├── jhinno_row_excluded()         - row-level status + column evaluation
├── jhinno_excl_apply_row_rules() - rules for jobid/JH_HOSTS sources
└── jhinno_excl_apply_exprs()     - expression difference

jhinno_priv.h (98 lines)          -- shared declarations (internal, not installed)
```

### Data Flow

1. User runs `pdsh -j <target> <command>`
2. Option parser calls `jhinno_process_opt()`
3. After option processing, the framework calls `mod_jhinno_wcoll()`
4. Based on source precedence (JH_HOSTS, then -j/JOBS_JOBID) the
   matching helper builds a `jjobs ...` or `jhosts ...` argv
5. `_popen_argv()` forks and execvp()s the command — **no shell**
6. Output parsed into a hostlist and returned to the framework
7. pdsh proceeds with command execution

### Unknown-Status Filtering and -X Exclusion

When parsing `jhosts -w` output:
1. The header line is used to resolve -X column indices
2. For each data row: split into fields (HOST_NAME, STATUS, ...)
3. If STATUS is "unknown"/"unk" and -J was not given, skip the row
4. If the row matches any -X status/column rule, skip it
5. Remove duplicates with hostlist_uniq()
6. After the hostlist is assembled, -X expression rules subtract their
   `jhosts -R` match set

### Diagnostics (v1.5)

- Missing command, nonzero exit and empty output each get their own
  message (`command not found or not executable`, `jhosts command exited
  with status N`, `no host rows in jhosts output`).
- With `-d`, every executed jhosts/jjobs command line is printed as
  `jhinno: exec: <argv...>`.
- A one-line summary is printed on stderr after resolution:
  `jhinno: N hosts from <source> (M excluded)`.

## Security Considerations

1. **No shell**: commands run via fork + execvp with an argv array.
   User input can never be interpreted by a shell (v1.4 replaced the
   former popen()-based construction).
2. **Input validation**: strict allowlists for job ids/group names and
   for resource request expressions; sequencing metacharacters
   (`` ` `` `;` `\` CR LF) are rejected before any command runs.
3. **Privilege requirements**: none beyond the underlying rcmd
   mechanism; follows pdsh's privilege model.

## Compatibility

### Module Conflicts

The jhinno module conflicts with:
- **slurm module**: both use the `-j` option
- **torque module**: both use the `-j` option

Do not enable jhinno, slurm and torque simultaneously.

### Dependencies

- **Runtime**: jjobs, jhosts commands in PATH
- **Build**: autoconf/automake/libtool only
- **Libraries**: none beyond libcommon (hostlist, list, err, xmalloc)

## Testing

```bash
./configure --with-jhinno && make

cd tests
./t1004-jhinno.sh             # functional + diagnostics (mock-based)
./t9001-jhinno-security.sh    # security + semantics (mock-based)
```

Both suites are mock-based (v1.5): they install their own jhosts/jjobs
mocks and run on any machine without a real JHINNO scheduler. The mocks
exercise status filtering, column conditions, expression exclusion and
the diagnostic messages.

## Build Instructions

```bash
./bootstrap
./configure --with-jhinno --with-ssh   # or --enable-static-modules
make && make install
pdsh -L | grep jhinno                  # verify the module is loaded
```

## Known Limitations

1. **No caching** — every query runs the external command.
2. **No batch query** — one command per job/group.
3. **External dependency** — jjobs/jhosts must be in PATH.
4. **Module conflicts** — cannot coexist with slurm/torque (`-j`).
