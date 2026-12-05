#!/bin/bash
#
#  jhinno module tests
#
#  Mock-based: installs its own jhosts/jjobs mocks, so the suite runs on
#  any machine without a real JHINNO scheduler.
#
#  Mock catalog:
#    h1 ok         MAX=128 NJOBS=2 RUN=1 GPUS=8
#    h2 closed_Adm MAX=64  NJOBS=0 GPUS=-
#    h3 closed_Cfg MAX=64  NJOBS=0 GPUS=-
#    h4 unavail    MAX=256 NJOBS=1 RUN=1 GPUS=4
#    h5 unknown    MAX=32  NJOBS=0 GPUS=-
#    h6 ok         MAX=16  NJOBS=0 GPUS=-
#    group c9A75   = h1 h2 h3
#    -R select[mem>1000] keeps h1 h4
#    jjobs 12345   = h1,h2   (64*h1:32*h2)
#    jjobs 555     = h2,h3   (64*h2:32*h3)
#    jjobs 999     = waiting (EXEC_HOST "-")
#

test_description="jhinno module tests"

. ${test_srcdir:-.}/test-lib.sh

MOCKBIN="$PWD/.mockbin"
EMPTYBIN="$PWD/.emptybin"
mkdir -p "$MOCKBIN" "$EMPTYBIN"

cat > "$MOCKBIN/jhosts" <<'MOCK'
#!/bin/bash
# Mock jhosts: jhosts -w [group] [-R expr]
if [ -n "$MOCK_JHOSTS_RC" ]; then
    exit "$MOCK_JHOSTS_RC"
fi
group=""
filter="no"
skip_next="no"
posargs=""
while [ $# -gt 0 ]; do
    if [ "$skip_next" = "yes" ]; then
        skip_next="no"
        shift
        continue
    fi
    case "$1" in
        -w) ;;
        -R) filter="yes"; skip_next="yes" ;;
        *)  posargs="$posargs $1" ;;
    esac
    shift
done
echo "HOST_NAME       STATUS         JL/U     MAX   NJOBS     RUN   SSUSP   USUSP   RSV  OVER_SLOTS    GPUS GPU_SLICES"
if [ -n "$MOCK_JHOSTS_HEADER_ONLY" ]; then
    exit 0
fi
case "$posargs" in
    "")             members="h1 h2 h3 h4 h5 h6" ;;
    *c9A75*)        members="h1 h2 h3" ;;
    *)              members="$posargs" ;;
esac
emit() {
    case "$1" in
        h1) echo "h1              ok                -      128       2       1       0       0     0           0       8          -" ;;
        h2) echo "h2              closed_Adm        -       64       0       0       0       0     0           0       -          -" ;;
        h3) echo "h3              closed_Cfg        -       64       0       0       0       0     0           0       -          -" ;;
        h4) echo "h4              unavail           -      256       1       1       0       0     0           0       4          -" ;;
        h5) echo "h5              unknown           -       32       0       0       0       0     0           0       -          -" ;;
        h6) echo "h6              ok                -       16       0       0       0       0     0           0       -          -" ;;
    esac
}
for m in $members; do
    if [ "$filter" = "yes" ]; then
        case "$m" in
            h1|h4) emit "$m" ;;
        esac
    else
        emit "$m"
    fi
done
exit 0
MOCK

cat > "$MOCKBIN/jjobs" <<'MOCK'
#!/bin/bash
# Mock jjobs: jjobs -o exec_host:4096 <jobid>
id=""
for a in "$@"; do id="$a"; done
case "$id" in
    12345) echo "EXEC_HOST"; echo "64*h1:32*h2" ;;
    555)   echo "EXEC_HOST"; echo "64*h2:32*h3" ;;
    999)   echo "EXEC_HOST"; echo "-" ;;
    888)   exit 3 ;;
    777)   echo "EXEC_HOST" ;;
    *)     echo "EXEC_HOST"; echo "-" ;;
esac
exit 0
MOCK

chmod +x "$MOCKBIN/jhosts" "$MOCKBIN/jjobs"
export PATH="$MOCKBIN:$PATH"

_wcoll_targets() {
    pdsh -R exec "$@" -Q true 2>/dev/null \
        | awk "/-- Target nodes/{getline; print}"
}

_wcoll_count() {
    local w n
    w=$(_wcoll_targets "$@")
    n=0
    if [ -n "$w" ] && [ "$w" != "none" ]; then
        n=$(echo "$w" | tr "," "\n" | grep -c .)
    fi
    echo "$n"
}

# ---------------------------------------------------------------------------
# Basic queries
# ---------------------------------------------------------------------------
test_expect_success "jhinno: module is loaded" '
    pdsh -L 2>&1 | grep -q jhinno
'

test_expect_success "jhinno: numeric jobid query" '
    targets=$(_wcoll_targets -j 12345)
    echo "targets: $targets"
    case "$targets" in
        *h1*) : ;;
        *) return 1 ;;
    esac
    case "$targets" in
        *h2*) : ;;
        *) return 1 ;;
    esac
    case "$targets" in
        *h3*) return 1 ;;
    esac
'

test_expect_success "jhinno: waiting job yields no hosts" '
    out=$(pdsh -R exec -j 999 -Q true 2>&1 || true)
    echo "$out"
    echo "$out" | grep -q "no remote hosts"
'

test_expect_success "jhinno: all-nodes query skips unknown by default" '
    n=$(_wcoll_count -j all)
    echo "count: $n"
    test "$n" -eq 5
'

test_expect_success "jhinno: -J includes unknown status hosts" '
    n=$(_wcoll_count -j all -J)
    echo "count: $n"
    test "$n" -eq 6
'

test_expect_success "jhinno: JOBS_JOBID environment variable" '
    n=$(JOBS_JOBID=12345 _wcoll_count)
    echo "count: $n"
    test "$n" -eq 2
