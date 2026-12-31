# One file, one fresh process: WinVerifyTrust three ways, and the chain built by hand.
param([string]$File)
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class W {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct FI { public uint cb; public string path; public IntPtr h; public IntPtr g; }
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct WD { public uint cb; public IntPtr a, b; public uint ui, rev, choice; public IntPtr file; public uint action; public IntPtr state; public string url; public uint flags, ctx; public IntPtr sig; }
  [DllImport("wintrust.dll")] static extern int WinVerifyTrust(IntPtr w, ref Guid g, ref WD d);
  [DllImport("wintrust.dll")] public static extern void WintrustGetRegPolicyFlags(out uint f);
  public static int Verify(string path, uint rev, uint flags) {
    var fi = new FI { cb = (uint)Marshal.SizeOf<FI>(), path = path };
    IntPtr p = Marshal.AllocHGlobal(Marshal.SizeOf<FI>()); Marshal.StructureToPtr(fi, p, false);
    var d = new WD { cb = (uint)Marshal.SizeOf<WD>(), ui = 2, rev = rev, choice = 1, file = p, action = 1, flags = flags };
    var g = new Guid("00AAC56B-CD44-11d0-8CC2-00C04FC295EE");
    int r = WinVerifyTrust(new IntPtr(-1), ref g, ref d); d.action = 2; WinVerifyTrust(new IntPtr(-1), ref g, ref d);
    return r;
  }
}
"@
$ways = [ordered]@{
  "whole chain (what the manager does now)" = @(1, 0)
  "whole chain, cache only (winget, .msix)" = @(1, 0x1000)
  "chain without root (.NET SDK)"           = @(1, 0x80)
}
foreach ($k in $ways.Keys) {
  $t = [Diagnostics.Stopwatch]::StartNew(); $r = [W]::Verify($File, $ways[$k][0], $ways[$k][1])
  "  WinVerifyTrust {0,-42} 0x{1:X8}  {2} ms" -f $k, $r, $t.ElapsedMilliseconds
}
$cert = (Get-AuthenticodeSignature $File).SignerCertificate
foreach ($mode in "Online", "Offline") {
  $c = [Security.Cryptography.X509Certificates.X509Chain]::new()
  $c.ChainPolicy.RevocationMode = $mode; $c.ChainPolicy.RevocationFlag = "ExcludeRoot"
  $c.ChainPolicy.VerificationFlags = "IgnoreNotTimeValid"
  $t = [Diagnostics.Stopwatch]::StartNew(); $ok = $c.Build($cert)
  "  own chain, {0,-7} ok={1} [{2}]  {3} ms" -f $mode, $ok, (($c.ChainStatus.Status | Sort-Object -Unique) -join ", "), $t.ElapsedMilliseconds
}
