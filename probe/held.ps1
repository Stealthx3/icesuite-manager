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

Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class Limited {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct SI { public int cb; public string r, desktop, title; public int x, y, xs, ys, xc, yc, fill, flags; public short show, cb2; public IntPtr r2, i, o, e; }
  [StructLayout(LayoutKind.Sequential)] struct PI { public IntPtr p, t; public int pid, tid; }
  [StructLayout(LayoutKind.Sequential)] struct SA { public IntPtr sid; public int attr; }
  [DllImport("advapi32.dll", SetLastError=true)] static extern bool OpenProcessToken(IntPtr p, uint a, out IntPtr t);
  [DllImport("advapi32.dll", SetLastError=true)] static extern bool CreateRestrictedToken(IntPtr t, uint f, uint a, IntPtr b, uint c, IntPtr d, uint e, IntPtr g, out IntPtr n);
  [DllImport("advapi32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool ConvertStringSidToSid(string s, out IntPtr sid);
  [DllImport("advapi32.dll", SetLastError=true)] static extern bool SetTokenInformation(IntPtr t, int c, ref SA v, int n);
  [DllImport("advapi32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool CreateProcessAsUser(IntPtr t, string app, StringBuilder cmd, IntPtr a, IntPtr b, bool inherit, uint flags, IntPtr env, string dir, ref SI si, out PI pi);
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr h, uint ms);
  static void Check(bool ok, string what) { if (!ok) throw new Exception(what + " error " + Marshal.GetLastWin32Error()); }
  [DllImport("kernel32.dll")] static extern bool GetExitCodeProcess(IntPtr h, out uint c);
  public static string Run(string cmd, string desktop, uint ms) {
    IntPtr t, n, sid; Check(OpenProcessToken(GetCurrentProcess(), 0xF01FF, out t), "open");
    Check(CreateRestrictedToken(t, 4 /* LUA_TOKEN */, 0, IntPtr.Zero, 0, IntPtr.Zero, 0, IntPtr.Zero, out n), "restrict");
    Check(ConvertStringSidToSid("S-1-16-8192", out sid), "sid");
    var a = new SA { sid = sid, attr = 0x20 }; Check(SetTokenInformation(n, 25, ref a, Marshal.SizeOf(a)), "integrity");
    var si = new SI(); si.cb = Marshal.SizeOf(si); si.desktop = desktop; PI pi;
    Check(CreateProcessAsUser(n, null, new StringBuilder(cmd), IntPtr.Zero, IntPtr.Zero, false, 0x08000000, IntPtr.Zero, "C:\\", ref si, out pi), "start");
    uint w = WaitForSingleObject(pi.p, ms), c; GetExitCodeProcess(pi.p, out c); return "wait " + w + ", exit 0x" + c.ToString("X");
  }
}
"@
icacls $w /grant "*S-1-5-32-545:(OI)(CI)M" /T | Out-Null
"RESULT ##### filtered token, medium integrity"
'& C:\probe\task.ps1 *> C:\probe\out.txt' | Set-Content C:\probe\outer.ps1
$cmd = '"' + (Get-Command pwsh).Source + '" -NoProfile -ExecutionPolicy Bypass -File C:\probe\outer.ps1'
foreach ($d in $null, "winsta0\default", "") {
  Remove-Item $w\out.txt -ErrorAction SilentlyContinue
  "RESULT ## desktop '$d'"
  try { "RESULT cmd: $([Limited]::Run('cmd.exe /c whoami /groups > C:\probe\cmd.txt 2>&1', $d, 20000))"; Get-Content $w\cmd.txt -ErrorAction SilentlyContinue | Select-String "544|Label" | ForEach-Object { "RESULT   $_" } } catch { "RESULT $_" }
  try { "RESULT pwsh: $([Limited]::Run($cmd, $d, 200000))" } catch { "RESULT $_" }
  if (Test-Path $w\out.txt) { Get-Content $w\out.txt | ForEach-Object { "RESULT   $_" }; break }
}
$k = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"; $v = Get-ItemProperty $k
"RESULT UAC: EnableLUA $($v.EnableLUA), admin prompt $($v.ConsentPromptBehaviorAdmin), user prompt $($v.ConsentPromptBehaviorUser), secure desktop $($v.PromptOnSecureDesktop)"