'

test_expect_success "jhinno: node group query" '
    n=$(_wcoll_count -j c9A75)
    echo "count: $n"
    test "$n" -eq 3
'

test_expect_success "jhinno: standalone resource expression query" '
    n=$(_wcoll_count -j "select[mem>1000]")
    echo "count: $n"
    test "$n" -eq 2
'

# ---------------------------------------------------------------------------
# -X exclusion: status family / exact
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -X closed excludes the closed_* family" '
    n=$(_wcoll_count -j all -X closed)
    echo "count: $n"
    test "$n" -eq 3
'

test_expect_success "jhinno: -X closed_Adm excludes only the exact status" '
    n=$(_wcoll_count -j all -X closed_Adm)
    echo "count: $n"
    test "$n" -eq 4
'

test_expect_success "jhinno: -X unavail excludes unavail hosts" '
    n=$(_wcoll_count -j all -X unavail)
    echo "count: $n"
    test "$n" -eq 4
'

# ---------------------------------------------------------------------------
# -X exclusion: column conditions
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -X NJOBS>0 excludes busy hosts" '
    n=$(_wcoll_count -j all -X "NJOBS>0")
    echo "count: $n"
    test "$n" -eq 3
'

test_expect_success "jhinno: -X GPUS=0 excludes hosts with no GPU" '
    n=$(_wcoll_count -j all -X "GPUS=0")
    echo "count: $n"
    test "$n" -eq 2
'

test_expect_success "jhinno: -X MAX<64 excludes small hosts" '
    n=$(_wcoll_count -j all -X "MAX<64")
    echo "count: $n"
    test "$n" -eq 4
'

test_expect_success "jhinno: -X column name is case-insensitive" '
    n=$(_wcoll_count -j all -X "njobs>0")
    echo "count: $n"
    test "$n" -eq 3
'

test_expect_success "jhinno: unknown -X column warns and keeps hosts" '
    out=$(pdsh -R exec -j all -X "NOPE>1" -Q true 2>&1)
    echo "$out"
    echo "$out" | grep -q "NOPE"
    n=$(_wcoll_count -j all -X "NOPE>1")
    test "$n" -eq 5
'

# ---------------------------------------------------------------------------
# -X exclusion: resource expression (difference)
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -X expression excludes matching hosts" '
    n=$(_wcoll_count -j all -X "select[mem>1000]")
    echo "count: $n"
    test "$n" -eq 3
'

test_expect_success "jhinno: -X expression applies to jobid source" '
    n=$(_wcoll_count -j 12345 -X "select[mem>1000]")
    echo "count: $n"
    test "$n" -eq 1
'

# ---------------------------------------------------------------------------
# -X combinations and interactions
# ---------------------------------------------------------------------------
test_expect_success "jhinno: multiple -X specs are unioned" '
    n=$(_wcoll_count -j all -X "closed,NJOBS>0")
    echo "count: $n"
    test "$n" -eq 1
'

test_expect_success "jhinno: -X status applies within a group" '
    n=$(_wcoll_count -j c9A75 -X closed)
    echo "count: $n"
    test "$n" -eq 1
'

test_expect_success "jhinno: -J and -X unknown cancel out" '
    n=$(_wcoll_count -j all -J -X unknown)
    echo "count: $n"
    test "$n" -eq 5
'

test_expect_success "jhinno: -X status works on jobid source via jhosts rows" '
    # 12345 = h1(ok), h2(closed_Adm); -X closed must drop h2 only.
    # (Count 1, not 0: a bare count-0 result could also come from pdsh
    # rejecting -X outright, which must not satisfy this test.)
    n=$(_wcoll_count -j 12345 -X closed)
    echo "count: $n"
    test "$n" -eq 1
'

# ---------------------------------------------------------------------------
# C: diagnostics
# ---------------------------------------------------------------------------
test_expect_success "jhinno: missing jhosts reports not-found error" '
    # PATH without any jhosts: use the absolute pdsh binary so the shell
    # can still find pdsh itself while execvp() cannot find jhosts.
    out=$(PATH="$EMPTYBIN" "$PDSH_BUILD_DIR/src/pdsh/pdsh" -R exec -j all -Q true 2>&1 || true)
    echo "$out"
    echo "$out" | grep -q "not found or not executable"
'

test_expect_success "jhinno: nonzero jhosts exit is reported with status" '
    out=$(MOCK_JHOSTS_RC=3 pdsh -R exec -j all -Q true 2>&1 || true)
    echo "$out"
    echo "$out" | grep -q "exited with status 3"
'

test_expect_success "jhinno: header-only jhosts output reports no rows" '
    out=$(MOCK_JHOSTS_HEADER_ONLY=1 pdsh -R exec -j all -Q true 2>&1 || true)
    echo "$out"
    echo "$out" | grep -q "no host rows"
'

test_expect_success "jhinno: -d prints the executed command line" '
    out=$(pdsh -R exec -d -j c9A75 -Q true 2>&1)
    echo "$out"
    echo "$out" | grep -q "jhinno: exec:"
    echo "$out" | grep "jhinno: exec:" | grep -q "jhosts"
'

test_expect_success "jhinno: summary line reports host counts on stderr" '
    out=$(pdsh -R exec -j all -Q true 2>&1 >/dev/null)
    echo "$out"
    echo "$out" | grep -E -q "jhinno: [0-9]+ hosts from all"
'

test_expect_success "jhinno: summary line reports excluded counts" '
    out=$(pdsh -R exec -j all -X closed -Q true 2>&1 >/dev/null)
    echo "$out"
    echo "$out" | grep -E -q "jhinno: [0-9]+ hosts from all \([0-9]+ excluded\)"
'

test_done
