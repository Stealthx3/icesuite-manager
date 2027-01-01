#!/usr/bin/env bash
# The manager's visit to the Windows lab guest, from start to shutdown (docs/LAB-VISIT.md). Only when the coordinating
# session has given this project the guest: it restarts the guest several times and cuts its power four times.
# Usage: scripts/lab-visit.sh KIT.zip RESULTS_DIR [PART...]     KIT.zip: CI's artifact "lab-kit"
#        scripts/lab-visit.sh --clean-up RESULTS_DIR             after a visit that was killed: only the last visit
#   PART: normal others elevate signout restart power drive (default: all, in this order); planned only when named
# Exit code: 0 all passed, 1 something failed (RESULTS_DIR has it), 2 wrong use.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); self=$here/$(basename "$0")
lab=${ICESUITE_LAB:-$here/../../icesuite-lab}
me=IceSuiteManager                                # the visit's name; also whom the guest is kept for
guest_script='C:\icesuite-manager-lab\guest.ps1'
all=(normal others elevate signout restart power drive)

[[ $# -ge 2 && ( -f $1 || $1 == --clean-up && $# == 2 ) ]] || { sed -n '4,8p' "$0" >&2; exit 2; }
only_clean=''; if [[ $1 == --clean-up ]]; then only_clean=1; kit="lab-kit.zip"; else kit=$(realpath "$1"); fi
results=$(realpath -m "$2"); shift 2
parts=("$@"); [[ ${#parts[@]} -gt 0 ]] || parts=("${all[@]}")
for p in "${parts[@]}"; do [[ " ${all[*]} planned " == *" $p "* ]] || { echo "no such part: $p" >&2; exit 2; }; done
[[ -z $(printf '%s\n' "${parts[@]}" | sort | uniq -d) ]] || { echo "a part is named twice" >&2; exit 2; }
[[ $(basename "$kit") == lab-kit.zip ]] || { echo "the kit must be called lab-kit.zip" >&2; exit 2; }
[[ -f $lab/bin/labkit.mjs && -f $lab/windows/visit.sh ]] || { echo "no icesuite-lab with win visit at $lab (ICESUITE_LAB)" >&2; exit 2; }
[[ ! -e $results ]] || { echo "$results exists already" >&2; exit 2; }
domain=$(sed -n 's/^WIN_GUEST=\([A-Za-z0-9-]*\).*/\1/p' "$lab/windows/win11-dev.env")
uri=$(sed -n 's/^WIN_URI=\([a-z:/]*\).*/\1/p' "$lab/windows/win11-dev.env")
[[ $domain == lab-icesuite-lab-* && -n $uri ]] || { echo "can't tell which guest" >&2; exit 2; }
pool=$(sed -n 's/^WIN_POOL=\([A-Za-z0-9-]*\).*/\1/p' "$lab/windows/win11-dev.env")
# one at a time: two would take the guest over from each other, because both have the same name
lock=${XDG_STATE_HOME:-$HOME/.local/state}/icesuite-manager-lab-visit.lock
mkdir -p "$(dirname "$lock")"; exec 9>>"$lock"
flock -n 9 || { echo "another lab-visit.sh is running" >&2; exit 2; }
# The guest has no snapshot. The coordinating session has a copy of it made before the visit; here only: is it there?
copies=''
if [[ -z $only_clean ]]; then
  folder=$(virsh -q -c "$uri" pool-dumpxml "$pool" | sed -n 's|.*<path>\(.*\)</path>.*|\1|p' | head -1)
  copies=$([[ -n $folder ]] && find "$folder" -maxdepth 2 -name "${LAB_COPY:-$domain*copy*}" -printf '%f, %s bytes, %TY-%Tm-%Td %TH:%TM\n' 2>/dev/null | sort)
  [[ -n $copies ]] || { echo "no copy of the guest in $pool (looked for ${LAB_COPY:-$domain*copy*}; LAB_COPY names another)" >&2; exit 2; }
fi
mkdir -p "$results"

failed=0 cuts=0 signin='' guest_run=''
say() { echo "lab-visit: $*" | tee -a "$results/lab-visit.log"; }
win() { node "$lab/bin/labkit.mjs" win "$@" </dev/null; }
win_quick() { timeout -k 5 60 node "$lab/bin/labkit.mjs" win "$@" </dev/null; }      # a guest that goes down mid-call would hang it
win_whole() { setsid -w node "$lab/bin/labkit.mjs" win "$@" </dev/null; }             # Ctrl+C and a closed terminal don't reach it
ours() { # is the guest still kept for us?
  local now
  for _ in 1 2 3; do now=$(win_quick status 2>/dev/null); grep -q "^kept running for $me by " <<< "$now" && return 0; sleep 2; done
  return 1
}
still_ours() { # or stop here: nothing is done to a guest that someone else may be using
  ours && guest_run=$(virsh -q -c "$uri" domid "$domain") && [[ $guest_run =~ ^[0-9]+$ ]] && return 0
  say "STOPPED: the guest is no longer kept for $me"; failed=1; exit 1
}
command_for() { echo "powershell -NoProfile -ExecutionPolicy Bypass -File $guest_script -Part $1 ${2:+-Case $2} ${3:+-Who $3}; exit \$LASTEXITCODE"; }
ssh_part() { win ssh "$(command_for "$@")" 2>&1 | tee -a "$results/lab-visit.log"; return "${PIPESTATUS[0]}"; }
desktop_part() { win desktop --timeout 1500 "$(command_for "$@")" 2>&1 | tee -a "$results/lab-visit.log"; return "${PIPESTATUS[0]}"; }
must() { "$@" || { say "FAILED: $*"; failed=1; return 1; }; }

kill_tree() { # an ssh whose other end lost its power would hang on
  local c; for c in $(pgrep -P "$1"); do kill_tree "$c"; done
  kill "$1" 2>/dev/null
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
  local case=$1-$2 old runner watcher
  must desktop_part prepare "$case" || return 1
  if [[ $1 == power ]]; then must ssh_part quiet && must ssh_part flush || return 1; fi      # no cut without them
  still_ours
  old=$(boot_time); [[ -n $old ]] || { say "no boot time"; failed=1; return 1; }
  ssh_part halfway "$case" & watcher=$!                 # first, so that it is watching when the run begins
  desktop_part run "$case" & runner=$!                  # ends with the session, so its exit code says nothing
  if wait "$watcher" || [[ $1 == restart ]]; then       # a restart may cut off its answer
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
    say "turning automatic sign-in on for this visit"; signin=1
    must win autologon on && restart; return
  fi
  grep -q 'automatic sign-in: on' <<< "$now" || { say "FAILED: can't tell whether automatic sign-in is on"; failed=1; return 1; }
  for _ in $(seq 36); do signed_in && return 0; sleep 5; done
  say "FAILED: nobody is signed in at the desktop"; failed=1; return 1
}

kept=''
finish() { # whatever happened: results home, everything removed, guest off. Nothing interrupts it
  trap - EXIT; trap '' INT TERM HUP
  local passes fails f="$results/end/results/results.txt" compared="$results/end/results/comparison.txt" ended=1
  if [[ -n $kept ]]; then
    if [[ -z $only_clean ]] && ours; then
      if ((cuts > 0)); then
        say "Windows after $cuts power cuts:"; must ssh_part after-cuts
        say "the toolchains (win check):"; must check_toolchains
      fi
      if [[ -n $signin ]]; then must win autologon off && signin=''; fi
    fi
    win_whole visit --as "$me" --wait "${only_clean:+12}5" --results "$results/end" --put "$here/lab/guest.ps1" --setup "$here/lab/end.ps1" || { say "FAILED: the last visit"; failed=1; ended=''; }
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
  if [[ -n $signin ]]; then say "AUTOMATIC SIGN-IN IS STILL ON, turned on for this visit: win autologon off"; fi
  exit "$failed"
}
what_may_be_left() {
  say "MAY BE LEFT IN THE GUEST: the accounts icesuite-std and icesuite-adm (an administrator), C:\\icesuite-manager-lab, apps called icesuite-live-*"
  say "this removes them: $self --clean-up NEW_RESULTS_DIR"
}
check_toolchains() { win check 2>&1 | tee -a "$results/lab-visit.log"; return "${PIPESTATUS[0]}"; }

trap finish EXIT
if [[ -n $only_clean ]]; then kept=1; exit 0; fi
say "kit: sha256 $(sha256sum "$kit" | cut -d' ' -f1), built from commit $(unzip -p "$kit" commit.txt 2>/dev/null | tr -cd '0-9a-f' | grep . || echo unknown)"
say "script: commit $(git -C "$here" rev-parse HEAD 2>/dev/null || echo unknown)$(git -C "$here" diff --quiet HEAD -- . 2>/dev/null || echo ', changed since')"
say "copy of the guest in $pool: ${copies//$'\n'/; }"
say "if this script is killed, the guest stays on with the test accounts in it; then: $self --clean-up NEW_RESULTS_DIR"
interrupted_early=''
trap 'failed=1; interrupted_early=1' INT TERM HUP          # the first visit runs to its end, or nobody would know what it left
if win_whole visit --as "$me" --keep "$me" --results "$results/begin" --put "$kit" --put "$here/lab/guest.ps1" --setup "$here/lab/begin.ps1"; then kept=1
else
  say "FAILED: the first visit"; failed=1
  if ours; then kept=1; else what_may_be_left; fi
  exit 1
fi
trap 'failed=1; exit 1' INT TERM HUP
[[ -z $interrupted_early ]] || exit 1
sign_in || exit 1
for p in "${parts[@]}"; do say "== $p"; still_ours; "part_$p"; done
