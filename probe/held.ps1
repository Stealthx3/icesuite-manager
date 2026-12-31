$iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) { choco install innosetup -y --no-progress | Out-Null }
"Inno Setup $((Get-Item $iscc).VersionInfo.ProductVersion)"
"EnableLUA: $((Get-ItemProperty HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System).EnableLUA); elevated: $(([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators'))"
New-Item -ItemType Directory -Force out, src | Out-Null; Copy-Item C:\Windows\System32\where.exe src\app.exe
function Build($name, $version, $priv, $over) {
@"
[Setup]
AppId=IceSuite.probe-$priv
AppName=Probe $priv
AppVersion=$version
DefaultDirName={autopf}\IceSuiteProbe-$priv
PrivilegesRequired=$priv
$over
OutputDir=$PWD\out
OutputBaseFilename=$name
Uninstallable=yes
[Files]
Source: "$PWD\src\app.exe"; DestDir: "{app}"
"@ | Set-Content "$name.iss"
  & $iscc /Qp "$name.iss"; if ($LASTEXITCODE) { throw "iscc $name" }
}
$o = "PrivilegesRequiredOverridesAllowed=commandline"
Build user1 1.0 lowest $o; Build user2 2.0 lowest $o; Build admin 1.0 admin ""; Build adminover 1.0 admin $o
"`n##### what each installer's manifest asks Windows for"
foreach ($n in "user1", "admin", "adminover") {
  $t = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$PWD\out\$n.exe")); $m = [regex]::Match($t, 'requestedExecutionLevel[^/>]*')
  "  $n.exe  $($m.Value)"
}
function Entry($priv) { foreach ($h in "HKCU:", "HKLM:") { foreach ($w in "", "WOW6432Node\") {
  $k = "$h\Software\${w}Microsoft\Windows\CurrentVersion\Uninstall\IceSuite.probe-${priv}_is1"
  if (Test-Path $k) { $p = Get-ItemProperty $k; "    listed in $h$w version $($p.DisplayVersion) at $($p.InstallLocation)" } } } }
function RunHeld($file, $priv, [string[]]$extra) {
  $path = "$PWD\out\$file.exe"
  $held = [IO.File]::Open($path, "Open", "Read", "Read")      # FILE_SHARE_READ only, as VerifiedFile does
  try {
    $i = [Diagnostics.ProcessStartInfo]::new($path); $i.UseShellExecute = $false      # CreateProcess
    foreach ($a in @("/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART") + $extra) { $i.ArgumentList.Add($a) }
    try { $p = [Diagnostics.Process]::Start($i); if (-not $p.WaitForExit(90000)) { $p.Kill($true); "  $file $extra : TIMED OUT" } else { "  $file $extra : exit $($p.ExitCode)" } }
    catch { "  $file $extra : did not start: $($_.Exception.InnerException.Message)" }
  } finally { $held.Dispose() }
  Entry $priv
}
"`n##### started with CreateProcess while the file is held"
RunHeld user1 lowest "/CURRENTUSER"
RunHeld user2 lowest "/CURRENTUSER"
RunHeld adminover admin "/CURRENTUSER"
"`n##### the scope switch left out"
RunHeld adminover admin @()
"`n##### the same from an account without admin rights in its token (basic user)"
$path = "$PWD\out\admin.exe"
runas /trustlevel:0x20000 "cmd /c `"`"$path`" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER > `"$PWD\basic.txt`" 2>&1 & echo exit %errorlevel% >> `"$PWD\basic.txt`"`"" 2>&1
Start-Sleep 20; Get-Content basic.txt -ErrorAction SilentlyContinue
Get-Process consent, admin -ErrorAction SilentlyContinue | Select-Object Name, Id | Out-String
