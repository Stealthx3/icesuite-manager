# The last visit's --setup: brings the results home, removes everything the visit made and compares with
# the state from before it.
$here = $PSScriptRoot
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part collect -Kit "$here\results"
$case = if ($LASTEXITCODE) { 'keep-results' } else { 'all' }
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part cleanup -Case $case -Kit "$here\results"
exit $LASTEXITCODE
