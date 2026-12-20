param([switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $SkipBuild) { & (Join-Path $PSScriptRoot 'build.ps1') -Config Release; if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE } }
$rel = Join-Path $root 'build\Release'
$stageName = 'echo-win32-1.2.1-win-x64'
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist $stageName
$stageLocked = $false
$distStage = $stage
if (Test-Path $stage) {
  $locked = $false
  $exeFull = Join-Path $stage 'echo-win32.exe'
  if (Test-Path $exeFull) { try { $fs = [System.IO.File]::Open($exeFull, 'Open', 'ReadWrite', 'None'); $fs.Close() } catch { $locked = $true } }
  if ($locked) {
    # 先探测占用，绝不对运行中的分发目录做递归删除（避免留下半删目录）
    $stageLocked = $true
    $stage = Join-Path $env:TEMP ('echo-win32-stage-' + [guid]::NewGuid().ToString('N'))
    Write-Warning "分发目录被占用（有正在运行的 echo-win32.exe），改用临时目录打包并回写: $stage"
  } else {
    try { Remove-Item -Recurse -Force $stage -ErrorAction Stop }
    catch { $stageLocked = $true; $stage = Join-Path $env:TEMP ('echo-win32-stage-' + [guid]::NewGuid().ToString('N')); Write-Warning "分发目录无法清空，改用临时目录打包: $stage" }
  }
}
New-Item -ItemType Directory -Force -Path $stage, (Join-Path $stage 'docs\evidence'), (Join-Path $stage 'licenses') | Out-Null
Copy-Item (Join-Path $rel 'echo-win32.exe') $stage; Copy-Item (Join-Path $rel 'echo-win32-cli.exe') $stage
foreach ($f in 'README.md','LICENSE','THIRD_PARTY_NOTICES.md','config.example.json') { Copy-Item (Join-Path $root $f) $stage }
Copy-Item (Join-Path $root 'docs\*.md') (Join-Path $stage 'docs')
Copy-Item (Join-Path $root 'third_party\yyjson\LICENSE') (Join-Path $stage 'licenses\yyjson-LICENSE.txt')
Copy-Item (Join-Path $root 'third_party\utf8proc\LICENSE.md') (Join-Path $stage 'licenses\utf8proc-LICENSE.md')
Copy-Item (Join-Path $root 'third_party\doctest\LICENSE.txt') (Join-Path $stage 'licenses\doctest-LICENSE.txt') -ErrorAction SilentlyContinue
Copy-Item (Join-Path $root 'docs\evidence\resource-measurement.json') (Join-Path $stage 'docs\evidence') -ErrorAction SilentlyContinue
# SHA256SUMS for files inside the package
$lines = Get-ChildItem $stage -Recurse -File | Where-Object { $_.Name -ne 'SHA256SUMS.txt' } | Sort-Object FullName | ForEach-Object { $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(); $relp = $_.FullName.Substring($stage.Length + 1).Replace('\','/'); "$h  $relp" }
$lines | Set-Content -Path (Join-Path $stage 'SHA256SUMS.txt') -Encoding ASCII
$zip = Join-Path $dist ($stageName + '.zip')
if (Test-Path $zip) { try { Remove-Item -Force $zip -ErrorAction Stop } catch { $zip = Join-Path $env:TEMP ($stageName + '-' + (Get-Date -Format 'HHmmss') + '.zip'); Write-Warning "zip 被占用，改写到 $zip" } }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
$zh = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
"$zh  $stageName.zip" | Set-Content -Path ($zip + '.sha256') -Encoding ASCII
Write-Host "Packaged: $zip ($((Get-Item $zip).Length) bytes) sha256=$zh"
if ($stageLocked) {
  # 回写分发目录（跳过正在运行的 echo-win32.exe），避免目录停留在半删状态
  try {
    New-Item -ItemType Directory -Force -Path $distStage | Out-Null
    Get-ChildItem $stage -Recurse -File | Where-Object { -not ($_.DirectoryName -eq $stage -and $_.Name -eq 'echo-win32.exe') } | ForEach-Object {
      $dst = Join-Path $distStage $_.FullName.Substring($stage.Length + 1)
      New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
      Copy-Item $_.FullName $dst -Force
    }
    Write-Warning "已将新包内容回写入分发目录（保留正在运行的 echo-win32.exe）: $distStage"
  } catch { Write-Warning "回写分发目录失败: $_" }
  try { Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue } catch {}
}
