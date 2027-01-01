#!/usr/bin/env bash
# The manager's visit to the Windows lab guest, from start to shutdown (docs/LAB-VISIT.md). Only when the coordinating
# session has given this project the guest: it restarts the guest several times and cuts its power four times.
# Usage: scripts/lab-visit.sh [--disk-only] KIT.zip RESULTS_DIR [PART...]     KIT.zip: CI's artifact "lab-kit"
#        scripts/lab-visit.sh --clean-up RESULTS_DIR      after a visit that was killed or couldn't clean up: that visit's folder
#   PART: normal others elevate signout restart power drive (default: all, in this order); planned only when named
#   --disk-only: a cold copy without firmware variables and TPM state is enough
# Exit code: 0 all passed, 1 something failed (RESULTS_DIR has it), 2 wrong use.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); self=$here/$(basename "$0")
lab=${ICESUITE_LAB:-$here/../../icesuite-lab}
me=IceSuiteManager                                # the visit's name; also whom the guest is kept for
domain="lab-icesuite-lab-win11dev"                # the only guest this script ever touches
guest_script='C:\icesuite-manager-lab\guest.ps1'
all=(normal others elevate signout restart power drive)

disk_only=''; if [[ ${1:-} == --disk-only ]]; then disk_only=1; shift; fi
[[ $# -ge 2 && ( -f $1 || $1 == --clean-up && $# == 2 ) ]] || { sed -n '4,9p' "$0" >&2; exit 2; }
only_clean=''; if [[ $1 == --clean-up ]]; then only_clean=1; kit="lab-kit.zip"; else kit=$(realpath "$1"); fi
visit=$(realpath -m "$2"); shift 2                # the visit's folder; a clean-up writes into a new one inside it
parts=("$@"); [[ ${#parts[@]} -gt 0 ]] || parts=("${all[@]}")
for p in "${parts[@]}"; do [[ " ${all[*]} planned " == *" $p "* ]] || { echo "no such part: $p" >&2; exit 2; }; done
[[ -z $(printf '%s\n' "${parts[@]}" | sort | uniq -d) ]] || { echo "a part is named twice" >&2; exit 2; }
[[ $(basename "$kit") == lab-kit.zip ]] || { echo "the kit must be called lab-kit.zip" >&2; exit 2; }
[[ -f $lab/bin/labkit.mjs && -f $lab/windows/visit.sh ]] || { echo "no icesuite-lab with win visit at $lab (ICESUITE_LAB)" >&2; exit 2; }
[[ $(sed -n 's/^WIN_GUEST=\([A-Za-z0-9-]*\).*/\1/p' "$lab/windows/win11-dev.env") == "$domain" ]] || { echo "icesuite-lab's guest isn't $domain" >&2; exit 2; }
uri=$(sed -n 's/^WIN_URI=\([a-z:/]*\).*/\1/p' "$lab/windows/win11-dev.env")
[[ -n $uri ]] || { echo "can't tell where the guest is" >&2; exit 2; }
if [[ -n $only_clean ]]; then
  [[ -f $visit/lab-visit.log ]] || { echo "$visit is not the folder of a visit" >&2; exit 2; }
  # A killed script's `win visit` goes on without it. Until the first one has ended, there is no token, and nothing to clean up with.
  running=$(ps -ww -eo sid=,args= | awk -v with="--results $visit/" 'index($0, with) && !/awk -v with/ { print $1; exit }')
  [[ -z $running ]] || { echo "a visit of that folder still runs (process $running): repeat this when it has ended. Only while it waits for its turn (the last line of its visit.log says so) it can be ended: kill -TERM -- -$running" >&2; exit 2; }
  n=1; while [[ -e $visit/clean-up-$n ]]; do n=$((n + 1)); done; results=$visit/clean-up-$n
else
  [[ ! -e $visit ]] || { echo "$visit exists already" >&2; exit 2; }
  results=$visit
fi

# One at a time. A process of its own holds the lock for as long as this one lives: a step that outlives a hard kill must not.
lock=${XDG_STATE_HOME:-$HOME/.local/state}/icesuite-manager-lab-visit.lock
mkdir -p "$(dirname "$lock")"
hold_lock() {
  local parent
  trap '' INT TERM HUP
  flock -n 9 || return
  echo held; exec >&-
  while read -r _ _ _ parent _ < /proc/self/stat && [[ $parent == "$$" ]]; do sleep 1 9>&-; done
}
exec {answer}< <(hold_lock 9>>"$lock" </dev/null 2>/dev/null); holder=$!
trap 'kill -KILL "$holder" 2>/dev/null' EXIT
read -r held <&"$answer"; exec {answer}<&-
[[ ${held:-} == held ]] || { echo "another lab-visit.sh is running" >&2; exit 2; }

win_quick() { timeout -k 5 60 node "$lab/bin/labkit.mjs" win "$@" </dev/null; }      # a guest that goes down mid-call would hang it
asked=''
win_visit() { # win_visit RESULTS OPTIONS...: a whole `win visit`. Ctrl+C ends it only while it waits for its turn; $asked: somebody tried
  local pid rc said='' log=$1/visit.log
  asked=''; trap 'asked=1' INT TERM HUP             # not ignored: the visit would inherit that, and couldn't be ended at all
  setsid node "$lab/bin/labkit.mjs" win visit --as "$me" --results "$@" </dev/null & pid=$!      # a session of its own, so $pid is its group too
  while kill -0 "$pid" 2>/dev/null; do
    if tail -n 1 "$log" 2>/dev/null | grep -qE '^visit: (waiting: |.*: waiting again$)'; then
      if [[ -z $said ]]; then said=1; say "waiting for a turn. Ctrl+C ends the wait; should this script be killed: kill -TERM -- -$pid"; fi
      if [[ -n $asked ]]; then
        say "ending the wait"; kill -TERM -- "-$pid" 2>/dev/null
        while pgrep -g "$pid" >/dev/null; do sleep 1; done      # had it just got its turn, it shuts the guest down first
      fi
    fi
    sleep 1
  done
  wait "$pid"; rc=$?
  return "$rc"
}

# The guest has no snapshot. The coordinating session has a cold copy of it made before the visit; here only: is there a
# finished one? Whether the guest was used since then, the list can't say.
copy=''
if [[ -z $only_clean ]]; then
  copies=$(win_quick copy list 2>&1) || { echo "icesuite-lab has no 'win copy list' (too old?): $copies" >&2; exit 2; }
  copy=$(grep -E "^$domain\.cold-[0-9]{8}: disk${disk_only:+( only)?}(, firmware variables and TPM state)?\$" <<< "$copies" | grep -v ': disk$' | sort | tail -1)
  [[ -n $copy ]] || { echo "no finished cold copy of the guest with its firmware variables and TPM state (--disk-only allows one without them); there is: ${copies:-none}" >&2; exit 2; }
fi
mkdir -p "$results"

failed=0 cuts=0 token='' guest_run=''
signin_note=$visit/automatic-sign-in-was-off      # there while this visit has automatic sign-in turned on
say() { echo "lab-visit: $*" | tee -a "$results/lab-visit.log"; }
read_token() { token=$(cat "$visit/begin/token" 2>/dev/null); [[ $token =~ ^[0-9a-f]{12}$ ]] || { token=''; return 1; }; }
ours() { # is the guest still kept for us, in the start that our token belongs to?
  local now
  [[ -n $token ]] || return 1
  for _ in 1 2 3; do now=$(win_quick status 2>/dev/null); grep -q "^kept running for .* --token $token\$" <<< "$now" && return 0; sleep 2; done
  return 1
}
still_ours() { # or stop here: nothing is done to a guest that someone else may be using
  # first the number of the guest's start, then whose it is: the other way round it could be someone else's start by then
  guest_run=$(virsh -q -c "$uri" domid "$domain") && [[ $guest_run =~ ^[0-9]+$ ]] && ours && return 0
  say "STOPPED: the guest is no longer kept for $me"; failed=1; exit 1
}
command_for() { echo "powershell -NoProfile -ExecutionPolicy Bypass -File $guest_script -Part $1 ${2:+-Case $2} ${3:+-Who $3}; exit \$LASTEXITCODE"; }
step() { # step SECONDS WIN-ARGUMENTS...: waited for in the background, so that a signal is acted on at once
  local limit=$1 rc; shift
  if [[ -n ${LAB_VISIT_LIMIT:-} ]]; then limit=$LAB_VISIT_LIMIT; fi                     # for the made-up lab
  { timeout -k 10 "$limit" node "$lab/bin/labkit.mjs" win "$@" </dev/null 2>&1 | tee -a "$results/lab-visit.log"; exit "${PIPESTATUS[0]}"; } &
  wait "$!"; rc=$?
  if [[ $rc == 124 || $rc == 137 ]]; then say "no end within $limit s: win $1"; fi
  return "$rc"
}
ssh_part() { step 900 ssh "$(command_for "$@")"; }
desktop_part() { step 1700 desktop --timeout 1500 "$(command_for "$@")"; }
must() { "$@" || { say "FAILED: $*"; failed=1; return 1; }; }

kill_tree() { # an ssh whose other end lost its power would hang on
  local c; for c in $(pgrep -P "$1"); do kill_tree "$c"; done
  kill "$1" 2>/dev/null
}
stop_steps() { # everything this script still has running, except what holds the lock
  local c; for c in $(pgrep -P "$$"); do [[ $c == "$holder" ]] || kill_tree "$c"; done
}

boot_time() { win_quick ssh "(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.Ticks" 2>/dev/null | tr -d '\r' | grep -E '^[0-9]+$' | tail -1; }
signed_in() { win_quick ssh 'if (Get-Process explorer -ErrorAction SilentlyContinue) { exit 0 } else { exit 1 }' >/dev/null 2>&1; }
wait_for_new_start() { # wait_for_new_start OLD_BOOT_TIME: up again, and signed in
  local now
  for _ in $(seq 60); do
    now=$(boot_time)
    if [[ -n $now && $now != "$1" ]] && signed_in; then sleep 20; return 0; fi
    sleep 5
  done
  say "the guest did not come back with a signed-in desktop"; failed=1; return 1
}
restart() { # a normal one
  still_ours
  local old; old=$(boot_time); [[ -n $old ]] || { say "no boot time"; failed=1; return 1; }
  say "restarting Windows"; win_quick ssh 'shutdown /r /t 0 /f' >/dev/null 2>&1
  wait_for_new_start "$old"
}
cut_power() { # cut_power OLD_BOOT_TIME, after still_ours
  # A whole `win status` would take too long here. Being kept for us belongs to one start of the guest, and each has its own number.
  [[ $(virsh -q -c "$uri" domid "$domain") == "$guest_run" ]] || { say "STOPPED: somebody else has started the guest"; failed=1; exit 1; }
  cuts=$((cuts + 1)); virsh -q -c "$uri" reset "$domain" || { say "virsh reset failed"; failed=1; return 1; }
  say "the power was cut"
  wait_for_new_start "$1"
}

part_normal() { must desktop_part normal; must desktop_part normal '' standard; }
part_others() { must desktop_part others; }
part_planned() {
  must desktop_part planned before && must ssh_part mark && must desktop_part planned marked
  restart && must desktop_part planned restarted
}
part_elevate() { # the prompts stay unanswered; "me" and "other": the accepted copy, played by an account with the rights
  local who what helper
  for what in remove install; do
    for who in nobody me other; do
      if [[ $what == remove ]]; then must ssh_part admin-app || continue; fi
      ssh_part accept "$who-$what" & helper=$!
      must desktop_part elevate "$who-$what"; must wait "$helper"
      must ssh_part remove-admin-app
    done
  done
}
interrupted() { # interrupted signout|restart|power install|remove-MOMENT
  local case=$1-$2 old runner watcher rc
  must desktop_part prepare "$case" || return 1
  if [[ $1 == power ]]; then must ssh_part quiet && must ssh_part flush || return 1; fi      # no cut without them
  still_ours
  old=$(boot_time); [[ -n $old ]] || { say "no boot time"; failed=1; return 1; }
  ssh_part halfway "$case" & watcher=$!                 # first, so that it is watching when the run begins
  desktop_part run "$case" & runner=$!                  # ends with the session, so its exit code says nothing
  wait "$watcher"; rc=$?
  if [[ $rc == 3 ]]; then                               # too late: an interruption now would show nothing
    say "FAILED: halfway $case: MISSED"; failed=1; wait "$runner"; return 1
  elif [[ $rc == 0 || $1 == restart ]]; then            # a restart may cut off its answer
    case $1 in
      power) cut_power "$old" ;;
      signout) restart ;;
      restart) wait_for_new_start "$old" ;;             # the watcher itself restarts Windows, at the moment it waits for
    esac || { kill_tree "$runner"; return 1; }
  else say "FAILED: halfway $case"; failed=1; fi
  kill_tree "$runner"; wait "$runner" 2>/dev/null
  must desktop_part after "$case"
}
part_signout() { interrupted signout install; interrupted signout remove-files; }
part_restart() { interrupted restart remove-files; }
part_power() { local m; for m in install remove-start remove-files remove-done; do interrupted power "$m"; done; }
part_drive() { # the app on a second drive that goes away while its removal is unfinished
  must ssh_part drive make && must desktop_part detached before && must ssh_part drive detach && must desktop_part detached gone
  must ssh_part drive attach && must ssh_part remove-drive-app
}

sign_in() { # Windows has to sign in by itself, because it is started several times
  local now; now=$(win_quick autologon status 2>&1)
  if grep -q 'automatic sign-in: off' <<< "$now"; then
    say "turning automatic sign-in on for this visit"; touch "$signin_note"
    must step 180 autologon on && restart; return
  fi
  grep -q 'automatic sign-in: on' <<< "$now" || { say "FAILED: can't tell whether automatic sign-in is on"; failed=1; return 1; }
  for _ in $(seq 36); do signed_in && return 0; sleep 5; done
  say "FAILED: nobody is signed in at the desktop"; failed=1; return 1
}

kept=''
last_visit() { # takes the guest over by its token; one that isn't kept any more is waited for like by anyone else
  local with=("$results/end" --put "$here/lab/guest.ps1" --setup "$here/lab/end.ps1")
  if [[ -e $signin_note ]]; then with+=(--put "$signin_note"); fi      # without it the clean-up leaves automatic sign-in alone
  if [[ -n $token ]]; then
    win_visit "${with[@]}" --token "$token" --wait 5 && return
    grep -q '^visit: no guest is kept with this token any more' "$results/end/visit.log" 2>/dev/null || return 1
    [[ -z $asked ]] || return 1
    say "the guest isn't kept for this visit any more. What the visit made may still be in it: waiting for a turn, up to 2 hours"
  fi
  win_visit "${with[@]}" --wait 120
}
finish() { # whatever happened: results home, everything removed, guest off. Nothing interrupts it, except a wait for a turn
  trap - EXIT; trap '' INT TERM HUP
  local passes fails f="$results/end/results/results.txt" compared="$results/end/results/comparison.txt" ended=1
  stop_steps
  if [[ -n $kept ]]; then
    if ours; then
      if ((cuts > 0)); then
        say "Windows after $cuts power cuts:"; must ssh_part after-cuts
        say "the toolchains (win check):"; must step 1800 check
      fi
      if [[ -e $signin_note ]]; then must step 180 autologon off && rm -f "$signin_note"; fi      # else the last visit does it
    fi
    last_visit || { say "FAILED: the last visit"; failed=1; ended=''; }
    trap '' INT TERM HUP
    win_quick status | tee -a "$results/lab-visit.log"
  fi
  if [[ -f $f ]]; then
    passes=$(grep -c '\] PASS ' "$f"); fails=$(grep -c '\] FAIL ' "$f")
    say "$passes passed, $fails failed$(grep -q MISSED "$f" && echo ", with a MISSED moment")"
    grep -E '\] FAIL |MISSED|FINDING' "$f"
    if grep -q MISSED "$f"; then failed=1; fi
  else say "no results came home"; failed=1; fi
  if [[ -f $compared ]]; then
    say "the guest, compared with before the visit:"; tee -a "$results/lab-visit.log" < "$compared"
    if grep -q '^FAIL' "$compared" || ! grep -q '^compared: ' "$compared"; then failed=1; ended=''; fi
  elif [[ -n $kept ]]; then say "FAILED: no comparison with the state from before the visit"; failed=1; ended=''; fi
  if [[ -n $kept && -z $ended ]]; then what_may_be_left; fi
  if [[ -e $signin_note ]]; then
    if [[ -f $compared ]] && ! grep -q "automatic sign-in" "$compared"; then rm -f "$signin_note"; else say "AUTOMATIC SIGN-IN MAY STILL BE ON, turned on for this visit: win autologon off"; fi
  fi
  kill -KILL "$holder" 2>/dev/null
  exit "$failed"
}
what_may_be_left() {
  say "MAY BE LEFT IN THE GUEST: the accounts icesuite-std and icesuite-adm (an administrator), C:\\icesuite-manager-lab, apps called icesuite-live-*"
  say "this removes them: $self --clean-up $visit"
}

trap finish EXIT
if [[ -n $only_clean ]]; then       # without a token the first visit never handed the guest on, and shut it down itself
  read_token || say "that visit has no token: waiting for a turn like anyone else, up to 2 hours"
  kept=1; exit 0
fi
kit_commit=$(unzip -p "$kit" commit.txt 2>/dev/null | tr -cd '0-9a-f'); own_commit=$(git -C "$here" rev-parse HEAD 2>/dev/null)
say "kit: sha256 $(sha256sum "$kit" | cut -d' ' -f1), built from commit ${kit_commit:-unknown}"
say "script: commit ${own_commit:-unknown}$(git -C "$here" diff --quiet HEAD -- . 2>/dev/null || echo ', changed since')"
if [[ $kit_commit != "$own_commit" ]]; then say "WARNING: kit and script are not from the same commit"; fi
say "cold copy of the guest: $copy"
say "if this script is killed, the guest stays on with the test accounts in it; then: $self --clean-up $visit"
# once it has its turn, the first visit runs to its end, or nobody would know what it left
if win_visit "$results/begin" --keep "$me" --put "$kit" --put "$here/lab/guest.ps1" --setup "$here/lab/begin.ps1"; then
  if read_token; then kept=1; else say "FAILED: the first visit gave no token"; failed=1; what_may_be_left; exit 1; fi
else
  say "FAILED: the first visit"; failed=1
  if read_token; then kept=1
  elif grep -q '^visit: setup$' "$results/begin/visit.log" 2>/dev/null; then what_may_be_left
  else say "it changed nothing in the guest"; fi
  exit 1
fi
trap 'failed=1; exit 1' INT TERM HUP
[[ -z $asked ]] || { failed=1; exit 1; }
sign_in || exit 1
# Restarting and shutting down may then install them. Only said: whether that matters is for the person who reads the log
ssh_part quiet once || say "NOTE: Windows may have updates waiting (the line above says which), or couldn't be asked. Going on"
for p in "${parts[@]}"; do say "== $p"; still_ours; "part_$p"; done
