# The lab visit's steps inside the Windows guest (docs/LAB-VISIT.md). scripts/lab-visit.sh calls them one by one: the "ssh" ones
# with administrator rights and no desktop, the "desktop" ones as the signed-in account with ordinary rights. CI runs setup,
# normal (as the standard account) and cleanup on GitHub's runner.
#
# Nobody and nothing answers a prompt for administrator rights here. "Accepted" is played instead: the same program is
# started with those rights by a part that has them already.
# Windows PowerShell 5.1.
param(
  [Parameter(Mandatory)][string]$Part,
  [string]$Who = 'me',          # me, or standard
  [string]$Case = '',
  [string]$Kit = ''
)
$ErrorActionPreference = 'Stop'
$root = 'C:\icesuite-manager-lab'
$probe = "$root\kit\lab-probe.exe"; $installers = "$root\kit\installers"; $out = "$root\out"; $secret = "$root\secret"
$accounts = 'icesuite-std', 'icesuite-adm'
$uninstall = 'Software\Microsoft\Windows\CurrentVersion\Uninstall'
$failed = 0

function Say([string]$text) {
  $line = "$(Get-Date -Format HH:mm:ss) [$Part$(if ($Who -ne 'me') { " $Who" })$(if ($Case) { " $Case" })] $text"
  Write-Host $line                                # not Write-Output: that would become part of a function's answer
  # two parts may write at once
  foreach ($i in 1..20) { try { [IO.File]::AppendAllText("$out\results.txt", "$line`r`n"); break } catch { Start-Sleep -Milliseconds 50 } }
}
function Credential([string]$account) {
  New-Object Management.Automation.PSCredential("$env:COMPUTERNAME\$account", (ConvertTo-SecureString ([IO.File]::ReadAllText("$secret\$account")) -AsPlainText -Force))
}
# Starts a program as $Who. Never Start-Process -Wait: that waits for everything it started, too.
function Launch([string]$file, [string[]]$arguments, [string]$as = $Who) {
  $with = @{ FilePath = $file; ArgumentList = $arguments; WorkingDirectory = "$root\kit"; PassThru = $true }
  if ($as -eq 'standard') { $with.Credential = Credential 'icesuite-std'; $with.LoadUserProfile = $true } else { $with.WindowStyle = 'Hidden' }
  Start-Process @with
}
$script:n = 0
function StartProbe([string[]]$arguments) {
  $script:n++
  $file = "$out\probe-$Part-$Who-$Case-$PID-$($script:n).txt"
  $p = Launch $probe ($arguments + "--out=$file")
  [pscustomobject]@{ Process = $p; File = $file; What = ($arguments | ForEach-Object { Split-Path -Leaf $_ }) -join ' ' }
}
function ReadProbe($run) {
  if (-not (Test-Path $run.File)) { return '' }
  $s = New-Object IO.FileStream($run.File, 'Open', 'Read', 'ReadWrite')
  try { (New-Object IO.StreamReader($s)).ReadToEnd() } finally { $s.Close() }
}
function EndProbe($run, [int]$seconds = 420) {
  $ended = $run.Process.WaitForExit($seconds * 1000)
  $text = ReadProbe $run
  Say "$($run.What)$(if (-not $ended) { ' (NOT ENDED)' }): $((($text -replace '(?m)^[\d:.]+ ', '') -split '\r?\n' | Where-Object { $_ -and $_ -ne 'done' }) -join '; ')"
  $text
}
function Probe([string[]]$arguments) { EndProbe (StartProbe $arguments) }
function Check([string]$what, [string]$text, [string]$pattern) {
  if ($text -match $pattern) { Say "PASS $what" } else { $script:failed++; Say "FAIL $what (wanted: $pattern)" }
}
function Until([int]$seconds, [scriptblock]$condition) {
  $end = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $end) { if (& $condition) { return $true }; Start-Sleep -Milliseconds 20 }
  $false
}
function Install([string]$file, [string]$app, [string]$version, [string[]]$more = @()) { Probe (@('install', "$installers\$file-$version.exe", $app, $version) + $more) }
function Remove([string]$app, [string[]]$more = @()) { Probe (@('remove', $app) + $more) }
function Recover([string[]]$more = @()) { Probe (@('recover') + $more) }
function State([string]$app) { Probe @('state', $app) }

