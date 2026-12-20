#!/usr/bin/env python3
"""echo-win32-cli polish/replay 对本地假服务的验证（默认隔离，不污染真实历史）。"""
import json, os, pathlib, struct, subprocess, sys, tempfile
ROOT = pathlib.Path(__file__).resolve().parent.parent
CLI = ROOT / 'build' / 'Release' / 'echo-win32-cli.exe'
PY = sys.executable
RESULTS = []
def check(name, cond, detail=''):
    RESULTS.append(bool(cond)); print(('PASS ' if cond else 'FAIL ') + name + ((' :: ' + detail) if detail and not cond else ''))
def make_wav(path, seconds=1.0):
    data = b'\x00\x00' * int(16000 * seconds)
    h = b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' + struct.pack('<IHHIIHH', 16, 1, 1, 16000, 32000, 2, 16) + b'data' + struct.pack('<I', len(data))
    path.write_bytes(h + data)
def main():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-cli-')); ports = tmp / 'ports.json'
    fake = subprocess.Popen([PY, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    fake.stdout.readline(); p = json.loads(ports.read_text(encoding='utf-8'))
    data = tmp / 'data'; data.mkdir(); wav = tmp / 'one.wav'; make_wav(wav)
    cfg = {'asr': {'endpoint': f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime', 'apiKey': 'test-asr', 'apiKeyEnv': 'DASHSCOPE_API_KEY'}, 'llm': {'enabled': True, 'baseUrl': f'http://127.0.0.1:{p["llm"]}/v1', 'model': 'm', 'apiKey': 'test-llm', 'apiKeyEnv': 'OLLAMA_API_KEY', 'timeoutSeconds': 20}}
    (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False), encoding='utf-8')
    env = os.environ.copy(); env['ECHO_CONFIG_DIR'] = str(data)
    def run(*args):
        r = subprocess.run([str(CLI), *args], capture_output=True, text=True, encoding='utf-8', errors='replace', env=env, timeout=40)
        return r
    r = run('polish', '嗯就是明天下午三点开会')
    check('polish: exit 0 + stdout is result only', r.returncode == 0 and r.stdout.strip() == '今天天气不错，我们去公园散步吧。', f'rc={r.returncode} out={r.stdout!r} err={r.stderr[:200]!r}')
    check('polish: no history created', not (data / 'history' / 'entries.jsonl').exists())
    r = run('polish', '--translate', '你好')
    check('polish --translate: english output', r.returncode == 0 and r.stdout.strip() == "Nice weather today. Let's go for a walk in the park.", f'rc={r.returncode} out={r.stdout!r}')
    r = run('replay', '--fast', '--no-polish', str(wav))
    check('replay --no-polish: raw transcript', r.returncode == 0 and r.stdout.strip() == '今天天气不错我们去公园散步吧', f'rc={r.returncode} out={r.stdout!r} err={r.stderr[:200]!r}')
    before = sorted(x.name for x in (data / 'history').glob('*')) if (data / 'history').exists() else []
    r = run('replay', '--fast', '--save-history', str(wav))
    hist = [json.loads(x) for x in (data / 'history' / 'entries.jsonl').read_text(encoding='utf-8').splitlines() if x.strip()] if (data / 'history' / 'entries.jsonl').exists() else []
    check('replay --save-history: wrote history + pending wav', r.returncode == 0 and len(hist) == 1 and hist[0].get('status') == 'completed' and (data / 'recordings' / 'pending').glob('*.wav') is not None and len(list((data / 'recordings' / 'pending').glob('*.wav'))) == 1, f'rc={r.returncode} hist={len(hist)} err={r.stderr[:200]!r}')
    before_hist = (data / 'history' / 'entries.jsonl').stat().st_mtime_ns
    r = run('replay', '--fast', '--translate', '--no-history', str(wav))
    after_hist = (data / 'history' / 'entries.jsonl').stat().st_mtime_ns
    check('replay default isolation: history untouched', r.returncode == 0 and before_hist == after_hist, f'rc={r.returncode} out={r.stdout[:80]!r}')
    fake.terminate()
    # failing LLM: point to closed port
    cfg['llm']['baseUrl'] = 'http://127.0.0.1:1/v1'; (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False), encoding='utf-8')
    r = run('polish', '你好世界')
    check('polish failure: exit 1, stdout empty', r.returncode == 1 and r.stdout.strip() == '' and '失败' in r.stderr, f'rc={r.returncode} out={r.stdout!r} err={r.stderr[:200]!r}')
    check('polish failure: no key leak', 'test-llm' not in r.stderr and 'test-llm' not in r.stdout)
    print(f'\nSUMMARY: {sum(RESULTS)}/{len(RESULTS)} passed'); sys.exit(0 if all(RESULTS) else 1)
if __name__ == '__main__': main()
