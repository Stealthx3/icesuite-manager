#!/usr/bin/env bash
# scripts/lab-visit.sh against a made-up lab: it calls the steps in order, and the last visit comes whatever happens.
# shellcheck disable=SC2016,SC2034  # the checks are evaluated later
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/lab/bin" "$t/lab/windows" "$t/bin" "$t/pool"; touch "$t/pool/lab-icesuite-lab-win11dev-copy.qcow2"
printf 'WIN_GUEST=lab-icesuite-lab-win11dev\nWIN_URI=qemu:///system\nWIN_POOL=VMDisks\n' > "$t/lab/windows/win11-dev.env"
touch "$t/lab/windows/visit.sh"
# the made-up lab: writes down each call; a start of Windows is a number in a file
cat > "$t/lab/bin/labkit.mjs" <<'J'
import fs from 'node:fs'
const [, , , verb, ...rest] = process.argv, line = `${verb} ${rest.join(' ')}`, dir = process.env.FAKE
fs.appendFileSync(`${dir}/calls`, line + '\n')
const boot = Number(fs.readFileSync(`${dir}/boot`, 'utf8'))
if (process.env.SLOW && line.includes(process.env.SLOW)) {
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 2000)
  fs.appendFileSync(`${dir}/calls`, 'begin.ps1 ended\n')
}
if (process.env.FAIL && line.includes(process.env.FAIL)) process.exit(1)
if (verb === 'ssh' && line.includes('LastBootUpTime')) console.log(boot)
if (verb === 'status' && !(process.env.LOST && fs.readFileSync(`${dir}/calls`, 'utf8').includes(process.env.LOST))) console.log('kept running for IceSuiteManager by IceSuiteManager since now')
if (verb === 'autologon' && rest[0] === 'status') console.log(`automatic sign-in: ${process.env.SIGNIN ?? 'on'}`)
if (verb === 'ssh' && (line.includes('shutdown /r') || line.includes('halfway -Case restart'))) fs.writeFileSync(`${dir}/boot`, String(boot + 1))
if (verb === 'visit' && line.includes('end.ps1')) {
  const out = rest[rest.indexOf('--results') + 1] + '/results'
  fs.mkdirSync(out, { recursive: true })
  fs.writeFileSync(out + '/results.txt', '10:00:00 [x] PASS a\n')
  if (process.env.COMPARISON !== 'none') fs.writeFileSync(out + '/comparison.txt', (process.env.COMPARISON ?? '') + 'compared: 1 lines\n')
}
J
cat > "$t/bin/virsh" <<'V'
#!/usr/bin/env bash
case "$*" in
  *pool-dumpxml*) echo "<path>$POOL</path>"; exit ;;
  *domid*) echo 7; exit ;;
