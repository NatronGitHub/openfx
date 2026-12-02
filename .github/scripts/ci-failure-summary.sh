#!/bin/bash
# After a failed step (extended.yml): the job summary names the failed steps and the failed ctest
# tests, so the run page shows them without opening the logs. $CI_STEPS is the job's steps context
# (toJSON(steps): the steps that have an id); the arguments are the ctest trees to look in (those
# that don't exist are ignored). In each tree, every ctest run's own log (-O
# <tree>/Testing/ctest-<labels>.log) gives the tests after "The following tests FAILED:"; without
# such logs, Testing/Temporary/LastTestsFailed.log (the last run only). This script never fails: a
# missing jq or an unreadable file only shortens the summary. The failure logs themselves are
# uploaded by the next step.
# A step is failed by its conclusion: a continue-on-error step that failed (the first MacPorts try,
# retried by the next step, #446) isn't.
# usage: CI_STEPS='<json>' ci-failure-summary.sh [build dir...]
summary=${GITHUB_STEP_SUMMARY:-/dev/stdout}
{
  echo "### Failed"
  steps=
  if command -v jq > /dev/null; then
    json=${CI_STEPS:-}
    [ -n "$json" ] || json='{}'
    steps=$(printf '%s' "$json" | jq -r 'to_entries[] | select(.value.conclusion == "failure") | .key' 2>/dev/null) || steps=
  fi
  echo "Steps: $(echo ${steps:-"(none with an id, or no jq; see the log)"})"
  for d in "$@"; do
    [ -d "$d/Testing" ] || continue
    found=0
    for log in "$d"/Testing/ctest-*.log; do
      [ -f "$log" ] || continue
      found=1
      # (ctest's lines: "<tab> <n> - <name> (Failed)")
      failed=$(sed -n '/^The following tests FAILED:/,$p' "$log" | sed -n 's/^[[:space:]]*[0-9]* - /- /p' | sed 's/[[:space:]][[:space:]]*/ /g')
      [ -z "$failed" ] || { echo; echo "ctest, \`$log\`:"; echo "$failed"; }
    done
    f="$d/Testing/Temporary/LastTestsFailed.log"
    if [ $found = 0 ] && [ -f "$f" ]; then
      # (lines are <number>:<test name>)
      echo; echo "ctest, \`$d\` (last run):"; sed 's/^[0-9]*:/- /' "$f"
    fi
  done
} >> "$summary" || true
exit 0
