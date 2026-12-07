#!/usr/bin/env bash
# usage: push_and_round.sh <label> <commit message> <note prefix> [kernel args...]
# Commits staged changes in the public worktree, dispatches CI, runs bin/tb375fc-27-round.sh detached.
set -euo pipefail
label=$1 msg=$2 note=$3
shift 3
cd /root/tb375fc-adb/ipados-port/work/ci/UniXNU-tb375fc-public
git diff --cached --quiet && { echo "nothing staged"; exit 1; }
printf '%s\n\nCo-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n' "$msg" | git commit -q -F -
git push -q origin main
SHA=$(git rev-parse HEAD)
gh workflow run macos.yml --repo billyham07/UniXNU-tb375fc --ref main
RUN=
for i in $(seq 1 12); do
  sleep 5
  RUN=$(gh run list --repo billyham07/UniXNU-tb375fc --workflow macos.yml --limit 3 --json databaseId,headSha \
        --jq ".[] | select(.headSha==\"$SHA\") | .databaseId" | head -1)
  [ -n "$RUN" ] && break
done
[ -n "$RUN" ] || { echo "no CI run for $SHA"; exit 1; }
echo "SHA=$SHA RUN=$RUN"
rm -f "/tmp/$label.done"
cd /root/tb375fc-adb/ipados-port
nohup setsid bash -c "TRUST=\"${TRUST:-}\" FIXTURE_ARGS=\"${FIXTURE_ARGS:-}\" bin/tb375fc-27-round.sh $label \"$note; src ${SHA:0:7} CI $RUN\" RUN:$RUN:$SHA $* > /tmp/$label.log 2>&1; echo \$? > /tmp/$label.done" \
  >/dev/null 2>&1 < /dev/null &
echo "round $label started"
