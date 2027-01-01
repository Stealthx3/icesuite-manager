# The last visit's --setup: brings the results home and removes everything the visit made.
$here = $PSScriptRoot
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part collect -Kit "$here\results"
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part cleanup
exit $LASTEXITCODE
