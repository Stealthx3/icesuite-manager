# Made-up certificates for tst_verifier: an authority, signers, their lists of withdrawn certificates, and signed copies of a program.
# The private keys are made here and gone when this ends; only public parts and the signed programs are written to -Out.
# Changes this PC's certificate lists (the test undoes it with -Undo), so only for a runner that is thrown away.
param([string]$Out, [string]$Base, [string]$Program, [switch]$Undo)
$ErrorActionPreference = "Stop"
$x509 = "System.Security.Cryptography.X509Certificates"
$sha = [System.Security.Cryptography.HashAlgorithmName]::SHA256
$padding = [System.Security.Cryptography.RSASignaturePadding]::Pkcs1
$userRoots = "HKCU:\Software\Microsoft\SystemCertificates\Root\Certificates"

function InStore([string]$name, [string]$verb, $cert) {
    $s = New-Object "$x509.X509Store" $name, LocalMachine
    $s.Open("ReadWrite"); $s.$verb($cert); $s.Close()
}
if ($Undo) {
    foreach ($file in Get-ChildItem "$Out\*.root.cer") { InStore Root Remove (New-Object "$x509.X509Certificate2" $file.FullName) }
    if (Test-Path "$Out\issuer.cer") { InStore CA Remove (New-Object "$x509.X509Certificate2" "$Out\issuer.cer") }
    if (Test-Path "$Out\user-root.cer") {
        $key = "$userRoots\$((New-Object "$x509.X509Certificate2" "$Out\user-root.cer").Thumbprint)"
        if (Test-Path $key) { Remove-Item $key -Recurse }
    }
    exit 0
}

# $crl: where its list of withdrawn certificates is said to be; none: no address in it
function NewCert([string]$name, $issuer, [bool]$authority, [string]$crl) {
    $key = [System.Security.Cryptography.RSA]::Create(2048)
    $r = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new("CN=IceSuite throwaway $name", $key, $sha, $padding)
    $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($authority, $false, 0, $true))
    $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509SubjectKeyIdentifierExtension]::new($r.PublicKey, $false))
    $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new($(if ($authority) { "KeyCertSign, CrlSign" } else { "DigitalSignature" }), $true))
    if (-not $authority) {
        $use = [System.Security.Cryptography.OidCollection]::new(); [void]$use.Add([System.Security.Cryptography.Oid]::new("1.3.6.1.5.5.7.3.3"))
        $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($use, $false))
    }
    $days = if (-not $issuer) { 4 } elseif ($authority) { 3 } else { 2 }          # never longer than the one above
    $from = [DateTimeOffset]::UtcNow.AddDays(-$days); $to = [DateTimeOffset]::UtcNow.AddDays($days)
    if (-not $issuer) { return $r.CreateSelfSigned($from, $to) }
    if ($crl) { $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.CertificateRevocationListBuilder]::BuildCrlDistributionPointExtension([string[]]@($crl), $false)) }
    $r.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509AuthorityKeyIdentifierExtension]::CreateFromCertificate($issuer, $true, $false))
    $serial = [byte[]]::new(12); [System.Security.Cryptography.RandomNumberGenerator]::Fill($serial); $serial[0] = 1
    return [System.Security.Cryptography.X509Certificates.RSACertificateExtensions]::CopyWithPrivateKey($r.Create($issuer, $from, $to, $serial), $key)
}
function WriteList([string]$file, $issuer, $withdrawn, [DateTimeOffset]$until) {
    $b = [System.Security.Cryptography.X509Certificates.CertificateRevocationListBuilder]::new()
    if ($withdrawn) { $b.AddEntry($withdrawn, [DateTimeOffset]::UtcNow.AddHours(-1)) }
    [IO.File]::WriteAllBytes("$Out\$file", $b.Build($issuer, [System.Numerics.BigInteger]::One, $until, $sha, $padding, [DateTimeOffset]::UtcNow.AddDays(-1)))
}
function Sign([string]$name, $cert) {
    Copy-Item $Program "$Out\$name.exe"
    $usable = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new($cert.Export("Pfx", "x"), "x")      # the kind of key that Windows can sign with
    try { [void](Set-AuthenticodeSignature -FilePath "$Out\$name.exe" -Certificate $usable -HashAlgorithm SHA256) } finally { $usable.Dispose() }
    if (-not (Get-AuthenticodeSignature "$Out\$name.exe").SignerCertificate) { throw "$name.exe wasn't signed" }
}

$tomorrow = [DateTimeOffset]::UtcNow.AddDays(1)
function NewRoot([string]$name) {
    $root = NewCert "root of $name" $null $true
    [IO.File]::WriteAllBytes("$Out\$name.root.cer", $root.Export("Cert"))
    InStore Root Add (New-Object "$x509.X509Certificate2" "$Out\$name.root.cer")
    return $root
}
# An authority for each: Windows uses a list it holds for everyone whom the same authority signed, whatever address they name.
foreach ($name in "good", "held", "withdrawn", "gone", "silent", "stale", "no-address") {
    $root = NewRoot $name
    $signer = NewCert $name $root $false $(if ($name -ne "no-address") { "$Base/$name.crl" })
    WriteList "$name.crl" $root $(if ($name -eq "withdrawn") { $signer }) $(if ($name -eq "stale") { [DateTimeOffset]::UtcNow.AddHours(-2) } else { $tomorrow })
    Sign $name $signer
}
# the signer is fine, but the one who vouched for it was withdrawn
$root = NewRoot "issuer"
$issuer = NewCert "issuer" $root $true "$Base/issuer.crl"
[IO.File]::WriteAllBytes("$Out\issuer.cer", $issuer.Export("Cert"))
InStore CA Add (New-Object "$x509.X509Certificate2" "$Out\issuer.cer")
WriteList "issuer.crl" $root $issuer $tomorrow
$signer = NewCert "below" $issuer $false "$Base/below.crl"
WriteList "below.crl" $issuer $null $tomorrow
Sign "below" $signer
# an authority that only this user trusts, put there as a program of this user could: without a question from Windows
$own = NewCert "user root" $null $true
[IO.File]::WriteAllBytes("$Out\user-root.cer", $own.Export("Cert"))
$public = New-Object "$x509.X509Certificate2" "$Out\user-root.cer"
New-Item "$userRoots\$($public.Thumbprint)" -Force | Out-Null
Set-ItemProperty "$userRoots\$($public.Thumbprint)" Blob ([byte[]]$public.Export("SerializedCert")) -Type Binary
$signer = NewCert "user" $own $false "$Base/user.crl"
WriteList "user.crl" $own $null $tomorrow
Sign "user" $signer
