# The first visit's --setup: unpacks the kit and makes the two test accounts. Needs automatic sign-in, because Windows is
# started several times.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
foreach ($i in 1..36) { if ((Get-CimInstance Win32_ComputerSystem).UserName) { break }; Start-Sleep 5 }
if (-not (Get-CimInstance Win32_ComputerSystem).UserName) { throw 'nobody is signed in at the desktop (win autologon on)' }
& "$here\guest.ps1" -Part setup -Kit "$here\lab-kit.zip"
exit $LASTEXITCODE
