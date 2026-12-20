import json, os, subprocess, sys, tempfile, time, pathlib, socket, urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = pathlib.Path(os.environ.get('ECHO_WIN32_EXE', ROOT / 'build' / 'Release' / 'echo-win32.exe'))
tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-e2e-'))
ports = tmp / 'ports.json'
fake = subprocess.Popen([sys.executable, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
line = fake.stdout.readline().strip()
print('fake:', line)
p = json.loads(ports.read_text(encoding='utf-8'))
data = tmp / 'data'; data.mkdir()
cfg = {
  'asr': {'provider':'dashscope-realtime','endpoint':f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime','model':'qwen3-asr-flash-realtime','apiKey':'test-asr-key','apiKeyEnv':'DASHSCOPE_API_KEY','vadThreshold':0.2,'vadSilenceMs':800},
  'llm': {'enabled':True,'baseUrl':f'http://127.0.0.1:{p["llm"]}/v1','model':'test-model','headers':{'User-Agent':'echo-win/{version}','x-opencode-session':'{sessionId}'},'apiKey':'test-llm-key','apiKeyEnv':'OLLAMA_API_KEY','disableThinking':True,'reasoningEffort':'none','temperature':0.1,'timeoutSeconds':20,'minCharsToPolish':4,'chunkPolishThresholdChars':1800,'chunkTargetChars':850,'maxConcurrentChunks':3,'sendActiveWindowContext':True},
  'hotkey': {'key':'e','modifiers':['ctrl','alt']}, 'translateHotkey': {'key':'e','modifiers':['ctrl','alt','shift']},
  'historyLimit':1000,'keepAudioRecordings':1000,'pasteRestoreDelayMs':300,'clipboardRestoreMode':'strict','fallbackToRawOnPolishError':True,'interactionSounds':False,'muteBackgroundAudio':False
}
(data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding='utf-8')
env = os.environ.copy(); env.update({'ECHO_CONFIG_DIR': str(data), 'ECHO_APP_AUDIO':'synthetic', 'ECHO_APP_COPY_ONLY':'1', 'ECHO_APP_STDIN':'1', 'ECHO_APP_QUIT_AFTER_SECS':'30', 'ECHO_APP_MUTEX': f'Local\\EchoWin32-test-{os.getpid()}'})
app = subprocess.Popen([str(EXE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
time.sleep(1.2)
print('send start'); app.stdin.write('start\n'); app.stdin.flush()
time.sleep(2.0)
print('send stop'); app.stdin.write('stop\n'); app.stdin.flush()
time.sleep(4.0)
print('send quit'); app.stdin.write('quit\n'); app.stdin.flush()
try:
    out, err = app.communicate(timeout=10)
except subprocess.TimeoutExpired:
    app.kill(); out, err = app.communicate(); print('TIMEOUT KILLED')
print('exit', app.returncode, 'stdout', out, 'stderr', err[:1000])
fake.terminate()
for f in sorted(data.rglob('*')):
    if f.is_file(): print('FILE', f.relative_to(data), f.stat().st_size)
for lf in sorted((data / 'logs').glob('*.log')):
    print('--- LOG', lf.name); print(lf.read_text(encoding='utf-8', errors='replace'))
hist = data / 'history' / 'entries.jsonl'
if hist.exists(): print('--- HISTORY'); print(hist.read_text(encoding='utf-8', errors='replace'))
print('DATA', data)
