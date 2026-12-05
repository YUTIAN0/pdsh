#!/bin/bash
#
#  jhinno module security & robustness tests
#
#  Tests command-injection protection and parsing correctness of the
#  jhinno module.  Self-contained: installs its own jjobs/jhosts mocks,
#  so the suite runs on any machine without a real JHINNO scheduler.
#

test_description="jhinno module security tests"

. ${test_srcdir:-.}/test-lib.sh

# ---------------------------------------------------------------------------
# Mock bin: minimal jhosts/jhosts so the module can query without a real
# scheduler.  Prepend to PATH for the whole test.
# ---------------------------------------------------------------------------
BASEMOCK="$PWD/.pdsh-basemock"
mkdir -p "$BASEMOCK"

cat > "$BASEMOCK/jhosts" <<'MOCK'
#!/bin/bash
echo "HOST_NAME       STATUS"
echo "localhost       ok"
exit 0
MOCK

cat > "$BASEMOCK/jjobs" <<'MOCK'
#!/bin/bash
echo "EXEC_HOST"
echo "64*localhost"
exit 0
MOCK

chmod +x "$BASEMOCK/jhosts" "$BASEMOCK/jjobs"
export PATH="$BASEMOCK:$PATH"

# ---------------------------------------------------------------------------
# Helper: verify no marker file was created (injection succeeded if it exists)
# ---------------------------------------------------------------------------
_injection_check() {
    if [ -f "$TMPDIR_INJ_MARKER" ]; then
        rm -f "$TMPDIR_INJ_MARKER"
        return 1
    fi
    return 0
}

export TMPDIR_INJ_MARKER="$PWD/.pdsh-injection-marker"

# Mock bin directory for group-filter semantics tests (Test 8 below).
# It is prepended to PATH only inside those tests, so the real (or
# pre-existing mock) jhosts keeps serving the other cases.
MOCKBIN="$PWD/.pdsh-mockbin"
mkdir -p "$MOCKBIN"

# ---------------------------------------------------------------------------
# Test 1: -j with shell metacharacters must not execute injected command
#
# "123; touch marker" used to be passed through popen() as
#   jjobs -o exec_host:4096 123; touch marker
# Now the argument is passed to execvp() with no shell involved.
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -j rejects/ignores shell metacharacters (no injection)" '
    pdsh -S -j "123; touch $TMPDIR_INJ_MARKER" -w localhost true >/dev/null 2>&1
    _injection_check
'

# ---------------------------------------------------------------------------
# Test 2: -F filter expression must not allow breaking out of the argument
#
# Previously -F built:  jhosts -w -R "$arg"  inside a shell string, so
#   -F  x\"; touch marker #  escaped the quotes and executed arbitrary code.
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -F rejects/ignores shell metacharacters (no injection)" '
    pdsh -S -j all -F "x\"; touch $TMPDIR_INJ_MARKER #\"" -w localhost true >/dev/null 2>&1
    _injection_check
'

# ---------------------------------------------------------------------------
# Test 3: JOBS_JOBID env var is validated the same way
# ---------------------------------------------------------------------------
test_expect_success "jhinno: JOBS_JOBID env var rejects shell metacharacters" '
    JOBS_JOBID="123 && touch $TMPDIR_INJ_MARKER" \
        pdsh -S -w localhost true >/dev/null 2>&1
    _injection_check
'

# ---------------------------------------------------------------------------
# Test 4: backtick injection via -F
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -F rejects backtick command substitution" '
    pdsh -S -j all -F "select[mem>1] && touch \`touch $TMPDIR_INJ_MARKER\`" \
        -w localhost true >/dev/null 2>&1
    _injection_check
'

# ---------------------------------------------------------------------------
# Test 5: $() injection via -j
# ---------------------------------------------------------------------------
test_expect_success "jhinno: -j rejects command substitution \$()" '
    pdsh -S -j "123\$(touch $TMPDIR_INJ_MARKER)" -w localhost true >/dev/null 2>&1
    _injection_check
'

# ---------------------------------------------------------------------------
# Test 6: legitimate resource request strings still work
# The command output must NOT contain a validation rejection; we assert
# positively that no line mentions "invalid character" (unlike grep -qv,
# which succeeds if ANY line lacks the phrase).
# ---------------------------------------------------------------------------
test_expect_success "jhinno: valid resource string is not rejected as invalid" '
    out=$(pdsh -j "select[mem>1]" -w localhost true 2>&1)
    ! echo "$out" | grep -q "invalid character"
'

