# run-form-b-win.ps1: Native Windows Form B test runner for `qt-host-windows-bundle`
# [G1316, G1317, P6-C2, P6-C3, P6-C4, NC-P6-7, NC-P6-8].
#
# Runs with ambient PATH scrubbed to Windows system dirs so every binary proves it resolves
# all Qt 6.12.1 and MinGW UCRT (MCF) DLLs strictly from its own application directory (`bin\`).
param([switch]$RealWindow)
$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot
$bin = Join-Path $root 'bin'
$out = Join-Path $root 'out'
New-Item -ItemType Directory -Force $out | Out-Null
$report = Join-Path $out 'form-b-report.txt'
$fail = 0

function Say([string]$s) {
  Write-Host $s
  Add-Content -Path $report -Value $s -Encoding UTF8
}

function RunTest([string]$label, [string]$exe, [string[]]$argv = @()) {
  if (-not (Test-Path $exe)) {
    Say "[$label] MISSING: $exe"
    return 1
  }
  $o = & $exe @argv 2>&1 | ForEach-Object { "$_" }
  $code = $LASTEXITCODE
  Say "[$label] exit $code"
  foreach ($l in $o) { Say "  $l" }
  return $code
}

# Scrub ambient PATH to prove closed-set application-directory DLL resolution [P6-C3].
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
if (-not $RealWindow) {
  $env:QT_QPA_PLATFORM = 'offscreen'
} else {
  Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue
}
$env:QML2_IMPORT_PATH = Join-Path $root 'lib\qt-6\qml'
$env:QML_IMPORT_PATH = $env:QML2_IMPORT_PATH
$env:QT_PLUGIN_PATH = Join-Path $root 'lib\qt-6\plugins'

Say "Form B Windows suite started $((Get-Date).ToString('o')) in $root (RealWindow=$RealWindow)"

$tests = @(
  @('cbor_min', 'tst_cbor_min.exe'),
  @('view_files (NC-P6-7)', 'tst_view_files.exe'),
  @('host_paths', 'tst_host_paths.exe'),
  @('embedder_policy (P6-C2)', 'tst_embedder_policy.exe'),
  @('qml_adapter', 'tst_qml_adapter.exe'),
  @('qt_host_trusted_dialog', 'tst_qt_host_trusted_dialog.exe'),
  @('logos_view', 'tst_logos_view.exe'),
  @('form_b_registry', 'tst_form_b_registry.exe'),
  @('form_b_trusted_dialog (NC-P6-8)', 'tst_form_b_trusted_dialog.exe'),
  @('form_a_files (P6-C4)', 'tst_form_a_files.exe'),
  @('file_dialogs', 'tst_file_dialogs.exe'),
  @('form_b_embedder', 'tst_form_b_embedder.exe')
)

foreach ($t in $tests) {
  $rc = RunTest $t[0] (Join-Path $bin $t[1])
  if ($rc -ne 0) { $fail++ }
}

# Live Core E2E (present when built with Windows `lcn_member.dll` + `liblogos_runtime.dll`).
$coreE2e = Join-Path $bin 'tst_qt_host_shared_core_e2e.exe'
if (Test-Path $coreE2e) {
  $rc = RunTest 'qt_host_shared_core_e2e' $coreE2e @(
    (Join-Path $bin 'lcn-qt-host.exe'),
    (Join-Path $root 'libexec\lcn-qt-host\lcn_qml_adapter.dll'),
    (Join-Path $bin 'logos-module-host.exe'),
    (Join-Path $root 'libexec\lcn-qt-host\libmock_embedder.dll'),
    (Join-Path $root 'libexec\lcn-qt-host\libevil_unlisted.dll'),
    (Join-Path $root 'schema\qt_view_config.cddl')
  )
  if ($rc -ne 0) { $fail++ }
} else {
  Say "[qt_host_shared_core_e2e] skipped (binary not present in bundle)"
}

Say "Form B Windows suite finished $((Get-Date).ToString('o')): $fail failures"
exit $fail
