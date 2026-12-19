# run-w1.ps1: W1 (plan §2.2) on Windows 11. The stubs are written here by lcn-viewstub.exe, as
# Basecamp's installer will write them, loaded on Windows' own loader, and what Defender, Code
# Integrity and the taskbar make of them is read by file name. Changes no setting.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File run-w1.ps1 [-Taskbar] [-CiOnly]
#
# -CiOnly (CI's Windows job) runs only the vectors, the units, the loader and the check's cases: no Defender,
# Code Integrity, Mark of the Web or taskbar parts.
#
# The bundle's layout (nix build .#w1-windows): bin\ (the emitter, the hosts, the units),
# adapter\lcn_qml_adapter.dll (neither beside the hosts nor beside the stubs), plain\plain.dll (an
# ordinary unsigned library), format1.txt (the vectors). Results go to out\report.txt.
param([switch]$Taskbar, [switch]$CiOnly)
$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot
$out = Join-Path $root 'out'
New-Item -ItemType Directory -Force $out | Out-Null
$report = Join-Path $out 'report.txt'
$fail = 0

# Shown and recorded, never returned: Run's only output is the exit code.
function Say([string]$s) {
  Write-Host $s
  Add-Content -Path $report -Value $s -Encoding UTF8
}

# Runs a program, records its output and exit code, and returns the exit code.
function Run([string]$label, [string]$exe, [string[]]$argv) {
  $o = & $exe @argv 2>&1 | ForEach-Object { "$_" }
  $code = $LASTEXITCODE
  Say "[$label] exit $code"
  foreach ($l in $o) { Say "  $l" }
  return $code
}

function Fresh([string]$dir) {
  if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
  New-Item -ItemType Directory $dir | Out-Null
}

$t0 = Get-Date
Say "W1 started $($t0.ToString('o')) in $root"
# The revision the bundle was built from (nix build .#w1-windows writes it).
$revFile = Join-Path $root 'REVISION'
Say "bundle: logos-qt-host $(if (Test-Path $revFile) { (Get-Content $revFile -Raw).Trim() } else { 'revision unknown' })"

# ---- the machine, read only ----
$os = Get-CimInstance Win32_OperatingSystem
$cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
Say "OS: $($os.Caption) $($cv.DisplayVersion) $($os.Version).$($cv.UBR)"
if (-not $CiOnly) {
$mp = Get-MpComputerStatus
Say ("Defender: real-time $($mp.RealTimeProtectionEnabled), behaviour $($mp.BehaviorMonitorEnabled), " +
  "IOAV $($mp.IoavProtectionEnabled), on-access $($mp.OnAccessProtectionEnabled), tamper $($mp.IsTamperProtected), " +
  "engine $($mp.AMEngineVersion), signatures $($mp.AntivirusSignatureVersion)")
$pref = Get-MpPreference
Say ("Defender settings: MAPS $($pref.MAPSReporting), samples $($pref.SubmitSamplesConsent), " +
  "PUA $($pref.PUAProtection), cloud block level $($pref.CloudBlockLevel)")
$ci = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy' -ErrorAction SilentlyContinue
Say "Smart App Control: VerifiedAndReputablePolicyState $($ci.VerifiedAndReputablePolicyState) (0 off, 1 on, 2 evaluation)"
}

# ---- the stubs, written on Windows ----
$vs = Join-Path $root 'bin\lcn-viewstub.exe'
$hash = Join-Path $root 'bin\vs-hash.exe'
$stubs = Join-Path $root 'stubs'
Fresh $stubs
$names = 1..50 | ForEach-Object { 'view_{0:d2}' -f $_ }
foreach ($m in $names) {
  & $vs emit --format 1 --platform windows-x86_64 $m -o (Join-Path $stubs "lib$m.view.dll")
  if ($LASTEXITCODE -ne 0) { Say "emit $m failed"; $fail++ }
}
Copy-Item (Join-Path $root 'plain\plain.dll') $stubs
Say "wrote $($names.Count) stubs and plain.dll into $stubs"
# A folder whose name is outside the machine's code page (Greek omega, CJK): the command reads UTF-16.
$uDir = Join-Path $root ('stubs-' + [string][char]0x03A9 + [char]0x8996)
Fresh $uDir
$uf = Join-Path $uDir 'libview_01.view.dll'
& $vs emit --format 1 --platform windows-x86_64 view_01 -o $uf
if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $uf) -and
    (Get-FileHash -LiteralPath $uf).Hash -eq (Get-FileHash (Join-Path $stubs 'libview_01.view.dll')).Hash) {
  Say 'emit into a folder outside the code page: the same bytes'
} else { Say 'emit into a folder outside the code page failed'; $fail++ }

