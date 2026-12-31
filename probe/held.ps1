# A measurement, never merged: does installing the same version again change the uninstall entry's last-changed time?
$iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) { choco install innosetup -y --no-progress | Out-Null }
New-Item -ItemType Directory -Force out, src | Out-Null; Copy-Item C:\Windows\System32\where.exe src\app.exe
@"
[Setup]
AppId=IceSuite.probe
AppName=Probe
AppVersion=1.0.0
DefaultDirName={autopf}\IceSuiteProbe
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=commandline
OutputDir=$PWD\out
OutputBaseFilename=same
[Files]
Source: "$PWD\src\app.exe"; DestDir: "{app}"
"@ | Set-Content same.iss
& $iscc /Qp same.iss | Out-Null
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class K { [DllImport("advapi32.dll", CharSet=CharSet.Unicode)] static extern int RegQueryInfoKey(SafeRegistryHandle k, IntPtr a, IntPtr b, IntPtr c, IntPtr d, IntPtr e, IntPtr f, IntPtr g, IntPtr h, IntPtr i, IntPtr j, out long t);
 public static string Time(string p) { using (var k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(p)) { if (k == null) return "(none)"; long t; RegQueryInfoKey(k.Handle, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, out t); return DateTime.FromFileTimeUtc(t).ToString("HH:mm:ss.fffffff"); } } }
"@
$k = "Software\Microsoft\Windows\CurrentVersion\Uninstall\IceSuite.probe_is1"
"RESULT before: $([K]::Time($k))"
foreach ($n in 1..3) {
  $p = Start-Process out\same.exe "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER" -Wait -PassThru
  $v = Get-ItemProperty "HKCU:\$k"
  "RESULT install $n exit $($p.ExitCode): entry changed $([K]::Time($k)), InstallDate $($v.InstallDate), version $($v.DisplayVersion), app folder: $((Get-ChildItem $v.InstallLocation | ForEach-Object { "$($_.Name) $($_.LastWriteTimeUtc.ToString('HH:mm:ss.fff'))" }) -join '; ')"
  Start-Sleep 2
}
