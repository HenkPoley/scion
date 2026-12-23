# Runs Scion's regression tests (tests/cases.txt) on Windows, from out\tests (built on Linux by tests/build.sh).
# Usage:  powershell -ExecutionPolicy Bypass -File tests\run.ps1 [filter]
# Environment:
#   SCION              Path to scion.exe (default: bin\scion.exe)
#   SCION_SKIP         Regular expression of test names to skip (e.g. 'Metal|MSL')
#   SCION_TEST_TIMEOUT Per-test timeout in seconds (default: 180)
#   SCION_CASES        Path to cases file (default: tests\cases.txt)
#   SCION_TESTS_DIR    Working directory with built test binaries (default: out\tests)
#   SCION_FAIL_LOG_DIR Directory where full logs of failed tests are saved (default: <SCION_TESTS_DIR>\failed-logs)
param([string]$Filter = '')
$root = Split-Path -Parent $PSScriptRoot
$scion = if ($env:SCION) { $env:SCION } else { Join-Path $root 'bin\scion.exe' }
$casesFile = if ($env:SCION_CASES) { $env:SCION_CASES } else { Join-Path $root 'tests\cases.txt' }
$tests = if ($env:SCION_TESTS_DIR) { $env:SCION_TESTS_DIR } else { Join-Path $root 'out\tests' }
$failLogDir = if ($env:SCION_FAIL_LOG_DIR) { $env:SCION_FAIL_LOG_DIR } else { Join-Path $tests 'failed-logs' }
$timeoutSec = 180
if ($env:SCION_TEST_TIMEOUT -and [int]::TryParse($env:SCION_TEST_TIMEOUT, [ref]$timeoutSec) -and $timeoutSec -lt 1) { $timeoutSec = 180 }

if (-not (Test-Path $tests)) { Write-Host "$tests is missing: build the tests first (tests/build.sh)"; exit 1 }
Set-Location $tests
[Console]::OutputEncoding = [Text.Encoding]::UTF8   # scion writes UTF-8
if (Test-Path $failLogDir) { Remove-Item -Recurse -Force $failLogDir }
New-Item -ItemType Directory -Force -Path $failLogDir | Out-Null

$pass = 0; $fail = 0; $skip = 0; $caseIndex = 0

function Save-FailLog([int]$idx, [string]$name, [string]$reason, [int]$rc, [int]$expectedExit, [double]$dt, [string]$cmd, [string]$output) {
    $safe = ($name -replace '[^A-Za-z0-9._-]+', '_').Trim('_')
    $logPath = Join-Path $failLogDir ('{0:D3}-{1}.log' -f $idx, $safe)
    $header = @(
        '=== TEST FAILURE ==='
        "name:          $name"
        "reason:        $reason"
        "exit_code:     $rc"
        "expected_exit: $expectedExit"
        "elapsed_s:     $dt"
        "command:       $cmd"
        '=== FULL OUTPUT ==='
        $output
    ) -join "`n"
    [System.IO.File]::WriteAllText($logPath, $header, [System.Text.Encoding]::UTF8)
    return $logPath
}

function Quote-Arg([string]$a) {
    if ($a -match '[\s"]') { return '"' + ($a -replace '"', '\"') + '"' }
    return $a
}

