# A measurement, never merged: a scheduled task with limited rights on GitHub's runner, and installers started from it.
$iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) { choco install innosetup -y --no-progress | Out-Null }
$w = "C:\probe"; New-Item -ItemType Directory -Force $w | Out-Null; Copy-Item C:\Windows\System32\where.exe $w\app.exe
function Build($name, $priv, $over) {
@"
[Setup]
AppId=IceSuite.probe-$name
AppName=Probe $name
AppVersion=1.0.0
DefaultDirName={autopf}\IceSuiteProbe-$name
PrivilegesRequired=$priv
$over
OutputDir=$w
OutputBaseFilename=$name
[Files]
Source: "$w\app.exe"; DestDir: "{app}"
"@ | Set-Content "$w\$name.iss"; & $iscc /Qp "$w\$name.iss" | Out-Null }
Build good lowest "PrivilegesRequiredOverridesAllowed=commandline"
Build wantsadmin admin ""
Build adminover admin "PrivilegesRequiredOverridesAllowed=commandline"
@'
$ErrorActionPreference = "Continue"
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class T { [DllImport("advapi32.dll")] static extern bool GetTokenInformation(IntPtr t, int c, out int v, int n, out int r);
 public static int Get(int c) { int v, r; return GetTokenInformation(System.Security.Principal.WindowsIdentity.GetCurrent().Token, c, out v, 4, out r) ? v : -1; } }
"@
"elevation type $([T]::Get(18)) (1 default, 2 full, 3 limited), elevated $([T]::Get(20)), session $((Get-Process -Id $PID).SessionId)"
whoami /groups | Select-String "S-1-5-32-544|Mandatory Label"
try { New-Item C:\Windows\limited-test.txt -ErrorAction Stop | Out-Null; "CAN write to C:\Windows" } catch { "can't write to C:\Windows" }
function Entry($n) { foreach ($h in "HKCU:\Software", "HKLM:\Software", "HKLM:\Software\WOW6432Node") { if (Test-Path "$h\Microsoft\Windows\CurrentVersion\Uninstall\IceSuite.probe-${n}_is1") { "   listed in $h" } } }
foreach ($n in "good", "adminover", "wantsadmin") {
  $i = [Diagnostics.ProcessStartInfo]::new("C:\probe\$n.exe", "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER /RESTARTEXITCODE=3010 /NOCLOSEAPPLICATIONS"); $i.UseShellExecute = $false
  try { $p = [Diagnostics.Process]::Start($i) } catch { "$n : did not start: $($_.Exception.InnerException.Message)"; continue }
  if ($p.WaitForExit(40000)) { "$n : exit $($p.ExitCode)" } else { "$n : still running after 40 s; consent: $([bool](Get-Process consent -ErrorAction SilentlyContinue)); processes: $((Get-Process | Where-Object Name -match "$n|consent").Name -join ',')"; $p.Kill($true) }
  Entry $n
}
"DONE"
'@ | Set-Content $w\task.ps1

icacls $w /grant "*S-1-5-32-545:(OI)(CI)M" /T | Out-Null
"& C:\probe\task.ps1 *> C:\probe\out.txt" | Set-Content C:\probe\outer.ps1
foreach ($level in "0x20000", "0x10000") {
  Remove-Item $w\out.txt -ErrorAction SilentlyContinue
  "RESULT ##### runas /trustlevel:$level"
  $c = '"' + (Get-Command pwsh).Source + '" -NoProfile -ExecutionPolicy Bypass -File C:\probe\outer.ps1'
  $r = & runas.exe "/trustlevel:$level" $c 2>&1; "RESULT runas: $r ($LASTEXITCODE)"
  foreach ($n in 1..90) { Start-Sleep 2; if ((Get-Content $w\out.txt -ErrorAction SilentlyContinue) -contains "DONE") { break } }
  Get-Content $w\out.txt -ErrorAction SilentlyContinue | ForEach-Object { "RESULT   $_" }
  foreach ($e in "HKCU:\Software", "HKLM:\Software\WOW6432Node") { Remove-Item "$e\Microsoft\Windows\CurrentVersion\Uninstall\IceSuite.probe-*" -Recurse -ErrorAction SilentlyContinue }
}
$k = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"; $v = Get-ItemProperty $k
"RESULT UAC: EnableLUA $($v.EnableLUA), admin prompt $($v.ConsentPromptBehaviorAdmin), user prompt $($v.ConsentPromptBehaviorUser), secure desktop $($v.PromptOnSecureDesktop)"
