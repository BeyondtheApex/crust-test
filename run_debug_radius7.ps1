# debug_radius7: native-live GPU N times, check self-consistency
param([int]$count = 100)

$case = "native/tests/gpu_validation/cases/debug_radius7.json"
$dll  = "run/native/crust_native.dll"
$outBase = "native/tests/gpu_validation/out"

$candidates = @("run/native/gpu_validation.exe", "native/build/bin/gpu_validation.exe",
    "native/build/tests/gpu_validation/Release/gpu_validation.exe",
    "native/build/tests/gpu_validation/RelWithDebInfo/gpu_validation.exe")
$exe = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $exe)
{ Write-Error "exe not found"; exit 1 
}

Write-Host "=== debug_radius7: $count runs ===" -ForegroundColor Cyan
Write-Host "exe: $exe"

$hashes = @{}
$pass = 0; $fail = 0

for ($i = 1; $i -le $count; $i++)
{
    $outFile = "$outBase/run_$i.artifact.json"
    $null = & $exe --case $case --producer native-live --native-lib $dll --out-dir $outBase 2>&1
    $actualOut = "$outBase/debug_radius7.artifact.json"
    if (Test-Path $actualOut)
    {
        Move-Item -Force $actualOut $outFile
        $hash = (Get-FileHash -Algorithm SHA256 $outFile).Hash
        $hashes[$hash]++
        Write-Host "[$i] $hash"
        $pass++
    } else
    {
        Write-Host "[$i] FAIL - no artifact" -ForegroundColor Red
        $fail++
    }
}

Write-Host "`n=== Summary ===" -ForegroundColor Cyan
Write-Host "Runs: $pass / $count  Fail: $fail"
Write-Host "Unique hashes: $($hashes.Count)"

if ($hashes.Count -eq 1)
{
    Write-Host "ALL IDENTICAL - 100% deterministic" -ForegroundColor Green
} else
{
    $total = ($hashes.Values | Measure-Object -Sum).Sum
    $hashes.GetEnumerator() | Sort-Object Value -Descending | ForEach-Object {
        $pct = [math]::Round($_.Value / $total * 100, 1)
        Write-Host "  $($_.Value)x ($pct%)  $($_.Key)" -ForegroundColor Yellow
    }
}