function Run-Case([string]$name, [string]$want, [int]$expectedExit, [string]$envs, [string]$argline) {
    $script:caseIndex++
    $idx = $script:caseIndex
    if ($env:SCION_SKIP -and $name -match $env:SCION_SKIP) { $script:skip++; return }
    $argv = @([regex]::Matches($argline, '"[^"]*"|\S+') | ForEach-Object { $_.Value.Trim('"') })
    foreach ($a in $argv) { if ($a -like 'apps/*' -and -not (Test-Path $a)) { $script:skip++; return } }
    $p = $argv[0]
    if ($p -notin 'install', 'uninstall', 'doctor', 'library', 'version', 'report') {
        if ($p -like '*.app') { if (-not (Test-Path "$p/Contents/MacOS")) { $script:skip++; return } }
        elseif (-not (Test-Path $p)) { $script:skip++; return }
    }

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $scion
    $psi.Arguments = ($argv | ForEach-Object { Quote-Arg $_ }) -join ' '
    $psi.WorkingDirectory = (Get-Location).Path
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8

    if ($envs -ne '-') {
        foreach ($v in ($envs -split ' ')) {
            if (-not $v) { continue }
            $k, $x = $v -split '=', 2
            $psi.EnvironmentVariables[$k] = $x
        }
    }

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    [void]$proc.Start()
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    $exited = $proc.WaitForExit($timeoutSec * 1000)
    $timedOut = -not $exited
    if ($timedOut) {
        try { $proc.Kill($true) } catch { try { $proc.Kill() } catch {} }
        try { $proc.WaitForExit(5000) | Out-Null } catch {}
    }
    $sw.Stop()
    $dt = [math]::Round($sw.Elapsed.TotalSeconds, 1)
    $stdout = try { if ($outTask.Wait(2000)) { $outTask.Result } else { '' } } catch { '' }
    $stderr = try { if ($errTask.Wait(2000)) { $errTask.Result } else { '' } } catch { '' }
    $out = $stdout + $stderr
    $rc = if ($timedOut) { 124 } else { $proc.ExitCode }
    $proc.Dispose()
    $cmdLine = "$scion $($psi.Arguments)"

    if ($timedOut) {
        $logPath = Save-FailLog $idx $name "TIMEOUT after ${dt}s (limit ${timeoutSec}s)" $rc $expectedExit $dt $cmdLine $out
        Write-Host "FAIL $name (TIMEOUT after ${dt}s, log: $logPath)" -ForegroundColor Red
        ($out.TrimEnd() -split "`n" | Select-Object -Last 5) | ForEach-Object { Write-Host "     $_" }
        $script:fail++
    } elseif ($rc -eq 77 -and $expectedExit -ne 77) {   # the test itself said that it cannot run here
        Write-Host "SKIP $name ($(($out.TrimEnd() -split "`n")[-1].Trim()))" -ForegroundColor Yellow
        $script:skip++
    } elseif ($rc -ne $expectedExit) {
        $logPath = Save-FailLog $idx $name "unexpected exit code $rc (expected $expectedExit)" $rc $expectedExit $dt $cmdLine $out
        Write-Host "FAIL $name (exit $rc, expected $expectedExit, ${dt}s, log: $logPath)" -ForegroundColor Red
        # a crash: the first lines say what happened (a Go "fatal error", a signal), the last where it ended
        $lines = $out.TrimEnd() -split "`n"
        if ($lines.Count -gt 30) { $lines = @($lines | Select-Object -First 20) + @('     ...') + @($lines | Select-Object -Last 10) }
        $lines | ForEach-Object { Write-Host "     $_" }
        $script:fail++
    } elseif ($out.Contains($want)) {
        Write-Host "OK   $name (${dt}s)" -ForegroundColor Green
        $script:pass++
    } else {
        $logPath = Save-FailLog $idx $name "expected output substring not found: $want" $rc $expectedExit $dt $cmdLine $out
        Write-Host "FAIL $name (output mismatch, exit $rc, ${dt}s, log: $logPath)" -ForegroundColor Red
        ($out.TrimEnd() -split "`n" | Select-Object -Last 5) | ForEach-Object { Write-Host "     $_" }
        $script:fail++
    }
}

# a non-ASCII folder that is also %LOCALAPPDATA% (a user name with accents); built from code points, as Windows PowerShell
# 5.1 reads a script without a BOM as ANSI
$u = "$([char]0xFC)n$([char]0xEF)-$([char]0x65E5)$([char]0x672C)"
New-Item -ItemType Directory -Force -Path "$u\appdata" | Out-Null
Copy-Item hello_x86_64, hello_arm64 $u -ErrorAction SilentlyContinue
Set-Content -Path not-a-program.dmg -Value 'not a program'   # what scion says about a file it cannot run

foreach ($line in Get-Content -Encoding UTF8 $casesFile) {
    if ($line -match '^\s*(#|$)') { continue }
    $parts = $line -split '\|', 5 | ForEach-Object { $_.Trim() }
    if ($parts.Count -lt 5) {
        Write-Host "FAIL invalid cases.txt line: $line" -ForegroundColor Red
        $fail++
        continue
    }
    $name, $want, $expStr, $envs, $argline = $parts
    $expExit = 0
    if (-not [int]::TryParse($expStr, [ref]$expExit)) {
        Write-Host "FAIL $name (invalid expected exit code '$expStr')" -ForegroundColor Red
        $fail++
        continue
    }
    if ($Filter -and -not $name.Contains($Filter)) { continue }
    if ("$name$envs$argline".Contains('{arch}')) {
        foreach ($a in 'x86_64', 'arm64') {
            Run-Case $name.Replace('{arch}', $a) $want $expExit $envs.Replace('{arch}', $a) $argline.Replace('{arch}', $a)
        }
    } else {
        Run-Case $name $want $expExit $envs $argline
    }
}
Write-Host "passed: $pass, failed: $fail, skipped: $skip"
exit $fail
