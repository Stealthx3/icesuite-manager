$files = "C:\Program Files\nodejs\node.exe", "C:\Program Files\Git\bin\git.exe", "C:\Program Files\PowerShell\7\pwsh.exe" | Where-Object { Test-Path $_ }
Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public static class P { [DllImport("wintrust.dll")] public static extern void WintrustGetRegPolicyFlags(out uint f); }'
$f = [uint32]0; [P]::WintrustGetRegPolicyFlags([ref]$f); "default Authenticode policy flags: 0x{0:X}" -f $f
"names: IGNOREREVOKATION=0x200 OFFLINEOK_IND=0x400 OFFLINEOK_COM=0x800 OFFLINEOKNBU_IND=0x1000 OFFLINEOKNBU_COM=0x2000 IGNOREREVOCATIONONTS=0x20000"
Get-ItemProperty "HKCU:\Software\Microsoft\Windows\CurrentVersion\WinTrust\Trust Providers\Software Publishing" -ErrorAction SilentlyContinue | Select-Object State | Out-String

$hosts = @()
foreach ($x in $files) {
  $sig = Get-AuthenticodeSignature $x
  "== $x"; "  $($sig.Status) $($sig.SignerCertificate.Subject)"
  "  signer valid $($sig.SignerCertificate.NotBefore.ToString('u')) to $($sig.SignerCertificate.NotAfter.ToString('u')), timestamped: $([bool]$sig.TimeStamperCertificate)"
  foreach ($c in $sig.SignerCertificate, $sig.TimeStamperCertificate) {
    if (-not $c) { continue }
    $ch = [Security.Cryptography.X509Certificates.X509Chain]::new(); $ch.ChainPolicy.RevocationMode = "NoCheck"; [void]$ch.Build($c)
    foreach ($e in $ch.ChainElements) { foreach ($ext in $e.Certificate.Extensions) {
      if ($ext.Oid.Value -in "2.5.29.31", "1.3.6.1.5.5.7.1.1") {
        foreach ($m in [regex]::Matches($ext.Format($true), "https?://[^\s\)]+")) {
          $u = [uri]$m.Value; $hosts += $u.Host
          if ($e -eq $ch.ChainElements[0] -and $c -eq $sig.SignerCertificate -and $m.Value -match "\.crl") {
            try { Invoke-WebRequest $u -OutFile crl.bin; $d = certutil -dump crl.bin | Select-String "ThisUpdate|NextUpdate" | ForEach-Object { $_.Line.Trim() }; "  its revocation list: $($d -join '; ')" } catch { "  list not read: $_" }
          }
        }
      } } }
  }
}
$hosts = $hosts | Sort-Object -Unique
function Run($title) { "`n##### $title"; foreach ($x in $files) { "== $(Split-Path $x -Leaf)"; pwsh -NoProfile -File probe/check.ps1 $x } }
certutil -urlcache * delete | Out-Null
Run "online"
"blocking: $($hosts -join ', ')"
Add-Content "$env:SystemRoot\System32\drivers\etc\hosts" ("`n" + (($hosts | ForEach-Object { "127.0.0.1 $_`n::1 $_" }) -join "`n"))
Clear-DnsClientCache
foreach ($h in $hosts) { "  $h -> $(([Net.Dns]::GetHostAddresses($h) | Select-Object -First 1))" }
Run "offline, answers cached from a moment ago"
certutil -urlcache * delete | Out-Null
Remove-Item "$env:USERPROFILE\AppData\LocalLow\Microsoft\CryptnetUrlCache" -Recurse -Force -ErrorAction SilentlyContinue
Restart-Service cryptsvc -Force -ErrorAction SilentlyContinue
Run "offline, nothing cached"