esac
echo "virsh $*" >> "$FAKE/calls"; echo $(($(cat "$FAKE/boot") + 1)) > "$FAKE/boot"
V
printf '#!/usr/bin/env bash\nexec /usr/bin/sleep 0.05\n' > "$t/bin/sleep"
chmod +x "$t/bin/virsh" "$t/bin/sleep"; touch "$t/lab-kit.zip"
bad=0; code=''; calls=''
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
go() { # go NAME ARGS...: runs the script; its exit code in $code, its calls in $calls
  local name=$1; shift; mkdir -p "$t/$name"; echo 1 > "$t/$name/boot"; : > "$t/$name/calls"
  FAKE="$t/$name" POOL="${POOL:-$t/pool}" XDG_STATE_HOME="$t/state" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" bash scripts/lab-visit.sh "$t/lab-kit.zip" "$t/$name/out" "$@" > "$t/$name/log" 2>&1
  code=$?; calls=$(cat "$t/$name/calls")
}
{
go all
check "all parts pass" '[[ $code == 0 ]]'
check "first visit keeps the guest" '[[ $(head -1 <<< "$calls") == "visit --as IceSuiteManager --keep IceSuiteManager"* ]]'
check "the last visit ends it" '[[ $(tail -2 <<< "$calls" | head -1) == "visit "*end.ps1 ]]'
check "power is cut four times, only on the lab guest" '[[ $(grep -c "^virsh -q -c qemu:///system reset lab-icesuite-lab-win11dev$" <<< "$calls") == 4 && $(grep -c ^virsh <<< "$calls") == 4 ]]'
check "before each cut: prepared, Windows quiet, flushed" '[[ $(grep -oE "^virsh|Part (quiet|flush)|Part prepare -Case power" <<< "$calls" | tr "\n" ,) == "$(printf "Part prepare -Case power,Part quiet,Part flush,virsh,%.0s" 1 2 3 4)" ]]'
check "after the last one: the drive and the toolchains are checked" '[[ $(grep -nE "^virsh" <<< "$calls" | tail -1 | cut -d: -f1) -lt $(grep -n "Part after-cuts" <<< "$calls" | cut -d: -f1) ]] && grep -q "^check" <<< "$calls"'
check "automatic sign-in was on and stays on" '! grep -qE "^autologon (on|off)" <<< "$calls"'
check "the log names the kit, the commits and the copy" 'grep -q "kit: sha256 [0-9a-f]\{64\}" "$t/all/log" && grep -q "script: commit" "$t/all/log" && grep -q "win11dev-copy.qcow2" "$t/all/log"'
check "two restarts from here; the third is the watcher's own" '[[ $(grep -c "shutdown /r" <<< "$calls") == 2 ]]'
check "every prompt case runs" '[[ $(grep -c "Part elevate" <<< "$calls") == 6 && $(grep -c "Part accept" <<< "$calls") == 6 ]]'
FAIL="Part normal" go failing normal
check "a failed part fails the visit" '[[ $code == 1 ]]'
check "and the last visit still comes" 'grep -q "^visit .*end.ps1" <<< "$calls"'
FAIL="Part flush" go noflush power
check "no cut without the flush" '[[ $code == 1 ]] && ! grep -q "^virsh" <<< "$calls"'
COMPARISON=$'FAIL new since before the visit: folder: x\n' go differs normal
check "a difference from before fails the visit" '[[ $code == 1 ]]'
COMPARISON=none go uncompared normal
check "so does a missing comparison" '[[ $code == 1 ]]'
FAIL="Part quiet" go notquiet power
check "no cut while Windows installs something" '[[ $code == 1 ]] && ! grep -q "^virsh" <<< "$calls" && ! grep -q "Part after-cuts" <<< "$calls"'
LOST="Part flush" go lost power
check "no cut once the guest isn't ours any more" '[[ $code == 1 ]] && ! grep -q "^virsh" <<< "$calls" && grep -q STOPPED "$t/lost/log"'
LOST="Part normal" go lostlater normal others
check "and no further part" '[[ $code == 1 ]] && ! grep -q "Part others" <<< "$calls"'
SIGNIN=off go signin normal
check "automatic sign-in turned on for the visit goes off again, before the last visit" '[[ $code == 0 && $(grep -oE "^autologon (on|off)|end.ps1" <<< "$calls" | tr "\n" ,) == "autologon on,autologon off,end.ps1," ]]'
FAIL=end.ps1 go notcleaned normal
check "a failed last visit says what may be left, and what removes it" '[[ $code == 1 ]] && grep -q "MAY BE LEFT.*icesuite-adm" "$t/notcleaned/log" && grep -q -- "--clean-up" "$t/notcleaned/log"'
POOL="$t/none" go nocopy normal
check "nothing happens without a copy of the guest" '[[ $code == 2 && -z $calls ]]'
go twice normal normal
check "a part named twice is refused" '[[ $code == 2 && -z $calls ]]'
mkdir -p "$t/state"; exec 8>>"$t/state/icesuite-manager-lab-visit.lock"; flock 8
go second normal
check "a second run is refused" '[[ $code == 2 && -z $calls ]]'
exec 8>&-
mkdir -p "$t/clean"; echo 1 > "$t/clean/boot"; : > "$t/clean/calls"
FAKE="$t/clean" XDG_STATE_HOME="$t/state" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" bash scripts/lab-visit.sh --clean-up "$t/clean/out" > "$t/clean/log" 2>&1; code=$?
check "--clean-up is the last visit alone" '[[ $code == 0 && $(grep -c "^visit .*end.ps1" "$t/clean/calls") == 1 && $(grep -cE "^(ssh|desktop|virsh)" "$t/clean/calls") == 0 ]]'
mkdir -p "$t/int"; echo 1 > "$t/int/boot"; : > "$t/int/calls"
# Ctrl+C in the middle of the first visit, which goes on to its end; then the last visit comes and no part
FAKE="$t/int" POOL="$t/pool" SLOW=begin.ps1 XDG_STATE_HOME="$t/state" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" setsid bash -c 'trap - INT; exec bash scripts/lab-visit.sh "$0" "$1" normal' "$t/lab-kit.zip" "$t/int/out" > "$t/int/log" 2>&1 & pid=$!
until grep -q begin.ps1 "$t/int/calls"; do /usr/bin/sleep 0.1; done
kill -TERM "$pid"; wait "$pid"; code=$?
check "a signal during the first visit still cleans up" '[[ $code == 1 ]] && grep -q "begin.ps1 ended" "$t/int/calls" && grep -q end.ps1 "$t/int/calls" && ! grep -q "Part normal" "$t/int/calls"'
FAIL=begin.ps1 LOST=begin.ps1 go nostart
check "without a first visit nothing else runs" '[[ $code == 1 ]] && ! grep -qE "^(desktop|virsh)|end.ps1" <<< "$calls"'
go wrong nonsense
check "an unknown part is refused before anything" '[[ $code == 2 && -z $calls ]]'
}
[[ $bad == 0 ]] || { for d in "$t"/*/log; do echo "== $d"; cat "$d" "${d%log}calls"; done; exit 1; }