test_expect_success "jhinno: valid multi-segment resource string accepted" '
    out=$(pdsh -j "select[mem>1000 && gpus>=2] order[rusage:mem] rusage[gpu=2:mem=16G] span[ptile=1]" -w localhost true 2>&1)
    ! echo "$out" | grep -q "invalid character"
'

test_expect_success "jhinno: valid -F expression accepted" '
    out=$(pdsh -j all -F "select[mem>1000 && gpus>0]" -w localhost true 2>&1)
    ! echo "$out" | grep -q "invalid character"
'

# ---------------------------------------------------------------------------
# Test 7: node group names with dots and dashes are accepted
# ---------------------------------------------------------------------------
test_expect_success "jhinno: node group with dots and dashes accepted" '
    out=$(pdsh -j "c9A75,compute-1" -w localhost true 2>&1)
    ! echo "$out" | grep -q "invalid character"
'

# ---------------------------------------------------------------------------
# Test 8: group + filter semantics
#
# "-j group -F expr" and "-j group,expr" must apply the expression as a
# jhosts -R filter *within the group* (intersection), and the expression
# alone must be a standalone all-nodes query -- per README.jhinno.
#
# The mock jhosts below simulates:
#   group c9A75 = {g1, g2}; group compute-1 = {g3}; no group = {g1,g2,g3}
#   -R select[mem>1000] keeps {g1, g3}
# ---------------------------------------------------------------------------
setup_mock_jhosts() {
    cat > "$MOCKBIN/jhosts" <<'MOCK'
#!/bin/bash
filter="no"
group=""
while [ $# -gt 0 ]; do
    case "$1" in
        -R) filter="yes" ;;
        -w) ;;
        *)  if [ "$filter" = "no" ] && [ -z "$group" ]; then group="$1"; fi ;;
    esac
    shift
done
echo "HOST_NAME       STATUS"
case "$group" in
    "")         members="g1 g2 g3" ;;
    c9A75)      members="g1 g2" ;;
    compute-1)  members="g3" ;;
    *)          members="" ;;
esac
for m in $members; do
    if [ "$filter" = "yes" ]; then
        case "$m" in
            g1|g3) echo "$m              ok" ;;
        esac
    else
        echo "$m              ok"
    fi
done
exit 0
MOCK
    chmod +x "$MOCKBIN/jhosts"
}

_wcoll_targets() {
    # Prepend MOCKBIN so the semantics mock serves these queries; the
    # -F/-j expression must still pass module validation first.
    PATH="$MOCKBIN:$PATH" pdsh -R exec "$@" -Q true 2>/dev/null \
        | awk "/-- Target nodes/{getline; print}"
}

test_expect_success "jhinno: -j group -F expr applies filter inside group" '
    setup_mock_jhosts
    targets=$(_wcoll_targets -j c9A75 -F "select[mem>1000]")
    echo "targets: $targets"
    # c9A75={g1,g2} ∩ filter-kept {g1,g3} = {g1} only
    case "$targets" in
        *g2*) return 1 ;;
    esac
    case "$targets" in
        *g1*) : ;;
        *) return 1 ;;
    esac
'

test_expect_success "jhinno: -j group,expr is intersection not union" '
    setup_mock_jhosts
    targets=$(_wcoll_targets -j "c9A75,select[mem>1000]")
    echo "targets: $targets"
    case "$targets" in
        *g2*) return 1 ;;
    esac
    case "$targets" in
        *g1*) : ;;
        *) return 1 ;;
    esac
'

test_expect_success "jhinno: -j expr alone is a standalone all-nodes query" '
    setup_mock_jhosts
    targets=$(_wcoll_targets -j "select[mem>1000]")
    echo "targets: $targets"
    # filter across all nodes keeps {g1, g3}
    case "$targets" in
        *g1*) : ;;
        *) return 1 ;;
    esac
    case "$targets" in
        *g3*) : ;;
        *) return 1 ;;
    esac
'

test_expect_success "jhinno: JOBS_JOBID=group -F expr applies filter" '
    setup_mock_jhosts
    targets=$(PATH="$MOCKBIN:$PATH" JOBS_JOBID=c9A75 \
        pdsh -R exec -F "select[mem>1000]" -Q true 2>/dev/null \
        | awk "/-- Target nodes/{getline; print}")
    echo "targets: $targets"
    case "$targets" in
        *g2*) return 1 ;;
    esac
    case "$targets" in
        *g1*) : ;;
        *) return 1 ;;
    esac
'

rm -rf "$MOCKBIN" "$BASEMOCK"
rm -f "$TMPDIR_INJ_MARKER"
test_done
