#!/usr/bin/env bash
# scripts/lab-visit.sh against a made-up lab: it calls the steps in order, and the last visit comes whatever happens.
# shellcheck disable=SC2016,SC2034  # the checks are evaluated later
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/lab/bin" "$t/lab/windows" "$t/bin"
printf 'WIN_GUEST=lab-icesuite-lab-win11dev\nWIN_URI=qemu:///system\nWIN_POOL=VMDisks\n' > "$t/lab/windows/win11-dev.env"
touch "$t/lab/windows/visit.sh"
# the made-up lab: writes down each call; a start of Windows is a number in a file, and so is the token the guest is kept with
cat > "$t/lab/bin/labkit.mjs" <<'J'
import fs from 'node:fs'
const [, , , verb, ...rest] = process.argv, line = `${verb} ${rest.join(' ')}`, dir = process.env.FAKE, env = process.env
const option = (name) => (rest.includes(name) ? rest[rest.indexOf(name) + 1] : '')
const wait = (ms) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms)
const kept = () => (fs.existsSync(`${dir}/kept`) ? fs.readFileSync(`${dir}/kept`, 'utf8') : '')
fs.appendFileSync(`${dir}/calls`, line + '\n')
const boot = Number(fs.readFileSync(`${dir}/boot`, 'utf8'))
if (env.LOST && line.includes(env.LOST)) fs.rmSync(`${dir}/kept`, { force: true })
if (env.SLOW && line.includes(env.SLOW)) { wait(2000); fs.appendFileSync(`${dir}/calls`, `${env.SLOW} ended\n`) }
if (env.HANG && line.includes(env.HANG)) { fs.writeFileSync(`${dir}/hung`, String(process.pid)); wait(120000) }
if (env.MISSED && line.includes(env.MISSED)) process.exit(3)
const fails = env.FAIL && line.includes(env.FAIL)
if (verb === 'visit') {
  const results = option('--results'), token = option('--token')
  fs.mkdirSync(results, { recursive: true })
  const end = (text, code) => { fs.writeFileSync(`${results}/visit.log`, `visit: ${text}\n`); process.exit(code) }
  if (env.QUEUE && line.includes(env.QUEUE)) {
    fs.writeFileSync(`${results}/visit.log`, 'visit: waiting: somebody has the guest\n'); fs.writeFileSync(`${dir}/hung`, String(process.pid)); wait(20000)
  }
  if (env.NOTURN) end('no turn in time: somebody has the guest; nothing was started, exit 75', 75)
  if (token && token !== kept()) end('no guest is kept with this token any more; nothing was started, exit 1', 1)
  if (!token && kept()) end('no turn in time: the guest is kept; nothing was started, exit 75', 75)
  fs.rmSync(`${dir}/kept`, { force: true })
  if (option('--keep')) {
    fs.writeFileSync(`${dir}/kept`, 'abc123def456')
    if (!env.NOTOKEN) fs.writeFileSync(`${results}/token`, 'abc123def456\n')
  }
  if (line.includes('end.ps1') && !fails) {
    fs.mkdirSync(`${results}/results`, { recursive: true })
    fs.writeFileSync(`${results}/results/results.txt`, '10:00:00 [x] PASS a\n')
    if (env.COMPARISON !== 'none') fs.writeFileSync(`${results}/results/comparison.txt`, (env.COMPARISON ?? '') + 'compared: 1 lines\n')
  }
  end('setup', fails ? 1 : 0)
}
if (fails) process.exit(1)
if (verb === 'copy') { if (env.NOCOPYCOMMAND) process.exit(1); console.log(env.COPIES ?? 'lab-icesuite-lab-win11dev.cold-20270101: disk, firmware variables and TPM state') }
if (verb === 'ssh' && line.includes('LastBootUpTime')) console.log(boot)
if (verb === 'status' && kept()) console.log(`kept running for IceSuiteManager by IceSuiteManager since now, who has to shut it down: win down --token ${kept()}`)
if (verb === 'autologon' && rest[0] === 'status') console.log(`automatic sign-in: ${env.SIGNIN ?? 'on'}`)
if (verb === 'ssh' && (line.includes('shutdown /r') || line.includes('halfway -Case restart'))) fs.writeFileSync(`${dir}/boot`, String(boot + 1))
J
cat > "$t/bin/virsh" <<'V'
#!/usr/bin/env bash
case "$*" in *domid*) echo 7; exit ;; esac
echo "virsh $*" >> "$FAKE/calls"; echo $(($(cat "$FAKE/boot") + 1)) > "$FAKE/boot"
V
printf '#!/usr/bin/env bash\nexec /usr/bin/sleep 0.05\n' > "$t/bin/sleep"
chmod +x "$t/bin/virsh" "$t/bin/sleep"; touch "$t/lab-kit.zip"
bad=0; code=''; calls=''
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
run() { # run NAME ARGS...: the script with the made-up guest NAME; its exit code in $code, its calls in $calls
  local name=$1; shift
  FAKE="$t/$name" XDG_STATE_HOME="$t/state" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" bash scripts/lab-visit.sh "$@" >> "$t/$name/log" 2>&1
  code=$?; calls=$(cat "$t/$name/calls")
}
guest() { mkdir -p "$t/$1"; echo 1 > "$t/$1/boot"; : > "$t/$1/calls"; }
go() { guest "$1"; run "$1" "$t/lab-kit.zip" "$t/$1/out" "${@:2}"; }
launch() { # launch NAME ARGS...: like run, in the background, as its own session; its number in $pid. Bash starts what is in the background with INT ignored
  FAKE="$t/$1" XDG_STATE_HOME="$t/state" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" setsid env --default-signal=INT bash scripts/lab-visit.sh "${@:2}" >> "$t/$1/log" 2>&1 & pid=$!
}
start() { guest "$1"; launch "$1" "$t/lab-kit.zip" "$t/$1/out" "${@:2}"; }
until_there() { for _ in $(seq 300); do [[ -e $1 ]] && return; /usr/bin/sleep 0.1; done; echo "FAIL never there: $1"; bad=1; }
{
go all
check "all parts pass" '[[ $code == 0 ]]'
check "first visit keeps the guest" '[[ $(grep "^visit" <<< "$calls" | head -1) == "visit --as IceSuiteManager "*"begin --keep IceSuiteManager "* ]]'
check "the last visit takes it over with the token, and ends it" '[[ $(grep "^visit" <<< "$calls" | tail -1) == *end.ps1*"--token abc123def456"* && ! -e $t/all/kept ]]'
check "power is cut four times, only on the lab guest" '[[ $(grep -c "^virsh -q -c qemu:///system reset lab-icesuite-lab-win11dev$" <<< "$calls") == 4 && $(grep -c ^virsh <<< "$calls") == 4 ]]'
check "before each cut: prepared, Windows quiet, flushed" '[[ $(grep -v "quiet -Case once" <<< "$calls" | grep -oE "^virsh|Part (quiet|flush)|Part prepare -Case power" | tr "\n" ,) == "$(printf "Part prepare -Case power,Part quiet,Part flush,virsh,%.0s" 1 2 3 4)" ]]'
check "after the last one: the drive and the toolchains are checked" '[[ $(grep -nE "^virsh" <<< "$calls" | tail -1 | cut -d: -f1) -lt $(grep -n "Part after-cuts" <<< "$calls" | cut -d: -f1) ]] && grep -q "^check" <<< "$calls"'
check "automatic sign-in was on and stays on" '! grep -qE "^autologon (on|off)" <<< "$calls"'
check "the log names the kit, the commits and the copy" 'grep -q "kit: sha256 [0-9a-f]\{64\}" "$t/all/log" && grep -q "script: commit" "$t/all/log" && grep -q "win11dev.cold-20270101: disk, firmware" "$t/all/log"'
check "two restarts from here; the third is the watcher's own" '[[ $(grep -c "shutdown /r" <<< "$calls") == 2 ]]'
check "every prompt case runs" '[[ $(grep -c "Part elevate" <<< "$calls") == 6 && $(grep -c "Part accept" <<< "$calls") == 6 ]]'
check "before the first part: does Windows wait for a restart?" '[[ $(grep -oE "Part (quiet -Case once|normal)" <<< "$calls" | head -1) == *once ]]'
FAIL="quiet -Case once" go updates normal
check "if so, that is said, and the visit goes on" '[[ $code == 0 ]] && grep -q "Part normal" <<< "$calls" && grep -q "NOTE: Windows" "$t/updates/log"'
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
MISSED="Part halfway" go missed power restart
check "no cut and no wait for a restart when the moment was missed" '[[ $code == 1 ]] && ! grep -q "^virsh" <<< "$calls" && ! grep -q "did not come back" "$t/missed/log"'

# whose guest it is
LOST="Part flush" go lost power
check "no cut once the guest isn't ours any more" '[[ $code == 1 ]] && ! grep -q "^virsh" <<< "$calls" && grep -q STOPPED "$t/lost/log"'
check "then the clean-up waits for a turn of its own" '[[ $(grep "^visit" <<< "$calls" | tail -1) == *end.ps1* && $(grep "^visit" <<< "$calls" | tail -1) != *--token* ]]'
LOST="Part normal" go lostlater normal others
check "and no further part" '[[ $code == 1 ]] && ! grep -q "Part others" <<< "$calls"'
NOTOKEN=1 go notoken normal
check "without a token from the first visit nothing is tested, and what may be left is said" '[[ $code == 1 ]] && ! grep -q "^desktop" <<< "$calls" && grep -q "MAY BE LEFT" "$t/notoken/log"'
NOTURN=1 go noturn
check "without a turn nothing else runs, and nothing is left" '[[ $code == 1 ]] && ! grep -qE "^(desktop|ssh|virsh)|end.ps1" <<< "$calls" && ! grep -q "MAY BE LEFT" "$t/noturn/log"'
FAIL=begin.ps1 go badsetup
check "after a failed first visit only the last one comes" '[[ $code == 1 ]] && ! grep -qE "^(desktop|virsh)" <<< "$calls" && grep -q "end.ps1.*--token" <<< "$calls"'

# the copy
NOCOPYCOMMAND=1 go oldlab normal
check "nothing happens with an icesuite-lab without win copy" '[[ $code == 2 ]] && ! grep -q "^visit" <<< "$calls"'
COPIES="" go nocopy normal
check "nor without a copy" '[[ $code == 2 ]] && ! grep -q "^visit" <<< "$calls"'
COPIES="lab-icesuite-lab-win11dev.cold-20270101: unfinished, delete it" go unfinished normal
check "nor with an unfinished one" '[[ $code == 2 ]] && ! grep -q "^visit" <<< "$calls"'
COPIES="lab-icesuite-lab-win11dev.cold-20270101: disk only" go diskonly normal
check "nor with the disk alone" '[[ $code == 2 ]] && ! grep -q "^visit" <<< "$calls"'
guest diskallowed; COPIES="lab-icesuite-lab-win11dev.cold-20270101: disk only" run diskallowed --disk-only "$t/lab-kit.zip" "$t/diskallowed/out" normal
check "unless that is allowed" '[[ $code == 0 ]] && grep -q "cold-20270101: disk only" "$t/diskallowed/log"'

# sign-in
SIGNIN=off go signin normal
check "automatic sign-in turned on for the visit goes off again, before the last visit" '[[ $code == 0 && $(grep -oE "^autologon (on|off)|end.ps1" <<< "$calls" | tr "\n" ,) == "autologon on,autologon off,end.ps1," ]]'
check "the last visit isn't told to turn it off once that has worked" '! grep -q "automatic-sign-in-was-off" <<< "$calls" && [[ ! -e $t/signin/out/automatic-sign-in-was-off ]]'
FAIL="autologon off" SIGNIN=off go signinstays normal
check "but it is when that failed" 'grep -q "end.ps1" <<< "$calls" && grep "end.ps1" <<< "$calls" | grep -q -- "--put $t/signinstays/out/automatic-sign-in-was-off"'

# wrong use
go twice normal normal
check "a part named twice is refused" '[[ $code == 2 && -z $calls ]]'
go wrong nonsense
check "an unknown part is refused before anything" '[[ $code == 2 && -z $calls ]]'
mkdir -p "$t/state"; exec 8>>"$t/state/icesuite-manager-lab-visit.lock"; flock 8
go second normal
check "a second run is refused" '[[ $code == 2 && -z $calls ]]'
exec 8>&-
sed -i.bak s/win11dev/win11other/ "$t/lab/windows/win11-dev.env"; go otherguest normal
check "another guest than the one meant is refused" '[[ $code == 2 && -z $calls ]]'
mv "$t/lab/windows/win11-dev.env.bak" "$t/lab/windows/win11-dev.env"

# ended early
FAIL=end.ps1 go notcleaned normal
check "a failed last visit says what may be left, and what removes it" '[[ $code == 1 ]] && grep -q "MAY BE LEFT.*icesuite-adm" "$t/notcleaned/log" && grep -q -- "--clean-up $t/notcleaned/out" "$t/notcleaned/log"'
: > "$t/notcleaned/calls"; run notcleaned --clean-up "$t/notcleaned/out"
check "--clean-up is the last visit alone; its token is used up, so it waits for a turn" '[[ $code == 0 && $(grep "^visit" <<< "$calls" | tail -1) != *--token* ]] && ! grep -qE "^(ssh|desktop|virsh)" <<< "$calls"'
run notcleaned --clean-up "$t/notcleaned/out"
check "and it can be repeated" '[[ $code == 0 && -d $t/notcleaned/out/clean-up-2 ]]'
run notcleaned --clean-up "$t/state"
check "a folder that is no visit's is refused" '[[ $code == 2 ]]'
SLOW=begin.ps1 start int normal
until grep -q begin.ps1 "$t/int/calls"; do /usr/bin/sleep 0.1; done
kill -TERM "$pid"; wait "$pid"; code=$?
check "a signal during the first visit, which goes on to its end, still cleans up" '[[ $code == 1 ]] && grep -q "begin.ps1 ended" "$t/int/calls" && grep -q end.ps1 "$t/int/calls" && ! grep -q "Part normal" "$t/int/calls"'
SLOW=end.ps1 start late normal
until grep -q end.ps1 "$t/late/calls"; do /usr/bin/sleep 0.1; done
kill -TERM "$pid"; wait "$pid"; code=$?
check "a signal during the last visit, which has its turn, doesn't end it" '[[ $code == 0 ]] && grep -q "end.ps1 ended" "$t/late/calls"'
# while a visit waits for its turn, a signal ends the wait
QUEUE=begin.ps1 start queued normal
until_there "$t/queued/hung"; /usr/bin/sleep 0.5; kill -INT "$pid"; /usr/bin/sleep 3
check "Ctrl+C ends the first visit's wait for a turn" '! kill -0 "$(cat "$t/queued/hung")" 2>/dev/null && ! kill -0 "$pid" 2>/dev/null'
wait "$pid"; code=$?
check "then nothing else runs, and nothing is left" '[[ $code == 1 ]] && ! grep -qE "^(desktop|ssh|virsh)|end.ps1" "$t/queued/calls" && ! grep -q "MAY BE LEFT" "$t/queued/log"'
FAIL=end.ps1 go queuedend normal
: > "$t/queuedend/calls"; QUEUE=end.ps1 launch queuedend --clean-up "$t/queuedend/out"
until_there "$t/queuedend/hung"; /usr/bin/sleep 0.5; kill -INT "$pid"; /usr/bin/sleep 3
check "Ctrl+C ends the clean-up's wait too" '! kill -0 "$(cat "$t/queuedend/hung")" 2>/dev/null && ! kill -0 "$pid" 2>/dev/null'
wait "$pid"; code=$?
check "and what may be left is said, with the process to end had the script been killed" '[[ $code == 1 ]] && [[ $(grep -c "MAY BE LEFT" "$t/queuedend/log") == 2 ]] && grep -q -- "kill -TERM -- -$(cat "$t/queuedend/hung")" "$t/queuedend/log"'
HANG=begin.ps1 start killedfirst normal
until_there "$t/killedfirst/hung"; kill -KILL "$pid"; wait "$pid" 2>/dev/null; /usr/bin/sleep 2; : > "$t/killedfirst/calls"
run killedfirst --clean-up "$t/killedfirst/out"
check "--clean-up is refused at once while the killed script's first visit still runs" '[[ $code == 2 && -z $calls && ! -e $t/killedfirst/out/clean-up-1 ]] && grep -q "still runs.*$(cat "$t/killedfirst/hung")" "$t/killedfirst/log"'
kill -KILL "$(cat "$t/killedfirst/hung")"
HANG="Part normal" start midpart normal others
until_there "$t/midpart/hung"; /usr/bin/sleep 0.5; kill -TERM "$pid"; wait "$pid"; code=$?
check "a signal in a part ends its steps at once, then cleans up" '[[ $code == 1 ]] && ! kill -0 "$(cat "$t/midpart/hung")" 2>/dev/null && grep -q "end.ps1.*--token" "$t/midpart/calls" && ! grep -q "Part others" "$t/midpart/calls"'
HANG="Part normal" SIGNIN=off start killed normal
until_there "$t/killed/hung"; kill -KILL "$pid"; wait "$pid" 2>/dev/null; /usr/bin/sleep 2; : > "$t/killed/calls"
run killed --clean-up "$t/killed/out"
check "after a hard kill the clean-up starts while the old step still hangs" '[[ $code == 0 ]] && kill -0 "$(cat "$t/killed/hung")"'
check "with the old token, and automatic sign-in goes off first" '[[ $(grep -oE "^autologon off|end.ps1.*--token abc123def456" <<< "$calls" | cut -c1-13 | tr "\n" ,) == autologon\ off,end.ps1* ]]'
kill -KILL "$(cat "$t/killed/hung")"
HANG="Part after-cuts" LAB_VISIT_LIMIT=5 go hung power
check "a step that hangs before the clean-up holds it up only so long" '[[ $code == 1 ]] && grep -q "end.ps1.*--token" <<< "$calls"'
}
[[ $bad == 0 ]] || { for d in "$t"/*/log; do echo "== $d"; cat "$d" "${d%log}calls"; done; exit 1; }
