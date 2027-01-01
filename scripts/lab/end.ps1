# The last visit's --setup: brings the results home, removes everything the visit made and compares with
# the state from before it.
$here = $PSScriptRoot
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part collect -Kit "$here\results"
$case = if ($LASTEXITCODE) { 'keep-results' } else { 'all' }
$more = @(if (Test-Path "$here\automatic-sign-in-was-off") { '-SignInOff' })       # the host's note: this visit turned it on
powershell -NoProfile -ExecutionPolicy Bypass -File "$here\guest.ps1" -Part cleanup -Case $case -Kit "$here\results" @more
exit $LASTEXITCODE
