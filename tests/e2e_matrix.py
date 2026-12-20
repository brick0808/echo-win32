#!/usr/bin/env python3
"""echo-win32 端到端场景矩阵（本地假 ASR/LLM，不需要网络/真实 Key/真实麦克风）。"""
import json, os, pathlib, subprocess, sys, tempfile, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ROOT / 'build' / 'Release' / 'echo-win32.exe'
PY = sys.executable
RESULTS = []


def read_history(data):
    f = data / 'history' / 'entries.jsonl'
    if not f.exists():
        return []
    out = []
    for line in f.read_text(encoding='utf-8').splitlines():
        if line.strip():
            out.append(json.loads(line))
    return out


def run_case(name, *, transcript=None, response=None, translate_response=None, fail_llm=False,
             extra_cfg=None, steps=None, wait_after_stop=4.0, drop_after=None, fail_llm_call=None):
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='echo-win32-matrix-'))
    ports = tmp / 'ports.json'
    args = [PY, str(ROOT / 'tests' / 'fake_services.py'), '--ports-file', str(ports)]
    if transcript is not None: args += ['--transcript', transcript]
    if response is not None: args += ['--response', response]
    if translate_response is not None: args += ['--translate-response', translate_response]
    if fail_llm: args += ['--fail-llm']
    if drop_after: args += ['--drop-once-after-append', str(drop_after)]
    if fail_llm_call: args += ['--fail-llm-call', str(fail_llm_call)]
    fake = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    fake.stdout.readline()
    p = json.loads(ports.read_text(encoding='utf-8'))
    data = tmp / 'data'
    data.mkdir()
    cfg = {
        'asr': {'provider': 'dashscope-realtime', 'endpoint': f'ws://127.0.0.1:{p["asr"]}/api-ws/v1/realtime',
                'model': 'qwen3-asr-flash-realtime', 'apiKey': 'test-asr-key', 'apiKeyEnv': 'DASHSCOPE_API_KEY',
                'vadThreshold': 0.2, 'vadSilenceMs': 800},
        'llm': {'enabled': True, 'baseUrl': f'http://127.0.0.1:{p["llm"]}/v1', 'model': 'test-model',
                'headers': {'User-Agent': 'echo-win/{version}', 'x-opencode-session': '{sessionId}'},
                'apiKey': 'test-llm-key', 'apiKeyEnv': 'OLLAMA_API_KEY', 'disableThinking': True, 'reasoningEffort': 'none',
                'temperature': 0.1, 'timeoutSeconds': 20, 'minCharsToPolish': 4, 'chunkPolishThresholdChars': 1800,
                'chunkTargetChars': 850, 'maxConcurrentChunks': 3, 'sendActiveWindowContext': True},
        'hotkey': {'key': 'e', 'modifiers': ['ctrl', 'alt']}, 'translateHotkey': {'key': 'e', 'modifiers': ['ctrl', 'alt', 'shift']},
        'historyLimit': 1000, 'keepAudioRecordings': 1000, 'pasteRestoreDelayMs': 300, 'clipboardRestoreMode': 'strict',
        'fallbackToRawOnPolishError': True, 'interactionSounds': False, 'muteBackgroundAudio': False,
    }
    if extra_cfg:
        for k, v in extra_cfg.items():
            if isinstance(v, dict) and isinstance(cfg.get(k), dict): cfg[k].update(v)
            else: cfg[k] = v
    (data / 'config.json').write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding='utf-8')
    env = os.environ.copy()
    env.update({'ECHO_CONFIG_DIR': str(data), 'ECHO_APP_AUDIO': 'synthetic', 'ECHO_APP_COPY_ONLY': '1',
                'ECHO_APP_STDIN': '1', 'ECHO_APP_QUIT_AFTER_SECS': '40', 'ECHO_APP_MUTEX': f'Local\\EchoWin32-test-{os.getpid()}'})
    app = subprocess.Popen([str(EXE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    time.sleep(1.2)
    for cmd, delay in (steps or [('start', 2.0), ('stop', wait_after_stop)]):
        app.stdin.write(cmd + '\n'); app.stdin.flush(); time.sleep(delay)
    app.stdin.write('quit\n'); app.stdin.flush()
    try:
        app.communicate(timeout=12)
    except subprocess.TimeoutExpired:
        app.kill(); app.communicate()
    fake.terminate()
    stats = {}
    sf = pathlib.Path(str(ports) + '.stats.json')
    if sf.exists(): stats = json.loads(sf.read_text(encoding='utf-8'))
    hist = read_history(data)
    pending = list((data / 'recordings' / 'pending').glob('*.wav')) if (data / 'recordings' / 'pending').exists() else []
    return {'name': name, 'exit': app.returncode, 'hist': hist, 'stats': stats, 'pending': pending, 'data': str(data)}


def check(name, cond, detail=''):
    RESULTS.append((name, bool(cond), detail))
    print(('PASS ' if cond else 'FAIL ') + name + ((' :: ' + detail) if detail and not cond else ''))


def main():
    # 1. 中文整理
    r = run_case('polish', transcript='今天天气不错我们去公园散步吧', response='今天天气不错，我们去公园散步吧。',
                 steps=[('start', 2.0), ('stop', 4.0)])
    check('polish: exit 0', r['exit'] == 0, str(r['exit']))
    check('polish: completed', len(r['hist']) == 1 and r['hist'][0]['status'] == 'completed', str(r['hist'])[:200])
    check('polish: output', r['hist'] and r['hist'][0].get('polishedText') == '今天天气不错，我们去公园散步吧。')
    check('polish: migrated wav', r['hist'] and r['hist'][0].get('audioPath', '').startswith('recordings/') and not r['hist'][0]['audioPath'].startswith('recordings/pending/'))
    # 2. 英文直译
    r = run_case('translate', transcript='今天天气很好', response='整理', translate_response='Nice weather today.',
                 steps=[('start-en', 2.0), ('stop', 4.0)])
    check('translate: completed + mode', r['hist'] and r['hist'][0]['status'] == 'completed' and r['hist'][0].get('outputMode') == 'translate_to_english', str(r['hist'])[:200])
    check('translate: english output', r['hist'] and r['hist'][0].get('polishedText') == 'Nice weather today.', str(r['hist'])[:200])
    # 3. LLM 失败回退原文
    r = run_case('llm-fail', transcript='今天下午三点开会', fail_llm=True, steps=[('start', 2.0), ('stop', 5.0)])
    check('llm-fail: fallback text + warning', r['hist'] and r['hist'][0].get('polishedText') == '今天下午三点开会' and '润色失败' in r['hist'][0].get('asrWarning', ''), str(r['hist'])[:260])
    check('llm-fail: pending wav kept', r['hist'] and r['hist'][0].get('audioPath', '').startswith('recordings/pending/') and len(r['pending']) == 1, str(r['hist'])[:200])
    check('llm-fail: status polish_failed', r['hist'] and r['hist'][0]['status'] == 'polish_failed', str(r['hist'])[:120])
    # 4. 录音中取消
    r = run_case('cancel-recording', steps=[('start', 0.8), ('cancel', 1.2)])
    check('cancel: no history', len(r['hist']) == 0, str(r['hist'])[:120])
    check('cancel: no pending wav', len(r['pending']) == 0, str(r['pending']))
    # 5. 长稿分段并发
    long_text = ''.join(f'这是第{i}段测试句子，用来验证长稿分段并发逻辑是否按顺序合并。' for i in range(90))
    r = run_case('long-text', transcript=long_text, response='整理结果段落。', steps=[('start', 2.0), ('stop', 8.0)])
    calls = r['stats'].get('llm_calls', 0)
    joined = r['hist'][0].get('polishedText', '') if r['hist'] else ''
    check('long-text: multiple llm calls', calls >= 2, f'calls={calls}')
    check('long-text: joined output', joined.count('整理结果段落。') >= 2 and r['hist'][0]['status'] == 'completed', f'count={joined.count("整理结果段落。")} status={r["hist"][0]["status"] if r["hist"] else None}')
    # 5b. ASR 断线重连（服务端在收到若干 append 后断开一次）
    r = run_case('reconnect', transcript='断线后还能转写', response='整理', drop_after=10, steps=[('start', 2.0), ('stop', 6.0)])
    check('reconnect: reconnected (asr_sessions>=2)', r['stats'].get('asr_sessions', 0) >= 2, str(r['stats']))
    check('reconnect: transcript still completed', r['hist'] and r['hist'][0].get('polishedText') == '整理', str(r['hist'])[:200])
    # 5c. 长稿并发中某段失败 → 整次失败并按配置回退原文（不留半稿）
    r = run_case('long-text-midfail', transcript=long_text, response='整理结果段落。', fail_llm_call=2, steps=[('start', 2.0), ('stop', 7.0)])
    check('long-text-midfail: whole call fails + fallback raw', r['hist'] and r['hist'][0]['status'] == 'polish_failed' and r['hist'][0].get('polishedText') == long_text and '润色失败' in r['hist'][0].get('asrWarning', '') and r['hist'][0].get('audioPath', '').startswith('recordings/pending/'), str(r['hist'])[:200])
    check('long-text-midfail: >1 llm calls attempted', r['stats'].get('llm_calls', 0) >= 2, str(r['stats']))
    # 6. LLM 关闭时仅 ASR 原文
    r = run_case('no-llm', transcript='只要原文', response='不应被调用', extra_cfg={'llm': {'enabled': False}}, steps=[('start', 2.0), ('stop', 3.0)])
    check('no-llm: raw text output, no llm call', r['hist'] and r['hist'][0].get('polishedText') == '只要原文' and r['stats'].get('llm_calls', 0) == 0, str(r['hist'])[:200])
    failed = [n for n, ok, _ in RESULTS if not ok]
    print(f'\nSUMMARY: {len(RESULTS) - len(failed)}/{len(RESULTS)} passed')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()