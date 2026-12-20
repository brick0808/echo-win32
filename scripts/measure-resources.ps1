param(
  [string]$Exe = (Join-Path $PSScriptRoot '..\build\Release\echo-win32.exe'),
  [string]$OutJson = '',
  [int]$WarmupMs = 3500
)
$ErrorActionPreference = 'Stop'
if ((Get-Process echo-win32 -ErrorAction SilentlyContinue) -and -not $env:ECHO_APP_MUTEX) { throw 'echo-win32 is already running; exit it before measuring (single-instance mutex), or preset ECHO_APP_MUTEX to isolate.' }
$exePath = (Resolve-Path $Exe).Path
$data = Join-Path $env:TEMP ('echo-win32-measure-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $data | Out-Null
$cfg = @{
  asr = @{ provider='dashscope-realtime'; endpoint='wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3-asr-flash-realtime'; model='qwen3-asr-flash-realtime'; apiKey=''; apiKeyEnv='DASHSCOPE_API_KEY'; vadThreshold=0.2; vadSilenceMs=800 }
  llm = @{ enabled=$true; baseUrl='https://ollama.com/v1'; model='deepseek-v4.1-flash'; apiKey=''; apiKeyEnv='OLLAMA_API_KEY'; disableThinking=$true; reasoningEffort='none'; temperature=0.1; timeoutSeconds=120; minCharsToPolish=4; chunkPolishThresholdChars=1800; chunkTargetChars=850; maxConcurrentChunks=3; sendActiveWindowContext=$true }
  hotkey = @{ key='e'; modifiers=@('ctrl','alt') }
  translateHotkey = @{ key='e'; modifiers=@('ctrl','alt','shift') }
  historyLimit=1000; keepAudioRecordings=1000; pasteRestoreDelayMs=300; clipboardRestoreMode='strict'; fallbackToRawOnPolishError=$true; interactionSounds=$false; muteBackgroundAudio=$false
}
($cfg | ConvertTo-Json -Depth 6) | Set-Content -Path (Join-Path $data 'config.json') -Encoding UTF8
$env:ECHO_CONFIG_DIR = $data; $env:ECHO_APP_AUDIO = 'synthetic'; $env:ECHO_APP_COPY_ONLY = '1'; $env:ECHO_APP_STDIN = '1'; $env:ECHO_APP_QUIT_AFTER_SECS = '30'; $env:ECHO_APP_MUTEX = 'Local\EchoWin32-measure-' + [guid]::NewGuid().ToString('N')
function Sample([string]$name, [System.Diagnostics.Process]$p) {
  $gpu = $null
  try { $gpu = (Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUProcessMemory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match ('pid_' + $p.Id + '_') } | Select-Object -First 1) } catch {}
  [pscustomobject]@{
    phase = $name; workingSetMB = [math]::Round($p.WorkingSet64 / 1MB, 2); privateMB = [math]::Round($p.PrivateMemorySize64 / 1MB, 2); threads = $p.Threads.Count; handles = $p.HandleCount
    gpuSharedMB = if ($gpu) { [math]::Round($gpu.SharedUsage / 1MB, 2) } else { 0 }; gpuDedicatedMB = if ($gpu) { [math]::Round($gpu.DedicatedUsage / 1MB, 2) } else { 0 }; gpuCounterPresent = [bool]$gpu
  }
}
$coldStart = [System.Diagnostics.Stopwatch]::StartNew()
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $exePath
$psi.UseShellExecute = $false
$psi.RedirectStandardInput = $true
$psi.CreateNoWindow = $true
$p = [System.Diagnostics.Process]::Start($psi)
$coldMs = $null; for ($i = 0; $i -lt 100; $i++) { $lf = Get-ChildItem (Join-Path $data 'logs') -Filter *.log -ErrorAction SilentlyContinue | Select-Object -First 1; if ($lf -and (Select-String -Path $lf.FullName -Pattern 'app\.ready' -Quiet)) { $coldMs = $coldStart.ElapsedMilliseconds; break }; Start-Sleep -Milliseconds 25 }
$remain = $WarmupMs - $coldStart.ElapsedMilliseconds; if ($remain -gt 0) { Start-Sleep -Milliseconds $remain }
$samples = [System.Collections.ArrayList]::new()
[void]$samples.Add((Sample 'startup_hidden' (Get-Process -Id $p.Id)))
$p.StandardInput.WriteLine('start'); $p.StandardInput.Flush(); Start-Sleep -Milliseconds 2500
[void]$samples.Add((Sample 'recording' (Get-Process -Id $p.Id)))
$p.StandardInput.WriteLine('stop'); $p.StandardInput.Flush(); Start-Sleep -Milliseconds 1200
[void]$samples.Add((Sample 'after_stop_toast' (Get-Process -Id $p.Id)))
Start-Sleep -Milliseconds 3500
[void]$samples.Add((Sample 'after_hide_idle' (Get-Process -Id $p.Id)))
Start-Sleep -Milliseconds 12000
[void]$samples.Add((Sample 'after_hide_idle_15s' (Get-Process -Id $p.Id)))
$p.StandardInput.WriteLine('quit'); $p.StandardInput.Flush(); $p.WaitForExit(15000) | Out-Null; Start-Sleep -Milliseconds 400
# after_quit is intentionally not sampled (process no longer exists)

# GPU process counters: verify no hardware-accelerated GPU device exists for the process.
$gpuRows = Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUProcessMemory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match ('pid_' + $p.Id + '_') }
$log = Get-ChildItem (Join-Path $data 'logs') -Filter *.log -ErrorAction SilentlyContinue | Select-Object -First 1
$readyLine = if ($log) { Select-String -Path $log.FullName -Pattern 'app\.ready' | Select-Object -First 1 } else { $null }
$readyAt = if ($readyLine) { $log.LastWriteTime } else { $null }
$result = [pscustomobject]@{
  exe = $exePath; exeBytes = (Get-Item $exePath).Length; exeMiB = [math]::Round((Get-Item $exePath).Length / 1MB, 2); samples = $samples; gpuProcessCounterRows = @($gpuRows).Count; dataDir = $data; timestamp = (Get-Date).ToString('o'); coldStartToReadyPollMs = $coldMs; exitCode = $p.ExitCode
}
$json = $result | ConvertTo-Json -Depth 6
if ($OutJson) { $json | Set-Content -Path $OutJson -Encoding UTF8 }
Write-Output $json
Remove-Item Env:ECHO_CONFIG_DIR, Env:ECHO_APP_AUDIO, Env:ECHO_APP_COPY_ONLY, Env:ECHO_APP_STDIN, Env:ECHO_APP_QUIT_AFTER_SECS, Env:ECHO_APP_MUTEX -ErrorAction SilentlyContinue