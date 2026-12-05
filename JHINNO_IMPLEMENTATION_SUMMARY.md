# JHINNO Module Implementation Summary

> This document reflects jhinno module **v1.4**. For user-facing usage
> documentation see `README.jhinno` (English) and `README_jhinno_cn.md`
> (Chinese); this file is the implementation overview.

## Overview

The `jhinno` module integrates pdsh with the JHINNO (景行) Unischeduler
job scheduler. It builds pdsh's working collective (wcoll) from
`jjobs` and `jhosts` commands, supporting job IDs, node groups,
all-nodes queries and resource request expressions.

## Implementation Details

### Files Created/Modified

1. **`src/modules/jhinno.c`** — module source code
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

### 5. Resource Request Expressions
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

### 6. Environment Variables
```bash
export JOBS_JOBID=64882        # job id, group, "all" or expression
export JH_HOSTS="node1 128 node2 256"
```
- JH_HOSTS takes precedence over JOBS_JOBID when both are set and
  neither `-j` was given

### 7. Multiple Sources
```bash
pdsh -j 64882,c9A75,all hostname
```
- Comma-separated list; results merged and deduplicated
- At most one resource request expression per list; it filters the
  other entries

## Architecture

```
jhinno module
├── mod_jhinno_init()          - Module initialization
├── mod_jhinno_exit()          - Module cleanup
├── mod_jhinno_wcoll()         - ModReadWcollF callback (returns hostlist_t)
├── jhinno_process_opt()       - Option processing (-j / -F / -J)
└── Helpers:
    ├── _jhinno_wcoll_from_jobid()  - jjobs query + N*host parsing
    ├── _jhinno_wcoll_jhosts()      - unified jhosts -w [group] [-R expr]
    ├── _jhinno_parse_jhosts_fp()   - single parser for all jhosts output
    ├── _jhinno_wcoll_from_jh_hosts() - JH_HOSTS env parsing
    ├── _popen_argv()/_pclose_argv()  - fork/execvp pipe helpers
    ├── _jhinno_run_cmd()             - argv builder
    ├── _validate_string()            - token/expression allowlist
    ├── _is_resource_request_string() - select[/order[/rusage[/span[ detection
    └── _is_jobid_numeric()           - numeric job-id detection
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

### Unknown-Status Filtering

When parsing `jhosts -w` output:
1. Skip the header line
2. For each data row: take HOST_NAME (first field), then STATUS
   (second field, via continued strtok)
3. If STATUS is "unknown"/"unk" and -J was not given, skip the row
4. Remove duplicates with hostlist_uniq()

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
./t1004-jhinno.sh             # integration (needs jjobs/jhosts)
./t9001-jhinno-security.sh    # security + semantics
```

Both suites skip when jjobs/jhosts are unavailable (except the
group-filter semantics cases in t9001, which install their own mock).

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