$good = 'icesuite-live-test'; $slow = 'icesuite-live-slow'; $many = 'icesuite-live-many'; $admin = 'icesuite-live-admin'
function MyFolder([string]$app) { "$env:LOCALAPPDATA\Programs\$app" }
function Listed([string]$app) { Test-Path "HKCU:\$uninstall\IceSuite.${app}_is1" }
function WaitForPoint($run, [string]$point) { Until 60 { (ReadProbe $run) -match "reached $point" } }

# The newest probe of another part that has let its program go.
function OthersLetGo([string]$part, [string]$case) {
  $f = Get-ChildItem "$out\probe-$part-me-$case-*.txt" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
  $f -and ((ReadProbe ([pscustomobject]@{ File = $f.FullName })) -match 'reached letgo')
}
# Runs a program with administrator rights and waits: this account's, or the other administrator's through a task.
function Elevated([string]$as, [string]$file, [string[]]$arguments) {
  if ($as -ne 'other') { (Start-Process $file $arguments -PassThru -WindowStyle Hidden).WaitForExit(90000) | Out-Null; return }
  $c = Credential 'icesuite-adm'
  $action = New-ScheduledTaskAction -Execute $file -Argument ($arguments -join ' ')
  Register-ScheduledTask -TaskName 'icesuite-manager-lab' -Action $action -User $c.UserName -Password $c.GetNetworkCredential().Password -RunLevel Highest -Force | Out-Null
  try {
    Start-ScheduledTask -TaskName 'icesuite-manager-lab'
    Start-Sleep 1
    Until 90 { "$((Get-ScheduledTask -TaskName 'icesuite-manager-lab').State)" -ne 'Running' } | Out-Null
    Say "the other administrator's task ended with $((Get-ScheduledTaskInfo -TaskName 'icesuite-manager-lab').LastTaskResult)"
  } finally { Unregister-ScheduledTask -TaskName 'icesuite-manager-lab' -Confirm:$false }
}

