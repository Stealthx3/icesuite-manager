#!/usr/bin/env bash
# The manager's visit to the Windows lab guest, from start to shutdown (docs/LAB-VISIT.md). Only when the coordinating
# session has given this project the guest: it restarts the guest several times and cuts its power four times.
# Usage: scripts/lab-visit.sh KIT.zip RESULTS_DIR [PART...]     KIT.zip: CI's artifact "lab-kit"
#   PART: normal others elevate signout restart power drive (default: all, in this order); planned only when named
# Exit code: 0 all passed, 1 something failed (RESULTS_DIR has it), 2 wrong use.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
lab=${ICESUITE_LAB:-$here/../../icesuite-lab}
me=IceSuiteManager                                # the visit's name; also whom the guest is kept for
guest_script='C:\icesuite-manager-lab\guest.ps1'
all=(normal others elevate signout restart power drive)

[[ $# -ge 2 && -f $1 ]] || { sed -n '4,6p' "$0" >&2; exit 2; }
kit=$(realpath "$1"); results=$(realpath -m "$2"); shift 2
parts=("$@"); [[ ${#parts[@]} -gt 0 ]] || parts=("${all[@]}")
for p in "${parts[@]}"; do [[ " ${all[*]} planned " == *" $p "* ]] || { echo "no such part: $p" >&2; exit 2; }; done
[[ $(basename "$kit") == lab-kit.zip ]] || { echo "the kit must be called lab-kit.zip" >&2; exit 2; }
[[ -f $lab/bin/labkit.mjs && -f $lab/windows/visit.sh ]] || { echo "no icesuite-lab with win visit at $lab (ICESUITE_LAB)" >&2; exit 2; }
[[ ! -e $results ]] || { echo "$results exists already" >&2; exit 2; }
domain=$(sed -n 's/^WIN_GUEST=\([A-Za-z0-9-]*\).*/\1/p' "$lab/windows/win11-dev.env")
uri=$(sed -n 's/^WIN_URI=\([a-z:/]*\).*/\1/p' "$lab/windows/win11-dev.env")
[[ $domain == lab-icesuite-lab-* && -n $uri ]] || { echo "can't tell which guest" >&2; exit 2; }
mkdir -p "$results"

failed=0
say() { echo "lab-visit: $*" | tee -a "$results/lab-visit.log"; }
win() { node "$lab/bin/labkit.mjs" win "$@" </dev/null; }
command_for() { echo "powershell -NoProfile -ExecutionPolicy Bypass -File $guest_script -Part $1 ${2:+-Case $2} ${3:+-Who $3}; exit \$LASTEXITCODE"; }
ssh_part() { win ssh "$(command_for "$@")" 2>&1 | tee -a "$results/lab-visit.log"; return "${PIPESTATUS[0]}"; }
desktop_part() { win desktop --timeout 1500 "$(command_for "$@")" 2>&1 | tee -a "$results/lab-visit.log"; return "${PIPESTATUS[0]}"; }
must() { "$@" || { say "FAILED: $*"; failed=1; return 1; }; }

kill_tree() { # an ssh whose other end lost its power would hang on
  local c; for c in $(pgrep -P "$1"); do kill_tree "$c"; done
  kill "$1" 2>/dev/null
}

boot_time() { win ssh "(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.Ticks" 2>/dev/null | tr -d '\r' | grep -E '^[0-9]+$' | tail -1; }
wait_for_new_start() { # wait_for_new_start OLD_BOOT_TIME: up again, and signed in
  local now
  for _ in $(seq 60); do
    now=$(boot_time)
    if [[ -n $now && $now != "$1" ]] && win ssh 'if (Get-Process explorer -ErrorAction SilentlyContinue) { exit 0 } else { exit 1 }' >/dev/null 2>&1; then sleep 20; return 0; fi
    sleep 5
  done
  say "the guest did not come back with a signed-in desktop"; failed=1; return 1
}
restart() { # a normal one
  local old; old=$(boot_time); [[ -n $old ]] || { say "no boot time"; failed=1; return 1; }
  say "restarting Windows"; win ssh 'shutdown /r /t 0 /f' >/dev/null 2>&1
  wait_for_new_start "$old"
}
cut_power() { # cut_power OLD_BOOT_TIME
  say "cutting the power"; virsh -q -c "$uri" reset "$domain" || { say "virsh reset failed"; failed=1; return 1; }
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
  local case=$1-$2 old runner
  must desktop_part prepare "$case" || return 1
  if [[ $1 == power ]]; then must ssh_part flush || return 1; fi      # no cut without it
  old=$(boot_time); [[ -n $old ]] || { say "no boot time"; failed=1; return 1; }
  desktop_part run "$case" & runner=$!                  # ends with the session, so its exit code says nothing
  if must ssh_part halfway "$case"; then
    if [[ $1 == power ]]; then cut_power "$old"; else restart; fi || { kill_tree "$runner"; return 1; }
  fi
  kill_tree "$runner"; wait "$runner" 2>/dev/null
  must desktop_part after "$case"
}
part_signout() { interrupted signout install; interrupted signout remove-files; }
part_restart() { interrupted restart remove-files; }
part_power() { local m; for m in install remove-start remove-files remove-done; do interrupted power "$m"; done; }
part_drive() { # the app on a second drive that goes away while its removal is unfinished
  must ssh_part drive make && must desktop_part detached before && must ssh_part drive detach && must desktop_part detached gone
  ssh_part drive attach && ssh_part remove-drive-app
}

kept=''
finish() { # whatever happened: results home, everything removed, guest off
  trap - EXIT INT TERM HUP
  if [[ -n $kept ]]; then
    win visit --as "$me" --wait 5 --results "$results/end" --put "$here/lab/guest.ps1" --setup "$here/lab/end.ps1" || { say "FAILED: the last visit"; failed=1; }
    win status | tee -a "$results/lab-visit.log"
  fi
  local passes fails f="$results/end/results/results.txt"
  if [[ -f $f ]]; then
    passes=$(grep -c '\] PASS ' "$f"); fails=$(grep -c '\] FAIL ' "$f")
    say "$passes passed, $fails failed$(grep -q MISSED "$f" && echo ", with a MISSED moment")"
    grep -E '\] FAIL |MISSED|FINDING' "$f"
  else say "no results came home"; failed=1; fi
  f="$results/end/results/comparison.txt"
  if [[ -f $f ]]; then
    say "the guest, compared with before the visit:"; tee -a "$results/lab-visit.log" < "$f"
    if grep -q '^FAIL' "$f" || ! grep -q '^compared: ' "$f"; then failed=1; fi
  elif [[ -n $kept ]]; then say "FAILED: no comparison with the state from before the visit"; failed=1; fi
  exit "$failed"
}
trap finish EXIT
trap 'failed=1; exit 1' INT TERM HUP

if win visit --as "$me" --keep "$me" --results "$results/begin" --put "$kit" --put "$here/lab/guest.ps1" --setup "$here/lab/begin.ps1"; then kept=1
else
  say "FAILED: the first visit"; failed=1
  win status | grep -q "kept running for $me" && kept=1
  exit 1
fi
for p in "${parts[@]}"; do say "== $p"; "part_$p"; done
