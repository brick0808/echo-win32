param([ValidateSet('Debug','Release')][string]$Config = 'Release', [switch]$Test, [switch]$NoConfigure)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath } else { 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools' }
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path $cmake)) { throw "CMake not found under Visual Studio Build Tools: $cmake" }
$buildDir = Join-Path $root 'build'
if (-not $NoConfigure) { & $cmake -S $root -B $buildDir -G 'Visual Studio 17 2022' -A x64; if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE } }
& $cmake --build $buildDir --config $Config; if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if ($Test) { & (Join-Path $root ('build\' + $Config + '\echo_win32_tests.exe')); if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE } }
Write-Host "Built echo-win32 ($Config): $buildDir\$Config\echo-win32.exe"
