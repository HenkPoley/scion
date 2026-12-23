# Builds the installer from a release's windows zip and checks it: silent install, `scion doctor`, PATH, uninstall.
#   packaging\windows\build.ps1 -Zip scion-0.5.4-windows-x64.zip -Version 0.5.4 [-Doctor]
param([Parameter(Mandatory)][string]$Zip, [Parameter(Mandatory)][string]$Version, [switch]$Doctor)
$ErrorActionPreference = 'Stop'
$out = Join-Path $PWD 'out'; New-Item -ItemType Directory -Force $out | Out-Null
Expand-Archive -Force $Zip (Join-Path $out 'x')
$src = (Get-ChildItem (Join-Path $out 'x') -Directory | Select-Object -First 1).FullName
$iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) { choco install innosetup -y --no-progress; if ($LASTEXITCODE) { throw 'choco install innosetup failed' } }
& $iscc "/DVersion=$Version" "/DSrc=$src" "/O$out" (Join-Path $PSScriptRoot 'scion.iss')
if ($LASTEXITCODE) { throw "ISCC failed ($LASTEXITCODE)" }
$setup = Join-Path $out "scion-$Version-windows-x64-setup.exe"
if (-not (Test-Path $setup)) { throw "$setup was not built" }

# install into a folder with non-ASCII characters, silently, for the current user, with the PATH task
$dir = Join-Path $env:TEMP ("Sc" + [char]0xEF + "on " + [char]0x65E5 + [char]0x672C)
$p = Start-Process $setup -ArgumentList "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER /TASKS=addtopath,contextmenu /DIR=`"$dir`"" -Wait -PassThru
if ($p.ExitCode) { throw "setup exited with $($p.ExitCode)" }
foreach ($f in 'scion.exe', 'scionw.exe', 'lib\libSystem.B.dylib', 'unins000.exe') { if (-not (Test-Path (Join-Path $dir $f))) { throw "$f is missing after install" } }
$userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
if (($userPath -split ';') -notcontains $dir) { throw 'the install folder is not in the user PATH' }
if (-not (Test-Path 'HKCU:\Software\Classes\Directory\shell\ScionRun\command')) { throw 'no right-click entry for .app folders' }
if (-not (Get-ChildItem "$env:APPDATA\Microsoft\Windows\Start Menu\Programs" -Filter 'Scion.lnk' -ErrorAction SilentlyContinue)) { throw 'no Start menu shortcut' }
# the program runs from that folder: it refuses a file that does not exist with exit code 70 (and -Doctor: `scion doctor`
# passes, for a zip that has it; releases before 0.4.2 do not)
& (Join-Path $dir 'scion.exe') (Join-Path $dir 'nothing.app') 2>$null
if ($LASTEXITCODE -ne 70) { throw "scion.exe on a missing file exited with $LASTEXITCODE, not 70" }
if ($Doctor) { & (Join-Path $dir 'scion.exe') doctor; if ($LASTEXITCODE) { throw "scion doctor failed ($LASTEXITCODE)" } }

# uninstall: the folder goes (the uninstaller finishes in a copy of itself) and so does the PATH entry
$p = Start-Process (Join-Path $dir 'unins000.exe') -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -Wait -PassThru
if ($p.ExitCode) { throw "uninstaller exited with $($p.ExitCode)" }
for ($i = 0; $i -lt 60 -and (Test-Path (Join-Path $dir 'scion.exe')); $i++) { Start-Sleep 1 }
if (Test-Path (Join-Path $dir 'scion.exe')) { throw 'scion.exe is still there after uninstall' }
if (Test-Path 'HKCU:\Software\Classes\Directory\shell\ScionRun') { throw 'the right-click entry is still there after uninstall' }
if (([Environment]::GetEnvironmentVariable('Path', 'User') -split ';') -contains $dir) { throw 'the PATH entry is still there after uninstall' }
Write-Host "installer OK: $setup"
exit 0   # $LASTEXITCODE still holds the 70 of the missing-file check
