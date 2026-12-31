#!/usr/bin/env bash
# Waits for the CI run of a commit and prints what matters: compiler errors and warnings, failed checks, totals, skips.
# Usage: scripts/ci-results.sh [branch] [--info]   (default: the current branch, at its local tip; --info adds qInfo lines)
# Exit code: 0 passed, 1 failed, 2 no finished run within about 12 minutes.
set -uo pipefail
branch=""; info=""
for a in "$@"; do case "$a" in --info) info="|QINFO" ;; -*) echo "unknown option $a" >&2; exit 2 ;; *) branch=$a ;; esac; done
branch=${branch:-$(git branch --show-current)}
sha=$(git rev-parse "$branch") || exit 2
repo=$(gh repo view --json nameWithOwner -q .nameWithOwner) || exit 2
for _ in $(seq 1 48); do
  run=$(gh run list -R "$repo" --workflow ci --commit "$sha" --limit 1 --json status,conclusion,databaseId \
        -q '.[0] | select(.) | "\(.status) \(.databaseId) \(.conclusion)"')
  [[ $run == completed* ]] && break
  sleep 15
done
[[ $run == completed* ]] || { echo "no finished ci run for $branch at ${sha:0:7} (${run:-none})" >&2; exit 2; }
read -r _ id conclusion <<<"$run"
echo "ci $conclusion: $branch at ${sha:0:7}, https://github.com/$repo/actions/runs/$id"
for job in $(gh run view "$id" -R "$repo" --json jobs -q '.jobs[].databaseId'); do
  gh api "repos/$repo/actions/jobs/$job/logs" | sed -E 's/^[0-9TZ:.-]+ //' \
    | grep -aE "error (C|LNK|MSB)[0-9]+|warning C[0-9]+|CMake Error|^FAIL!|failure location|^ +(Actual|Expected)|^SKIP|^Totals|^Exception$info"
done
[[ $conclusion == success ]]
