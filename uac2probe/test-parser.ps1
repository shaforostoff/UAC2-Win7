# Parses every descriptor dump in testdata\ with uac2probe and compares the
# report with the expected one next to it (same name, .txt).
#   powershell -ExecutionPolicy Bypass -File uac2probe\test-parser.ps1 [-Update]
# -Update rewrites the expected files from the current output.
param([switch]$Update)

$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'uac2probe\Release\bin\uac2probe.exe'
if (-not (Test-Path $exe)) { Write-Error "build uac2probe (Release|Win32) first: $exe"; exit 2 }

$failed = 0
$dumps = @(Get-ChildItem (Join-Path $root 'testdata') -Filter *.bin)
foreach ($dump in $dumps) {
    $expectedPath = [IO.Path]::ChangeExtension($dump.FullName, '.txt')
    $actual = @(& $exe file $dump.FullName)
    if ($LASTEXITCODE -ne 0) { Write-Host "FAIL $($dump.Name): uac2probe exit $LASTEXITCODE"; $failed++; continue }
    if ($Update) {
        $actual | Set-Content -Encoding ascii $expectedPath
        Write-Host "updated $([IO.Path]::GetFileName($expectedPath))"
        continue
    }
    if (-not (Test-Path $expectedPath)) { Write-Host "FAIL $($dump.Name): no expected output"; $failed++; continue }
    $expected = @(Get-Content $expectedPath)
    $diff = Compare-Object $expected $actual -SyncWindow 0
    if ($diff) {
        Write-Host "FAIL $($dump.Name)"
        $diff | ForEach-Object { Write-Host ("  {0} {1}" -f $(if ($_.SideIndicator -eq '=>') { 'got     ' } else { 'expected' }), $_.InputObject) }
        $failed++
    } else {
        Write-Host "ok   $($dump.Name)"
    }
}
if (-not $dumps.Count) { Write-Host 'no dumps in testdata'; exit 2 }
exit [int]($failed -ne 0)
