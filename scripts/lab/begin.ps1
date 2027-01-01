# The first visit's --setup: writes down the guest's state, unpacks the kit and makes the two test accounts.
$here = $PSScriptRoot
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part setup -Kit "$here\lab-kit.zip"
exit $LASTEXITCODE
