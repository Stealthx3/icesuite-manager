# The last visit's --setup: brings the results home, removes everything the visit made and compares with
# the state from before it.
$here = $PSScriptRoot
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part collect -Kit "$here\results"
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part cleanup -Kit "$here\results"
exit $LASTEXITCODE
