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
  [string]$Kit = '',
  [switch]$SignInOff            # cleanup: this visit turned automatic sign-in on, so it goes off again
)
$ErrorActionPreference = 'Stop'
$root = 'C:\icesuite-manager-lab'
$probe = "$root\kit\lab-probe.exe"; $installers = "$root\kit\installers"; $out = "$root\out"; $secret = "$root\secret"
$accounts = 'icesuite-std', 'icesuite-adm'
$sids = "$root\accounts.txt"
$ourMark = 'icesuite-manager lab visit'             # the accounts' description: only accounts with it are ever deleted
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

# Whether a probe of another part has let its program go.
function OthersLetGo([string]$part, [string]$case) { OthersSaid $part $case 'reached letgo' }
function OthersSaid([string]$part, [string]$case, [string]$pattern) {
  # in any of its files: a part may run several probes at once
  [bool](Get-ChildItem "$out\probe-$part-me-$case-*.txt" -ErrorAction SilentlyContinue | Where-Object { (ReadProbe ([pscustomobject]@{ File = $_.FullName })) -match $pattern })
}
function DatThere([string]$app) { Test-Path "$(MyFolder $app)\unins000.dat" }
# The standard account's list and programs can't be reached from here, so there the kill goes by time.
function ListedFor([string]$app) { if ($Who -eq 'standard') { Start-Sleep 2; $false } else { Listed $app } }
function KillProbe($run) {
  if ($Who -eq 'standard') { (Launch "$env:SystemRoot\System32\taskkill.exe" @('/F', '/PID', "$($run.Process.Id)")).WaitForExit(20000) | Out-Null }
  else { Stop-Process -Id $run.Process.Id -Force }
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

# Programs of this visit: from its folder, from the apps' and the manager's folders, of the two accounts, and uninstallers' second
# programs in this account's TEMP.
function OurPrograms {
  $places = "$root\*", "$env:LOCALAPPDATA\IceSuite Manager Lab\*", '*\icesuite-live-*\*', "$env:TEMP\*\_unins.tmp"
  $places += $accounts | ForEach-Object { Join-Path (Split-Path -Parent $env:USERPROFILE) "$_*\*" }
  Get-Process | Where-Object { $p = $_; $p.Name -match '^installer-[0-9a-f]{8}' -or ($p.Path -and @($places | Where-Object { $p.Path -like $_ })) }
}
# What the visit could change, one line each: written down before its first change and compared at its end.
function SignsInByItself { (Get-Item 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon').GetValue('AutoAdminLogon') -eq '1' }
function MachineState {
  $lines = @()
  foreach ($hive in 'HKCU:', 'HKLM:') {
    foreach ($soft in 'Software', 'Software\WOW6432Node') {
      $base = "$hive\$soft\Microsoft\Windows\CurrentVersion"
      foreach ($k in @(Get-ChildItem "$base\Uninstall" -ErrorAction SilentlyContinue | Where-Object { $_.PSChildName -like 'IceSuite*' })) {
        $lines += "entry: $base\Uninstall\$($k.PSChildName) $($k.GetValue('DisplayVersion'))"
      }
      foreach ($run in 'Run', 'RunOnce') {
        $k = Get-Item "$base\$run" -ErrorAction SilentlyContinue
        if ($k) { foreach ($v in $k.GetValueNames()) { $lines += "$($run): $base $v = $($k.GetValue($v))" } }
      }
    }
  }
  foreach ($parent in "$env:LOCALAPPDATA\Programs", $env:ProgramFiles, ${env:ProgramFiles(x86)}) {
    foreach ($d in @(Get-ChildItem $parent -Directory -Force -ErrorAction SilentlyContinue)) { $lines += "folder: $($d.FullName)" }
  }
  foreach ($d in $root, "$env:LOCALAPPDATA\IceSuite Manager Lab", 'R:\') { if (Test-Path $d) { $lines += "folder: $d" } }
  $manager = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'      # must be readable: no try here
  foreach ($name in 'PendingFileRenameOperations', 'PendingFileRenameOperations2') {
    if ($manager.PSObject.Properties[$name]) {
      $pairs = @($manager.$name)
      for ($i = 0; $i -lt $pairs.Count; $i += 2) { $lines += "planned: $($pairs[$i]) -> $($pairs[$i + 1])" }
    }
  }
  foreach ($a in $accounts) { if (Get-LocalUser $a -ErrorAction SilentlyContinue) { $lines += "account: $a" } }
  foreach ($p in @(Get-CimInstance Win32_UserProfile)) { $lines += "profile: $($p.LocalPath)" }
  foreach ($t in @(Get-ScheduledTask | Where-Object { $_.TaskName -like 'icesuite-*' })) { $lines += "task: $($t.TaskName)" }
  foreach ($t in @(Get-ChildItem $env:TEMP -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^(is-.*\.tmp|_iu.*|icesuite-.*)$' })) { $lines += "temp: $($t.Name)" }
  foreach ($p in @(OurPrograms)) { $lines += "running: $($p.Name)" }
  $lines += "sign-in: automatic sign-in is $(if (SignsInByItself) { 'on' } else { 'off' })"
  @($lines | ForEach-Object { $_ -replace '[\r\n]+', ' ' } | Sort-Object -Unique)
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
    $before = @(MachineState)
    if (@($before) -match 'icesuite-live-|IceSuite Manager Lab') { throw "something of an earlier visit is there: $(@($before) -match 'icesuite-live-|IceSuite Manager Lab')" }
    # first beside the kit, from where it goes home, then where the cleanup finds it after any number of restarts
    $home1 = Join-Path (Split-Path -Parent $Kit) 'results'
    New-Item -ItemType Directory -Force $home1 | Out-Null
    [IO.File]::WriteAllLines("$home1\state-before.txt", [string[]]$before)
    New-Item -ItemType Directory -Force $root | Out-Null
    [IO.File]::WriteAllLines("$root\state-before.txt", [string[]]$before)
    New-Item -ItemType Directory -Force $out, $secret | Out-Null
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
      New-LocalUser $a -Password (ConvertTo-SecureString $password -AsPlainText -Force) -PasswordNeverExpires -Description $ourMark | Out-Null
      [IO.File]::AppendAllText($sids, "$a $((Get-LocalUser $a).SID.Value)`r`n")        # finds the profile when the account is gone
    }
    Add-LocalGroupMember -SID S-1-5-32-545 -Member 'icesuite-std'
    Add-LocalGroupMember -SID S-1-5-32-544 -Member 'icesuite-adm'
    Say "Windows $((Get-CimInstance Win32_OperatingSystem).Version); ready"
  }
  'admin-app' {
    # An uninstaller that asks for administrator rights: a per-user app whose setup was once run with those rights.
    Elevated 'me' "$installers\good-1.0.0.exe" @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
    if (-not (Listed $good)) { throw 'the app was not installed for this user' }
    Say 'ready'
  }
  'quiet' {
    # Before a power cut: Windows isn't installing anything and doesn't wait for a restart. A cut then could break Windows itself.
    $what = ''
    foreach ($i in 1..$(if ($Case -eq 'once') { 1 } else { 60 })) {       # once: CI only wants to see that it can be asked
      $what = @(
        if (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\RebootPending') { 'parts of Windows wait for a restart' }
        if (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\WindowsUpdate\Auto Update\RebootRequired') { 'an update waits for a restart' }
        if (Get-Process TiWorker -ErrorAction SilentlyContinue) { 'Windows is installing something' }
        if ((New-Object -ComObject Microsoft.Update.Session).CreateUpdateInstaller().IsBusy) { 'Windows Update is installing' }
      ) -join ', '
      if (-not $what -or $what -match 'restart') { break }                  # a restart doesn't come by waiting
      if ($Case -ne 'once') { Start-Sleep 10 }
    }
    if ($what) { Say "$(if ($Case -eq 'once') { 'NOTE' } else { 'REFUSED, no power cut' }): $what"; exit 1 }
    Say 'Windows is quiet'
  }
  'after-cuts' {
    $r = "$(Repair-Volume -DriveLetter $env:SystemDrive[0] -Scan)"
    Say "the scan of drive C says: $r"
    Check 'drive C has no errors after the power cuts' $r '^NoErrorsFound$'
  }
  'flush' {
    # Before a power cut: everything so far is on the disk, so that the cut hits only what the test does after this.
    # Nothing is flushed later: that would save the very changes whose loss is being tested.
    [Microsoft.Win32.Registry]::CurrentUser.Flush()
    foreach ($hive in 'SOFTWARE', 'SYSTEM', 'SAM') {
      $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($hive)
      if (-not $k) { throw "can't open $hive" }
      $k.Flush(); $k.Close()
    }
    Say 'flushing the disk'
    Write-VolumeCache -DriveLetter $env:SystemDrive[0]
  }
  'remove-admin-app' { Uninstall $good; Uninstall $admin }
  'remove-drive-app' { Remove-Item "R:\$many" -Recurse -Force -ErrorAction SilentlyContinue; Say 'the files on the second drive are removed' }
  'accept' {
    # Watches the prompt. "Accepted", played: once the manager let its program go, the same one runs with administrator
    # rights, and then the manager's own copy, which still waits at the prompt, is ended.
    $as, $what = $Case -split '-', 2
    if (-not (Until 180 { OthersLetGo 'elevate' $Case })) { throw 'the other part never started its program' }
    Say "FINDING: a prompt for administrator rights was up: $(Until 15 { Get-Process consent -ErrorAction SilentlyContinue })"
    if ($as -eq 'nobody') { exit 0 }
    $mine = Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -like "$env:LOCALAPPDATA\IceSuite Manager Lab\runs\*" -or $_.ExecutablePath -eq "$(MyFolder $good)\unins000.exe" }
    if ($what -eq 'remove') { Elevated $as "$(MyFolder $good)\unins000.exe" @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') }
    else {
      $file = Get-ChildItem "$env:LOCALAPPDATA\IceSuite Manager Lab\runs\run-*\setup\installer-*.exe" | Select-Object -First 1
      Elevated $as $file.FullName @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
    }
    $mine | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Say "the elevated copy has ended; of the manager's own, $(@($mine).Count) ended"
  }
  'drive' {
    # A second drive that can be taken away: a virtual disk. Case: make, detach, attach, delete
    $disk = "$root\drive.vhd"
    $steps = switch ($Case) {
      'make' { "create vdisk file=`"$disk`" maximum=512 type=expandable", "select vdisk file=`"$disk`"", 'attach vdisk', 'create partition primary', 'format fs=ntfs quick label=icesuite-lab', 'assign letter=R' }
      'detach' { "select vdisk file=`"$disk`"", 'detach vdisk' }
      'attach' { "select vdisk file=`"$disk`"", 'attach vdisk' }
    }
    if ($Case -eq 'make' -and (Test-Path 'R:\')) { throw 'there is a drive R already' }
    [IO.File]::WriteAllLines("$root\diskpart.txt", [string[]]$steps)
    diskpart /s "$root\diskpart.txt" | Out-Null
    if ($LASTEXITCODE) { throw "diskpart: $LASTEXITCODE" }
    $there = Until 20 { (Test-Path 'R:\') -eq ($Case -ne 'detach') }
    Say "drive: $Case $(if ($there) { 'done' } else { 'FAILED' })"
    if (-not $there) { exit 1 }
  }
  'mark' {
    & $probe mark "$(MyFolder $good)\app.exe" | ForEach-Object { Say $_ }
    if ($LASTEXITCODE) { exit 1 }
  }
  'halfway' {
    # Returns at the moment to sign out, restart or cut the power. Case: signout|restart|power, install|remove, and for
    # remove the moment: start, files (being deleted) or done (just after "Removed")
    $how, $what, $moment = $Case -split '-'
    if (-not (Until 120 { OthersLetGo 'run' $Case })) { throw 'the other part never started its program' }
    if ($what -eq 'install') { Start-Sleep 3 }                            # the slow installer waits 8 s before it copies
    elseif ($moment -eq 'files') {
      if (-not (Until 60 { -not (Listed $many) })) { throw 'the entry never went' }
      if (-not (DatThere $many)) { Say 'MISSED: it was over before the cut'; exit 3 }
    } elseif ($moment -eq 'done') {
      if (-not (Until 180 { OthersSaid 'run' $Case 'result Removed ' })) { throw 'it was never removed' }
      Start-Sleep -Milliseconds 1500
    }
    if ($how -eq 'restart') { Say 'restarting Windows'; shutdown /r /t 0 /f }
    if ($how -eq 'signout') {
      logoff (Get-Process explorer | Where-Object { $_.SessionId -gt 0 } | Select-Object -First 1).SessionId
      Until 60 { -not (Get-Process explorer -ErrorAction SilentlyContinue) } | Out-Null
      Say "signed out; still running: $((Get-Process | Where-Object { $_.Name -match '^(installer-|unins|_unins|lab-probe)' }).Name -join ' ')"
    }
  }
  'collect' {
    New-Item -ItemType Directory -Force $Kit | Out-Null
    if (Test-Path $out) { Copy-Item "$out\*.txt" $Kit }
  }
  'cleanup' {
    if (-not (Test-Path "$root\state-before.txt")) { Write-Output 'FAIL no state from before the visit: nothing was removed, nothing can be compared'; exit 1 }
    $before = @([IO.File]::ReadAllLines("$root\state-before.txt"))
    # Each step by itself: one that fails is named and keeps none of the others from running.
    $script:left = @()
    function Step([string]$what, [scriptblock]$do) {
      foreach ($i in 1..5) { try { & $do; return } catch { $why = "$_"; Start-Sleep 2 } }
      $script:left += "$what ($why)"
    }
    # After a kill the step that ran then still goes on: it could install the next app, or restart Windows, beside this.
    # This script itself runs from the visit's own folder, not from there.
    function NewTasks { Get-ScheduledTask | Where-Object { $_.TaskName -like 'icesuite-desktop-*' -and $before -notcontains "task: $($_.TaskName)" } }
    Step 'the step that was running' {
      NewTasks | Where-Object { "$($_.State)" -ne 'Ready' } | Stop-ScheduledTask
      $steps = { Get-CimInstance Win32_Process | Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -like "*$root\guest.ps1*" } }
      foreach ($p in @(& $steps)) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
      Start-Sleep 1
      if (@(& $steps)) { throw 'it still runs' }
    }
    Step 'programs still running' {
      foreach ($p in @(OurPrograms)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
      Start-Sleep 1
      if (@(OurPrograms)) { throw "$(@(OurPrograms).Name -join ', ')" }
    }
    # first what would matter most if it stayed: an administrator account and its password
    Step 'the task with the other account' { Get-ScheduledTask | Where-Object { $_.TaskName -eq 'icesuite-manager-lab' } | Unregister-ScheduledTask -Confirm:$false }
    foreach ($a in $accounts) {
      $user = Get-LocalUser $a -ErrorAction SilentlyContinue
      if ($user -and $user.Description -ne $ourMark) { $script:left += "the account $a isn't ours: left alone"; continue }
      $sid = if ($user) { $user.SID.Value } elseif (Test-Path $sids) { ([IO.File]::ReadAllLines($sids) -match "^$a ") -replace '^\S+ ' | Select-Object -Last 1 }
      if ($user) { Step "the account $a" { Disable-LocalUser $a } }
      if ($sid) { Step "the profile of $a" { Get-CimInstance Win32_UserProfile -Filter "SID='$sid'" | Remove-CimInstance } }
      Step "the account $a" { if (Get-LocalUser $a -ErrorAction SilentlyContinue) { Remove-LocalUser $a } }
    }
    Step 'the passwords' { if (Test-Path $secret) { Remove-Item $secret -Recurse -Force } }
    Step 'automatic sign-in, turned on for the visit' {
      if ($SignInOff -and $before -contains 'sign-in: automatic sign-in is off' -and (SignsInByItself)) {
        $tool = 'C:\icesuite-lab\autologon.ps1'                             # icesuite-lab's own; it deletes the stored password too
        if (Test-Path $tool) { powershell -NoProfile -ExecutionPolicy Bypass -File $tool off $env:USERNAME $env:COMPUTERNAME | Out-Null }
        if ((SignsInByItself) -or $LASTEXITCODE) { throw 'run: win autologon off' }
      }
    }
    Step 'the second drive' {
      if (Test-Path "$root\drive.vhd") {
        [IO.File]::WriteAllLines("$root\diskpart.txt", [string[]]("select vdisk file=`"$root\drive.vhd`"", 'detach vdisk'))
        diskpart /s "$root\diskpart.txt" | Out-Null                         # fails when it is detached already
        if (Test-Path 'R:\') { throw 'still attached' }
      }
    }
    foreach ($app in $good, $slow, $many, $admin) { Step "the app $app" { Uninstall $app } }
    Step "the manager's own folder" { $d = "$env:LOCALAPPDATA\IceSuite Manager Lab"; if (Test-Path $d) { Remove-Item $d -Recurse -Force } }
    # what 'win desktop' couldn't tidy up when the session or the power went
    Step "'win desktop' tasks" {
      foreach ($t in @(NewTasks)) {
        Unregister-ScheduledTask -TaskName $t.TaskName -Confirm:$false
      }
    }
    Step "'win desktop' folders" {                                          # by themselves: a power cut can lose the task and keep its folder
      foreach ($d in @(Get-ChildItem $env:TEMP -Directory -Force -Filter 'icesuite-desktop-*' | Where-Object { $before -notcontains "temp: $($_.Name)" })) {
        Remove-Item -LiteralPath $d.FullName -Recurse -Force
      }
    }
    # What another clean-up would need stays until the very end: the state from before, the accounts' numbers, and results that
    # didn't come home.
    $keep = @('state-before.txt', 'accounts.txt'); if ($Case -eq 'keep-results') { $keep += 'out'; $script:left += "the results: they couldn't be brought home" }
    Step 'the folder of the visit' { Get-ChildItem $root -Force | Where-Object { $keep -notcontains $_.Name } | Remove-Item -Recurse -Force }
    $ours = { $_ -match 'icesuite-|IceSuite Manager Lab|^folder: R:|^running: ' -and $_ -notmatch '^planned: ' }     # what another clean-up could remove
    if (-not $script:left -and -not @(MachineState | Where-Object { $before -notcontains $_ -and $_ -ne "folder: $root" } | Where-Object $ours)) {
      Step 'the folder of the visit' { Remove-Item $root -Recurse -Force }
    }
    $left = $script:left
    # The end is the comparison with the state from before, not the list of what was removed.
    $after = @(MachineState)
    $report = @($left | ForEach-Object { "FAIL could not be removed: $_" })
    if (Test-Path "$root\state-before.txt") {
      $after = @($after | Where-Object { $_ -ne "folder: $root" }); $report += "FAIL kept for another clean-up: $root"
    }
    # Off before, on now, and not by this visit: somebody else wants it on
    $signIn = 'sign-in: automatic sign-in is off', 'sign-in: automatic sign-in is on'
    if (-not $SignInOff -and $before -contains $signIn[0] -and $after -contains $signIn[1]) {
      $report += "NOTE automatic sign-in was turned on by somebody else: left on"
      $before = @($before | Where-Object { $_ -ne $signIn[0] }) + $signIn[1]
    }
    $report += @($after | Where-Object { $before -notcontains $_ } | ForEach-Object { "FAIL new since before the visit: $_" })
    foreach ($line in @($before | Where-Object { $after -notcontains $_ })) {
      # Windows itself carries these out at a start
      $report += if ($line -match '^(planned|RunOnce): ') { "NOTE done by a start of Windows: $line" } else { "FAIL gone since before the visit: $line" }
    }
    $bad = @($report -match '^FAIL').Count
    $report += "compared: $($before.Count) lines before, $($after.Count) after, $bad differences that count"
    $report | Write-Output
    if ($Kit) {
      New-Item -ItemType Directory -Force $Kit | Out-Null
      [IO.File]::WriteAllLines("$Kit\state-after.txt", [string[]]$after)
      [IO.File]::WriteAllLines("$Kit\comparison.txt", [string[]]$report)
    }
    if ($bad) { exit 1 }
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
    # ended from outside, as by Task Manager, while files are being deleted
    Check 'install the large one again' (Install many $many 1.0.0) 'result Installed '
    $run = StartProbe @('remove', $many)
    $gone = Until 60 { -not (ListedFor $many) }
    KillProbe $run
    Say "the manager was ended $(if ($gone -and (DatThere $many)) { 'during the deletion' } else { 'at another moment' })"
    EndProbe $run | Out-Null
    Check 'the uninstaller went on by itself' (Recover) 'result Removed '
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
  'elevate' {
    # Nobody answers the prompt. Windows is expected to give up after about two minutes, which counts as a refusal.
    $as, $what = $Case -split '-', 2
    $app = if ($what -eq 'remove') { $good } else { $admin }
    $began = Get-Date
    $seen = StartProbe @('look', '200')                                   # which uninstallers an ordinary program can see
    $t = if ($what -eq 'remove') { Remove $good } else { Install admin $admin 1.0.0 }
    Say "took $([int]((Get-Date) - $began).TotalSeconds) s"
    Say 'right after it:'; State $app | Out-Null
    Start-Sleep 5
    Say '5 s later:'; $left = State $app
    if (-not $seen.Process.HasExited) { KillProbe $seen }
    Say 'uninstallers seen:'; EndProbe $seen | Out-Null
    Say "FINDING: the entry is $(if ($left -match 'not listed') { 'gone' } else { 'there' }) 5 s after"
    switch ($Case) {
      'nobody-remove' { Check 'no answer: nothing was removed' $t 'result NotRemoved ' }
      'nobody-install' { Check 'no answer: nothing was installed' $t 'result (Failed|NotInstalled|Interrupted) ' }
      'me-remove' { Check 'removed by the elevated copy: noticed' $t 'result Removed ' }
      'other-remove' { Check 'removed by another administrator: told truly' $t 'result (Removed|EntryLeft) ' }
      { $_ -in 'me-install', 'other-install' } { Check 'installed for everyone: noticed' $t 'result InstalledForAllUsers ' }
    }
    if ($t -match 'result Removed ') { Check 'and it is true' $left '(?s)not listed.*folder=0' }
    if ($t -match 'result EntryLeft') { Check 'and that is true' $left '(?s)listed user.*exe=0 dat=0' }
  }
  'prepare' {
    # Everything that isn't what the interruption is to hit. A part of its own, so that it can be flushed first.
    Remove-Item "$out\probe-run-me-$Case-*.txt" -ErrorAction SilentlyContinue      # the watcher must see only this run
    if ($Case -like '*-remove-*') { Check 'the large app is there' (Install many $many 1.0.0) 'result Installed ' }
  }
  'run' {
    # Started, then the sign-out, the restart or the power cut comes. Case: as for halfway
    # What the probe writes to the disk for good could take the removal's own changes with it, and a real manager doesn't do that.
    $quietly = if ($Case -like 'power-*') { @('--no-flush') } else { @() }
    if ($Case -like '*-remove-*') {
      Remove $many $quietly | Out-Null
      if ($Case -like '*-done') { Start-Sleep 30 }
    } else { Install slow $slow 1.0.0 $quietly | Out-Null }
    Say 'MISSED: it ended before anything happened'
  }
  'after' {
    # After the sign-out, restart or power cut, and a new start of Windows
    $removing = $Case -like '*-remove-*'
    $app = if ($removing) { $many } else { $slow }
    $found = State $app
    $t = Recover
    if ($Case -like '*-remove-files' -and $t -match 'result (Removed|RemovedFilesLeft) |nothing to recover') {
      $script:failed++; Say 'MISSED: the removal was over before the interruption came, so this says nothing about it'
    }
    Check 'nothing is unresolved' "$($t -notmatch 'unresolved')" 'True'
    if ($Case -like '*-done') {
      # "Removed" was said: is it still true? This decides about RegFlushKey.
      Say "FINDING: after 'Removed' and the cut, the entry is $(if ($found -match 'not listed') { 'gone' } else { 'BACK' }), the record $(if ($found -match 'records=0') { 'gone' } else { 'BACK' })"
      if ($found -notmatch 'not listed') {
        Check 'the way out: a repair' (Install many $many 1.0.0 @('--repair')) 'result Installed '
        Check 'and removing it' (Remove $many) 'result Removed '
      }
    } elseif ($removing) {
      Check 'the interrupted removal is known' $t 'result (RemovalUnfinished|NotRemoved|EntryLeft|Removed|RemovedFilesLeft) '
      if ($t -match 'result (RemovalUnfinished|NotRemoved) ') { Check 'it can be finished' (Remove $app) 'result (Removed|RemovedFilesLeft) ' }
      if ($t -match 'result EntryLeft ') {
        Check 'the way out: a repair' (Install many $many 1.0.0 @('--repair')) 'result Installed '
        Check 'and removing it' (Remove $many) 'result Removed '
      }
    } else {
      Check 'the interrupted install is known' $t 'result (Interrupted|SeemsInstalled|Installed) '
      Check 'it can be installed again' (Install slow $app 1.0.0) 'result Installed '
      Check 'and removed' (Remove $app) 'result Removed '
    }
    Check 'nothing is on record any more' (State $app) 'records=0 runfolders=0'
  }
  'detached' {
    # The app on a second drive. Case: before (its removal stops halfway), gone (the drive is away)
    if ($Case -eq 'before') {
      (Launch "$installers\many-1.0.0.exe" @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=R:\$many")).WaitForExit(300000) | Out-Null
      $run = StartProbe @('remove', $many)
      Until 60 { -not (ListedFor $many) } | Out-Null
      Get-Process '_unins*' -ErrorAction SilentlyContinue | Stop-Process -Force
      Check 'stopped halfway' (EndProbe $run) 'result RemovalUnfinished '
    } else {
      Check 'the drive is away: it cannot be told' (Recover) 'result CantCheck '
      Check 'a removal is not possible' (Remove $many) 'refused '
      Check 'it can be forgotten' (Probe @('forget', $many)) '(?m) forgotten\r?$'
      Check 'only once' (Probe @('forget', $many)) 'not forgotten'
      Check 'nothing is on record any more' (State $many) 'records=0 runfolders=0'
    }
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
