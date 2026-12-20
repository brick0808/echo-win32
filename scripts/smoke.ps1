param([string]$ExeDir = (Join-Path $PSScriptRoot '..\dist\echo-win32-1.2.1-win-x64'))
$ErrorActionPreference = 'Stop'
$dir = (Resolve-Path $ExeDir).Path
$data = Join-Path $env:TEMP ('echo-win32-packaged-smoke-' + [guid]::NewGuid().ToString('N'))
$env:ECHO_CONFIG_DIR = $data
$verFile = Join-Path $env:TEMP ('echo-win32-ver-' + [guid]::NewGuid().ToString('N') + '.txt'); $vp = Start-Process -FilePath (Join-Path $dir 'echo-win32.exe') -ArgumentList '--version' -Wait -PassThru -NoNewWindow -RedirectStandardOutput $verFile; $vt = (Get-Content $verFile -Raw).Trim(); if ($vp.ExitCode -ne 0 -or $vt -ne 'echo-win32 1.2.1') { throw "version failed: exit=$($vp.ExitCode) out=$vt" }; Write-Host "version: $vt"
& (Join-Path $dir 'echo-win32-cli.exe') doctor; if ($LASTEXITCODE -ne 0) { throw 'doctor failed' }
if (Test-Path $data) { throw 'doctor unexpectedly created data dir' }
& (Join-Path $dir 'echo-win32-cli.exe') history; if ($LASTEXITCODE -ne 0) { throw 'history failed' }
& (Join-Path $dir 'echo-win32-cli.exe') help | Out-Null; if ($LASTEXITCODE -ne 0) { throw 'help failed' }
Remove-Item Env:ECHO_CONFIG_DIR -ErrorAction SilentlyContinue
Write-Host 'packaged smoke OK'