# Every vector, every platform: the Windows-built emitter must give the same bytes.
$vec = Join-Path $root 'vec'
Fresh $vec
$nv = 0
foreach ($line in Get-Content (Join-Path $root 'format1.txt')) {
  if ($line.StartsWith('#') -or $line.Trim() -eq '') { continue }
  $p, $m, $size, $d = $line.Split(' ')
  $f = Join-Path $vec "$p.$m"
  & $vs emit --format 1 --platform $p $m -o $f
  $s2 = (Get-Item $f).Length
  $d2 = (& $hash blake3 $f).Trim()
  if ("$s2 $d2" -ne "$size $d") { Say "vector differs: $p $m $s2 $d2, expected $size $d"; $fail++ }
  $nv++
}
Say "vectors: $nv compared"

# ---- the loader ----
$sh = Join-Path $root 'bin\stubhost.exe'
$adapter = Join-Path $root 'adapter\lcn_qml_adapter.dll'
if ((Run 'units' (Join-Path $root 'bin\vs-units.exe') @()) -ne 0) { $fail++ }
if ((Run 'no adapter in the process' $sh @('noadapter', (Join-Path $stubs 'libview_01.view.dll'))) -ne 0) { $fail++ }
# The same module from a second file too (a view restarted while its old copy is still mapped).
$again = Join-Path $root 'again'
Fresh $again
Copy-Item (Join-Path $stubs 'libview_01.view.dll') $again
$pairs = foreach ($m in $names) { $m; (Join-Path $stubs "lib$m.view.dll") }
$pairs += @('view_01', (Join-Path $again 'libview_01.view.dll'))
if ((Run '50 stubs at once, view_01 from two files' $sh (@('load', $adapter) + $pairs)) -ne 0) { $fail++ }
if ((Run 'plain.dll' $sh @('plain', (Join-Path $stubs 'plain.dll'))) -ne 0) { $fail++ }

# ---- the before-load check and the trusted-native list (docs/TRUSTED-NATIVE.md) ----
# Runs a program and fails unless it exits with $want and its output matches $pattern.
function Expect([string]$label, [string]$exe, [string[]]$argv, [int]$want, [string]$pattern) {
  $o = (& $exe @argv 2>&1 | ForEach-Object { "$_" }) -join "`n"
  $code = $LASTEXITCODE
  Say "[$label] exit $code"
  foreach ($l in ($o -split "`n")) { Say "  $l" }
  if ($code -ne $want -or $o -notmatch $pattern) { Say "  expected exit $want and /$pattern/"; return 1 }
  return 0
}
# A list as the format wants it: ASCII, LF line ends (PowerShell's own writers add CR).
function ListFile([string]$path, [string[]]$lines) {
  [IO.File]::WriteAllText($path, (($lines | ForEach-Object { "$_`n" }) -join ''), [Text.Encoding]::ASCII)
}
$sc = Join-Path $root 'bin\sc-tool.exe'
$fail += Expect 'check units' (Join-Path $root 'bin\sc-units.exe') @() 0 'check units: ok'
$fail += Expect 'check: a stub' $sc @('check', 'view_01', (Join-Path $stubs 'libview_01.view.dll')) 0 '^yes: stub'
$fail += Expect 'check: another name' $sc @('check', 'view_02', (Join-Path $stubs 'libview_01.view.dll')) 1 '^no: '
$plainDll = Join-Path $stubs 'plain.dll'
$fail += Expect 'check: plain.dll unlisted' $sc @('check', 'wallet', $plainDll) 1 'not on the trusted-native list'
$pd = (& (Join-Path $root 'bin\vs-hash.exe') blake3 $plainDll).Trim()
$work = Join-Path $out 'check'
Fresh $work
ListFile (Join-Path $work 'tn.list') @("wallet $pd")
$fail += Expect 'check: plain.dll listed' $sc @('check', 'wallet', $plainDll, (Join-Path $work 'tn.list')) 0 '^yes: trusted-native'
$fail += Expect 'check: listed under another name' $sc @('check', 'chat', $plainDll, (Join-Path $work 'tn.list')) 1 '^no: '

