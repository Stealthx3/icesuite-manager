#!/usr/bin/env bash
# scripts/lab-visit.sh against a made-up lab: it calls the steps in order, and the last visit comes whatever happens.
# shellcheck disable=SC2016,SC2034  # the checks are evaluated later
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/lab/bin" "$t/lab/windows" "$t/bin"
printf 'WIN_GUEST=lab-icesuite-lab-win11dev\nWIN_URI=qemu:///system\n' > "$t/lab/windows/win11-dev.env"
touch "$t/lab/windows/visit.sh"
# the made-up lab: writes down each call; a start of Windows is a number in a file
cat > "$t/lab/bin/labkit.mjs" <<'J'
import fs from 'node:fs'
const [, , , verb, ...rest] = process.argv, line = `${verb} ${rest.join(' ')}`, dir = process.env.FAKE
fs.appendFileSync(`${dir}/calls`, line + '\n')
const boot = Number(fs.readFileSync(`${dir}/boot`, 'utf8'))
if (process.env.FAIL && line.includes(process.env.FAIL)) process.exit(1)
if (verb === 'ssh' && line.includes('LastBootUpTime')) console.log(boot)
if (verb === 'ssh' && line.includes('shutdown /r')) fs.writeFileSync(`${dir}/boot`, String(boot + 1))
if (verb === 'visit' && line.includes('end.ps1')) {
  const out = rest[rest.indexOf('--results') + 1] + '/results'
  fs.mkdirSync(out, { recursive: true })
  fs.writeFileSync(out + '/results.txt', '10:00:00 [x] PASS a\n')
  if (process.env.COMPARISON !== 'none') fs.writeFileSync(out + '/comparison.txt', (process.env.COMPARISON ?? '') + 'compared: 1 lines\n')
}
J
cat > "$t/bin/virsh" <<'V'
#!/usr/bin/env bash
echo "virsh $*" >> "$FAKE/calls"; echo $(($(cat "$FAKE/boot") + 1)) > "$FAKE/boot"
V
printf '#!/usr/bin/env bash\nexec /usr/bin/sleep 0.05\n' > "$t/bin/sleep"
chmod +x "$t/bin/virsh" "$t/bin/sleep"; touch "$t/lab-kit.zip"
bad=0; code=''; calls=''
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
go() { # go NAME ARGS...: runs the script; its exit code in $code, its calls in $calls
  local name=$1; shift; mkdir -p "$t/$name"; echo 1 > "$t/$name/boot"; : > "$t/$name/calls"
  FAKE="$t/$name" ICESUITE_LAB="$t/lab" PATH="$t/bin:$PATH" bash scripts/lab-visit.sh "$t/lab-kit.zip" "$t/$name/out" "$@" > "$t/$name/log" 2>&1
  code=$?; calls=$(cat "$t/$name/calls")
}
{
go all
check "all parts pass" '[[ $code == 0 ]]'
check "first visit keeps the guest" '[[ $(head -1 <<< "$calls") == "visit --as IceSuiteManager --keep IceSuiteManager"* ]]'
check "the last visit ends it" '[[ $(tail -2 <<< "$calls" | head -1) == "visit "*end.ps1 ]]'
check "power is cut four times, only on the lab guest" '[[ $(grep -c "^virsh -q -c qemu:///system reset lab-icesuite-lab-win11dev$" <<< "$calls") == 4 && $(grep -c ^virsh <<< "$calls") == 4 ]]'
check "before each cut: prepared, then flushed once" '[[ $(grep -oE "^virsh|Part flush|Part prepare -Case power" <<< "$calls" | tr "\\n" ,) == "$(printf "Part prepare -Case power,Part flush,virsh,%.0s" 1 2 3 4)" ]]'
check "three restarts" '[[ $(grep -c "shutdown /r" <<< "$calls") == 3 ]]'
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
FAIL=begin.ps1 go nostart
check "without a first visit nothing else runs" '[[ $code == 1 ]] && ! grep -qE "^(desktop|virsh)|end.ps1" <<< "$calls"'
go wrong nonsense
check "an unknown part is refused before anything" '[[ $code == 2 && -z $calls ]]'
}
[[ $bad == 0 ]] || { cat "$t/all/log" "$t/all/calls"; exit 1; }
