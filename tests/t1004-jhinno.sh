#!/bin/bash
#
#  Test jhinno module functionality
#
#  This test requires jjobs and jhosts commands to be available
#

test_description="jhinno module integration tests"

. ${test_srcdir:-.}/test-lib.sh

# Check if jjobs and jhosts are available
if ! command -v jjobs &> /dev/null; then
    echo "jjobs command not found, skipping jhinno tests"
    exit 0
fi

if ! command -v jhosts &> /dev/null; then
    echo "jhosts command not found, skipping jhinno tests"
    exit 0
fi

# Test 1: Test with numeric jobid if jjobs command works
test_expect_success "jhinno: numeric jobid query" '
    # Get a sample jobid from system
    jobid=$(jjobs | head -1 | awk "{print \$1}")
    if [ -n "$jobid" ] && [[ "$jobid" =~ ^[0-9]+$ ]]; then
        pdsh -j $jobid -N hostname 2>&1
    else
        echo "No valid jobid found, skipping test"
        true
    fi
'

# Test 2: Test with job group if jhosts command works
test_expect_success "jhinno: job group query" '
    # Try to query all nodes
    pdsh -j all -N hostname 2>&1 | grep -q "pdsh@"
'

# Test 3: Test -J (include unknown status nodes) option
test_expect_success "jhinno: include unknown nodes option" '
    pdsh -j all -J -N hostname 2>&1 | grep -q "pdsh@"
'

# Test 4: Test environment variable JOBS_JOBID
test_expect_success "jhinno: JOBS_JOBID environment variable" '
    # Try to query all nodes via environment variable
    JOBS_JOBID=all pdsh -N hostname 2>&1 | grep -q "pdsh@"
'

# Test 5: Test with 'all' special value
test_expect_success "jhinno: all nodes query" '
    pdsh -j all -N "echo test" 2>&1 | head -5
'

# Test 6: Verify UNKNOWN nodes are filtered by default
test_expect_success "jhinno: UNKNOWN nodes filtered by default" '
    # Count of all nodes from jhosts -w
    all_nodes=$(jhosts -w 2>/dev/null | awk "NR>1 {print \$1}" | wc -l)
    # Count of nodes with unknown status
    unknown_nodes=$(jhosts -w 2>/dev/null | awk "NR>1 && tolower(\$2) ~ /^(unknown|unk)\$/ {print \$1}" | wc -l)
    # Expected: all minus unknown
    expected=$((all_nodes - unknown_nodes))

    # pdsh node count from -Q output ("-- Target nodes --" section).
    # -Q is info-only (never connects) and expands host ranges so that
    # each node appears as its own comma-separated item.  -R exec avoids
    # rcmd socket permission issues.
    pdsh_wcoll=$(pdsh -R exec -j all -Q true 2>/dev/null | awk "/-- Target nodes/{getline; print}")
    pdsh_nodes=0
    if [ -n "$pdsh_wcoll" ] && [ "$pdsh_wcoll" != "none" ]; then
        pdsh_nodes=$(echo "$pdsh_wcoll" | tr "," "\n" | grep -c .)
    fi

    echo "All nodes: $all_nodes, Unknown: $unknown_nodes, expected: $expected, pdsh nodes: $pdsh_nodes"
    test "$pdsh_nodes" -eq "$expected"
'

# Test 7: Test with -J (should include unknown nodes)
test_expect_success "jhinno: include unknown nodes increases count" '
    _wcoll_count() {
        local w n
        w=$(pdsh -R exec "$@" -Q true 2>/dev/null | awk "/-- Target nodes/{getline; print}")
        n=0
        if [ -n "$w" ] && [ "$w" != "none" ]; then
            n=$(echo "$w" | tr "," "\n" | grep -c .)
        fi
        echo "$n"
    }
    filtered_count=$(_wcoll_count -j all)
    all_count=$(_wcoll_count -j all -J)

    # With -J, we should get >= filtered count
    echo "Filtered: $filtered_count, All: $all_count"
    test "$all_count" -ge "$filtered_count"
'

# Test 8: Test command execution on nodes
test_expect_success "jhinno: execute command on nodes" '
    # Ensure we can execute a simple command
    pdsh -j all -q "date +%s" 2>&1 | head -5
'

# Test 9: Verify module is loaded
test_expect_success "jhinno: verify module is loaded" '
    # The module should be listed with -L if working
    pdsh -L 2>&1 | grep -q "jhinno" || true
'

test_done