# The list beside the program, with the shipped library; arguments and the environment name a decoy.
$bd = Join-Path $work 'beside'
Fresh $bd
Copy-Item (Join-Path $root 'bin\sc-beside.exe') $bd
$sb = Join-Path $bd 'sc-beside.exe'
$l = Join-Path $bd 'trusted-native.list'
$decoy = Join-Path $work 'decoy.list'
ListFile $decoy @('decoy 0000000000000000000000000000000000000000000000000000000000000000')
$env:TRUSTED_NATIVE_LIST = $decoy
$z = '0000000000000000000000000000000000000000000000000000000000000000'
$fail += Expect 'beside: no list' $sb @('--list', $decoy) 0 '^entries: 0$'
ListFile $l @('# two', "wallet $z", "logos_x $z")
$fail += Expect 'beside: two entries' $sb @('--list', $decoy) 0 '^entries: 2$'
[IO.File]::WriteAllText($l, "wallet $z`r`n", [Text.Encoding]::ASCII)
$fail += Expect 'beside: CRLF' $sb @() 1 '^error: .*line 1'
Remove-Item $l
New-Item -ItemType Directory $l | Out-Null
$fail += Expect 'beside: a folder in its place' $sb @() 1 '^error: '
Remove-Item $l
[IO.File]::WriteAllBytes($l, [byte[]]::new(1048577))
$fail += Expect 'beside: over 1 MiB' $sb @() 1 '^error: .*at most'
Remove-Item $l
# [P6-C2] Reparse points (NTFS directory junctions and symbolic links) in the list's place MUST be
# refused as TN_NOT_REGULAR (`not a regular file`) — never followed!
$juncTarget = Join-Path $work 'junc-target'
Fresh $juncTarget
$juncOut = cmd /c mklink /J "`"$l`"" "`"$juncTarget`"" 2>&1
if ($LASTEXITCODE -eq 0) {
  $fail += Expect 'beside: NTFS junction refused (P6-C2)' $sb @() 1 '^error: .*not a regular file'
  cmd /c rmdir "`"$l`"" | Out-Null
} else {
  Say "[beside: junction] failed to create NTFS junction: $juncOut"
  $fail++
}
$target = Join-Path $work 'elsewhere.list'
ListFile $target @("wallet $z")
$linked = $false
try { New-Item -ItemType SymbolicLink -Path $l -Target $target -ErrorAction Stop | Out-Null; $linked = $true }
catch { Say "[beside: symlink] skipped: cannot make a symbolic link here ($($_.Exception.Message))" }
if ($linked) {
  $fail += Expect 'beside: symlink refused (P6-C2)' $sb @() 1 '^error: .*not a regular file'
  Remove-Item $target
  $fail += Expect 'beside: dangling symlink refused (P6-C2)' $sb @() 1 '^error: .*not a regular file'
  Remove-Item $l
}
Remove-Item Env:TRUSTED_NATIVE_LIST

if ($CiOnly) {
  Say "W1 (CI) finished $((Get-Date).ToString('o')): $fail failures"
  exit $fail
}

# ---- a Defender scan of the folder, cloud lookups included; it reports and changes nothing ----
$mpcmd = Join-Path $env:ProgramFiles 'Windows Defender\MpCmdRun.exe'
$code = Run 'MpCmdRun scan of stubs' $mpcmd @('-Scan', '-ScanType', '3', '-File', $stubs, '-DisableRemediation')
if ($code -ne 0) { Say "the scan found something (exit ${code}; 2 means threats)"; $fail++ }

# ---- the same files with a Mark of the Web (zone 3) ----
$motw = Join-Path $root 'motw'
Fresh $motw
Get-ChildItem $stubs | ForEach-Object {
  $f = Join-Path $motw $_.Name
  Copy-Item $_.FullName $f
  Set-ItemProperty $f -Name IsReadOnly -Value $false
  Set-Content -Path $f -Stream Zone.Identifier -Value "[ZoneTransfer]`r`nZoneId=3" -Encoding ASCII
  Set-ItemProperty $f -Name IsReadOnly -Value $true
}
$pairs = foreach ($m in $names) { $m; (Join-Path $motw "lib$m.view.dll") }
if ((Run '50 stubs with a Mark of the Web' $sh (@('load', $adapter) + $pairs)) -ne 0) { $fail++ }
if ((Run 'plain.dll with a Mark of the Web' $sh @('plain', (Join-Path $motw 'plain.dll'))) -ne 0) { $fail++ }
$code = Run 'MpCmdRun scan of motw' $mpcmd @('-Scan', '-ScanType', '3', '-File', $motw, '-DisableRemediation')
if ($code -ne 0) { $fail++ }

# ---- the taskbar, in the console session (a one-time scheduled task, deleted afterwards) ----
if ($Taskbar) {
  $cmd = Join-Path $out 'stubwin.cmd'
  $rep = Join-Path $out 'stubwin.txt'
  $win = Join-Path $root 'bin\stubwin.exe'
  $a = ($names[0..4] | ForEach-Object { "$_ `"$(Join-Path $stubs "lib$_.view.dll")`"" }) -join ' '
  Set-Content -Path $cmd -Encoding ASCII -Value "@`"$win`" `"$rep`" `"$adapter`" $a"
  if (Test-Path $rep) { Remove-Item $rep }
  schtasks /create /tn lcn-q1-w1 /tr "`"$cmd`"" /sc once /st 23:59 /it /f | Out-Null
  schtasks /run /tn lcn-q1-w1 | Out-Null
  $deadline = (Get-Date).AddSeconds(90)
  while ((Get-Date) -lt $deadline -and -not ((Test-Path $rep) -and (Select-String -Path $rep -Pattern '^after: window' -Quiet))) {
    Start-Sleep -Seconds 2
  }
  Start-Sleep -Seconds 2
  schtasks /delete /tn lcn-q1-w1 /f | Out-Null
  if (Test-Path $rep) {
    Say "[taskbar] stubwin's report:"
    Get-Content $rep | ForEach-Object { Say "  $_" }
  } else {
    Say "[taskbar] stubwin wrote no report"
    $fail++
  }
}

# ---- what Defender and Code Integrity recorded since the start, by file name ----
Start-Sleep -Seconds 5
$ours = [regex]::Escape($root)
$det = @(Get-MpThreatDetection -ErrorAction SilentlyContinue |
  Where-Object { $_.InitialDetectionTime -ge $t0 -and (($_.Resources -join ' ') -match $ours) })
Say "Defender detections naming this folder: $($det.Count)"
foreach ($d in $det) { Say "  $($d.ThreatID) $($d.ActionSuccess) $($d.Resources -join ', ')" }
$dev = @(Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-Windows Defender/Operational'; StartTime = $t0 } -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match $ours })
Say "Defender events naming this folder: $($dev.Count)"
foreach ($e in $dev) {
  # The event's own fields carry the file and, for uploads (2050), its SHA-256.
  $vals = @($e.Properties | ForEach-Object { "$($_.Value)" })
  $file = $vals | Where-Object { $_ -match $ours } | Select-Object -First 1
  $sha = $vals | Where-Object { $_ -match '^[0-9a-fA-F]{64}$' } | Select-Object -First 1
  Say "  $($e.Id) $($e.TimeCreated.ToString('o')) $(($e.Message -split "`n")[0].Trim()) $file $sha"
}
$cie = @(Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-CodeIntegrity/Operational'; StartTime = $t0 } -ErrorAction SilentlyContinue)
$ciOurs = @($cie | Where-Object { $_.Message -match $ours -or $_.Message -match 'lcn_qml_adapter|plain\.dll|\.view\.dll|stubhost|stubwin' })
Say "Code Integrity events since the start: $($cie.Count); naming our files: $($ciOurs.Count)"
foreach ($e in $ciOurs) { Say "  $($e.Id) $($e.TimeCreated.ToString('o')) $(($e.Message -split "`n")[0])" }
if ($det.Count -gt 0) { $fail++ }

Say "W1 finished $((Get-Date).ToString('o')): $fail failures"
exit $fail
