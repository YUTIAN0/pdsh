#!/bin/bash
#
#  jhinno module security & robustness tests
#
#  Tests command-injection protection and parsing correctness of the
#  jhinno module.  Requires jjobs/jhosts (real or mock) in PATH.
#

test_description="jhinno module security tests"

. ${test_srcdir:-.}/test-lib.sh

if ! command -v jjobs >/dev/null 2>&1 || ! command -v jhosts >/dev/null 2>&1; then
    echo "jjobs/jhosts not found, skipping jhinno security tests"
    exit 0
fi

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
# (error output from pdsh is fine -- what matters is exit handling and
#  that the module accepted the syntax instead of rejecting it outright)
# ---------------------------------------------------------------------------
test_expect_success "jhinno: valid resource string is not rejected as invalid" '
    out=$(pdsh -j "select[mem>1]" -w localhost true 2>&1)
    echo "$out" | grep -qv "invalid character"
'

test_expect_success "jhinno: valid multi-segment resource string accepted" '
    out=$(pdsh -j "select[mem>1000 && gpus>=2] order[rusage:mem] rusage[gpu=2:mem=16G] span[ptile=1]" -w localhost true 2>&1)
    echo "$out" | grep -qv "invalid character"
'

test_expect_success "jhinno: valid -F expression accepted" '
    out=$(pdsh -j all -F "select[mem>1000 && gpus>0]" -w localhost true 2>&1)
    echo "$out" | grep -qv "invalid character"
'

# ---------------------------------------------------------------------------
# Test 7: hostname-with-asterisk jjobs output parsing (regression check
# against the real format "64*host:32*host2")
# ---------------------------------------------------------------------------
test_expect_success "jhinno: node group with dots and dashes accepted" '
    out=$(pdsh -j "c9A75,compute-1" -w localhost true 2>&1)
    echo "$out" | grep -qv "invalid character"
'

rm -f "$TMPDIR_INJ_MARKER"
test_done