# Removes one made-up app, however it was installed. Says what its own uninstaller left.
function Uninstall([string]$app) {
  foreach ($key in "HKCU:\$uninstall\IceSuite.${app}_is1", "HKLM:\$uninstall\IceSuite.${app}_is1", "HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\IceSuite.${app}_is1") {
    if (-not (Test-Path $key)) { continue }
    $exe = (Get-ItemProperty $key).UninstallString -replace '"', ''
    if ($exe -and (Test-Path $exe)) { Elevated 'me' $exe @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'); Start-Sleep 3 }
    if (Test-Path $key) { Remove-Item $key -Recurse; Say "removed by hand: the entry of $app" }
  }
  foreach ($folder in (MyFolder $app), "$env:ProgramFiles\$app", "${env:ProgramFiles(x86)}\$app") {
    if (Test-Path $folder) { Remove-Item $folder -Recurse -Force; Say "removed by hand: the folder of $app" }
  }
}

switch ($Part) {
  # --- ssh ---
  'setup' {
    if (Test-Path $root) { throw "$root is there already: an earlier visit wasn't cleaned up. Run the cleanup part first" }
    foreach ($a in $accounts) { if (Get-LocalUser $a -ErrorAction SilentlyContinue) { throw "the account $a is there already" } }
    New-Item -ItemType Directory -Force $root, $out, $secret | Out-Null
    icacls $secret /inheritance:r /grant "$env:USERNAME`:(OI)(CI)F" /grant '*S-1-5-32-544:(OI)(CI)F' | Out-Null
    icacls $out /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
    Expand-Archive $Kit "$root\kit"
    Copy-Item $PSCommandPath "$root\guest.ps1"
    # made here, kept only here, and gone with the accounts
    foreach ($a in $accounts) {
      $bytes = New-Object byte[] 24
      [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
      $password = 'aA1-' + [Convert]::ToBase64String($bytes)
      [IO.File]::WriteAllText("$secret\$a", $password)
      New-LocalUser $a -Password (ConvertTo-SecureString $password -AsPlainText -Force) -PasswordNeverExpires -Description 'icesuite-manager lab visit' | Out-Null
    }
    Add-LocalGroupMember -SID S-1-5-32-545 -Member 'icesuite-std'
    Add-LocalGroupMember -SID S-1-5-32-544 -Member 'icesuite-adm'
    Say "Windows $((Get-CimInstance Win32_OperatingSystem).Version); ready"
  }
  'admin-app' {
    # An uninstaller that asks for administrator rights, for an app listed for this user: installed with those rights into
    # this user's folder, and its entry moved to this user's list. The uninstaller looks for the entry where it made it, so
    # a successful removal leaves ours: EntryLeft is then the right answer.
    Elevated 'me' "$installers\admin-1.0.0.exe" @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$(MyFolder $admin)`"")
    $key = "$uninstall\IceSuite.${admin}_is1"
    $from = @("HKLM:\$key", "HKLM:\$($key -replace '^Software', 'Software\WOW6432Node')") | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $from) { throw 'the app was not installed' }
    if (-not (Test-Path "HKCU:\$uninstall")) { New-Item "HKCU:\$uninstall" | Out-Null }
    Copy-Item $from "HKCU:\$uninstall" -Force
    Remove-Item $from -Recurse
    Say "ready: listed for this user $(Listed $admin)"
  }
  'remove-admin-app' { Uninstall $admin }
  'accept' {
    # "Accepted", played: once the manager let its program go, the same one runs with administrator rights.
    $as, $what = $Case -split '-', 2
    if (-not (Until 180 { OthersLetGo 'elevate' $Case })) { throw 'the other part never started its program' }
    Start-Sleep 2
    if ($what -eq 'remove') { Elevated $as "$(MyFolder $admin)\unins000.exe" @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') }
    else {
      $file = Get-ChildItem "$env:LOCALAPPDATA\IceSuite Manager Lab\runs\run-*\setup\installer-*.exe" | Select-Object -First 1
      Elevated $as $file.FullName @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
    }
    Say 'the elevated copy has ended'
  }
  'seen-helper' {
    # A program with administrator rights in the run folder of the "seen" part: this account's, then the other's
    $name = $null
    if (-not (Until 120 { $script:held = Get-ChildItem "$out\probe-seen-me-*.txt" -ErrorAction SilentlyContinue | Select-Object -First 1; $held -and ((Get-Content $held.FullName -Raw) -match 'holding (run-\w+)') })) { throw 'nothing is held' }
    (Get-Content $held.FullName -Raw) -match 'holding (run-\w+)' | Out-Null
    $file = (Get-ChildItem "$env:LOCALAPPDATA\IceSuite Manager Lab\runs\$($Matches[1])\setup\*.exe").FullName
    Elevated 'me' $file @('-n', '8', '127.0.0.1')
    Start-Sleep 5
    Elevated 'other' $file @('-n', '8', '127.0.0.1')
  }
  'mark' {
    & $probe mark "$(MyFolder $good)\app.exe" | ForEach-Object { Say $_ }
    if ($LASTEXITCODE) { exit 1 }
  }
  'halfway' {
    # Returns at the moment to sign out or cut the power. Case: install or remove
    $what = ($Case -split '-')[-1]
    if (-not (Until 120 { OthersLetGo 'run' $Case })) { throw 'the other part never started its program' }
    if ($what -eq 'install') { Start-Sleep 3 }                            # the slow installer waits 8 s before it copies
    elseif (-not (Until 60 { -not (Listed $many) })) { throw 'the entry never went' }
    if ($what -eq 'remove' -and -not (Test-Path "$(MyFolder $many)\unins000.dat")) { Say 'MISSED: it was over before the cut' }
    if ($Case -like 'signout-*') {
      $id = (Get-Process explorer | Where-Object { $_.SessionId -gt 0 } | Select-Object -First 1).SessionId
      logoff $id
      Until 60 { -not (Get-Process explorer -ErrorAction SilentlyContinue) } | Out-Null
      Say "signed out; still running: $((Get-Process | Where-Object { $_.Name -match '^(installer-|unins|_unins|lab-probe)' }).Name -join ' ')"
    }
  }
  'collect' {
    New-Item -ItemType Directory -Force $Kit | Out-Null
    if (Test-Path $out) { Copy-Item "$out\*.txt" $Kit }
  }
  'cleanup' {
    $left = @()
    Get-Process | Where-Object { $_.Path -like "$root\*" -or $_.Name -match '^installer-[0-9a-f]{8}' } | Stop-Process -Force -ErrorAction SilentlyContinue
    foreach ($app in $good, $slow, $many, $admin) { Uninstall $app }
    Remove-Item "$env:LOCALAPPDATA\IceSuite Manager Lab" -Recurse -Force -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName 'icesuite-manager-lab' -Confirm:$false -ErrorAction SilentlyContinue
    # what 'win desktop' couldn't tidy up when the session or the power went
    foreach ($t in @(Get-ScheduledTask | Where-Object { $_.TaskName -like 'icesuite-desktop-*' -and "$($_.State)" -eq 'Ready' })) {
      Unregister-ScheduledTask -TaskName $t.TaskName -Confirm:$false
      Remove-Item (Join-Path ([IO.Path]::GetTempPath()) $t.TaskName) -Recurse -Force -ErrorAction SilentlyContinue
    }
    foreach ($a in $accounts) {
      $user = Get-LocalUser $a -ErrorAction SilentlyContinue
      if (-not $user) { continue }
      foreach ($i in 1..10) {
        try { Get-CimInstance Win32_UserProfile -Filter "SID='$($user.SID)'" | Remove-CimInstance; break } catch { Start-Sleep 2 }
      }
      if (Get-CimInstance Win32_UserProfile -Filter "SID='$($user.SID)'") { $left += "the profile of $a" }
      Remove-LocalUser $a
    }
    Remove-Item $secret -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path $root) { Write-Output "$root could not be removed"; exit 1 }
    if ($left) { Write-Output "could not be removed: $($left -join ', ')"; exit 1 }
    Write-Output 'cleaned up'
  }

  # --- desktop ---
  'normal' {
    $t = Probe @('rights')
    Check 'not taken for an administrator' $t 'elevation Normal'
    Check 'the list of planned changes can be read' $t 'planned changes: readable'
    Check 'a normal program cannot add to that list' $t 'marking a file: refused'
    Check 'install' (Install good $good 1.0.0) 'result Installed '
    Check 'repair' (Install good $good 1.0.0) 'result Installed '
    Check 'update' (Install good $good 1.1.0) 'result Installed '
    Check 'older is refused' (Install good $good 1.0.0) 'refused Older'
    Check 'remove' (Remove $good) 'result Removed '
    Check 'nothing is left' (State $good) '(?s)not listed.*folder=0.*records=0 runfolders=0'

    Check 'closed while preparing: nothing starts' (Install slow $slow 1.0.0 @('--close-at=prepared')) 'refused Closing'
    Check 'closed just before it runs' (Install slow $slow 1.0.0 @('--close-at=recorded')) 'refused Closing'
    Check 'and nothing was installed' (State $slow) '(?s)not listed.*records=0 runfolders=0'
    Check 'closed during the install' (Install slow $slow 1.0.0 @('--close-after=1000')) 'result CantCheck'
    Check 'closed again while waiting for it' (Recover @('--close-after=1000')) '(?s)closing.*nothing to recover'
    Check 'the install went on by itself' (Recover) 'result Installed '
    Check 'remove it' (Remove $slow) 'result Removed '

    Install slow $slow 1.0.0 @('--crash-at=letgo') | Out-Null
    Check 'our crash during an install' (Recover) 'result Installed '
    Check 'remove it again' (Remove $slow) 'result Removed '
    Check 'install the large one' (Install many $many 1.0.0) 'result Installed '
    Remove $many @('--crash-at=letgo') | Out-Null
    Check 'our crash during a removal' (Recover) 'result Removed '
    Check 'all tidy' (State $many) '(?s)not listed.*folder=0.*records=0 runfolders=0'
  }
  'others' {
    # Another account's programs: theirs with the installer's old name, their own copy of the app, and their own uninstaller.
    $second = "$out\second"; New-Item -ItemType Directory -Force $second | Out-Null
    foreach ($n in 'installer.exe', 'app.exe', 'unins000.exe', '_unins.tmp') { Copy-Item "$env:SystemRoot\System32\ping.exe" "$second\$n" }
    # -PassThru can't end another account's program, so each ends by itself
    function Theirs([string]$name, [int]$seconds) { Launch "$second\$name" @('-n', "$seconds", '127.0.0.1') 'standard' | Out-Null; Start-Sleep 2 }
    function Gone([string]$name) { Until 120 { -not (Get-Process ($name -replace '\.exe$', '') -ErrorAction SilentlyContinue) } | Out-Null }
    Theirs 'installer.exe' 30
    Check "someone's installer.exe holds up nothing" (Install good $good 1.0.0) 'result Installed '
    Gone 'installer.exe'
    Theirs 'app.exe' 60
    Check 'the app open in another account: asked' (Install good $good 1.1.0) 'refused CantTellIfOpen'
    Check 'the person says it is closed' (Install good $good 1.1.0 @('--closed')) 'result Installed '
    Check 'the same for removing' (Remove $good) 'refused CantTellIfOpen'
    Gone 'app.exe'
    Theirs 'unins000.exe' 60; Theirs '_unins.tmp' 60
    Check "someone's uninstaller holds up no removal" (Remove $good) 'result Removed '
    Gone 'unins000.exe'; Gone '_unins.tmp'
  }
  'seen' {
    $t = Probe @('hold', '60')
    Say "what an ordinary manager saw of this account's elevated program, then of another administrator's: see above"
    Check 'both were noticed, one way or the other' $t '(?s)running: (?!none).*running: none.*running: (?!none)'
  }
  'elevate' {
    # Nobody answers. Windows is expected to give up after about two minutes, which counts as a refusal.
    $as, $what = $Case -split '-', 2
    $began = Get-Date
    if ($what -eq 'remove') { $t = Remove $admin }
    else { $t = Install admin $admin 1.0.0 }
    Say "took $([int]((Get-Date) - $began).TotalSeconds) s"
    switch ($Case) {
      'nobody-remove' { Check 'no answer: nothing was removed' $t 'result NotRemoved' }
      'nobody-install' { Check 'no answer: nothing was installed' $t 'result (Failed|NotInstalled|Interrupted)' }
      { $_ -like '*-remove' -and $as -ne 'nobody' } { Check 'removed by the elevated copy: noticed' $t 'result (Removed|EntryLeft) ' }
      { $_ -like '*-install' -and $as -ne 'nobody' } { Check 'installed for everyone: noticed' $t 'result InstalledForAllUsers' }
    }
    State $admin | Out-Null
  }
  'run' {
    # Started, then the sign-out or the power cut comes. Case: signout-install, signout-remove, power-install, power-remove
    if ($Case -like '*-remove') {
      Check 'the large app is there' (Install many $many 1.0.0) 'result Installed '
      Remove-Item "$out\probe-run-me-$Case-*.txt"                           # the watcher must see only the removal
      Remove $many | Out-Null
    } else { Install slow $slow 1.0.0 | Out-Null }
    Say 'MISSED: it ended before anything happened'
  }
  'after' {
    # After the sign-out or power cut, and a new start of Windows
    $app = if ($Case -like '*-remove') { $many } else { $slow }
    State $app | Out-Null
    $t = Recover
    Check 'nothing may be unresolved' $t '(?s)^(?!.*unresolved)'
    if ($Case -like '*-remove') {
      Check 'the interrupted removal is known' $t 'result (RemovalUnfinished|NotRemoved|Removed|RemovedFilesLeft) '
      if ($t -notmatch 'result Removed') { Check 'it can be finished' (Remove $app) 'result (Removed|RemovedFilesLeft) ' }
    } else {
      Check 'the interrupted install is known' $t 'result (Interrupted|SeemsInstalled|Installed) '
      Check 'it can be installed again' (Install slow $app 1.0.0) 'result Installed '
      Check 'and removed' (Remove $app) 'result Removed '
    }
    Check 'nothing is on record any more' (State $app) 'records=0 runfolders=0'
  }
  'planned' {
    if ($Case -eq 'before') { Check 'install' (Install good $good 1.0.0) 'result Installed ' }
    if ($Case -eq 'marked') {
      Check 'the planned deletion is noticed' (Install good $good 1.0.0) 'refused RestartFirst'
      Check 'the person goes on, and is told to restart' (Install good $good 1.0.0 @('--go-on')) 'result Installed .* restart'
    }
    if ($Case -eq 'restarted') {
      $t = State $good
      Say "FINDING: after the restart the newly installed app.exe is $(if ($t -match 'app=1') { 'STILL THERE' } else { 'GONE' })"
      Check 'a repair goes through now' (Install good $good 1.0.0) 'result Installed [^\r\n]*exit=0\r?\n'
      Check 'remove' (Remove $good) 'result Removed '
    }
  }
  default { throw "no such part: $Part" }
}
if ($failed) { Say "$failed failed"; exit 1 }
exit 0
