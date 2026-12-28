# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the unmodified app on a new, disposable simulator and local fixture."""
import json
from pathlib import Path
import subprocess
import time
import tmux_terminal as harness
from mobile_stream import stream


def sim(*args):
    return subprocess.check_output(['xcrun', 'simctl', *args], text=True, timeout=180).strip()


def main():
    runtimes = json.loads(sim('list', 'runtimes', '-j'))['runtimes']
    ios = [r for r in runtimes if r['isAvailable'] and r['name'].startswith('iOS ')]
    runtime = next((r for r in ios if r['version'].startswith('18.')), ios[-1])
    types = runtime.get('supportedDeviceTypes') or json.loads(sim('list', 'devicetypes', '-j'))['devicetypes']
    phone = next(t for t in types if t['name'] == 'iPhone 16')
    pad = next(t for t in types if 'iPad Pro' in t['name'] and '11' in t['name'] and 'M4' in t['name'])
    failed = []
    for kind, name in [(phone['identifier'], 'Phone'), (pad['identifier'], 'Pad')]:
        print('Exercising', kind, runtime['identifier'], flush=True)
        try:
            exercise(runtime, kind, name)
        except subprocess.CalledProcessError as e:
            print(e, flush=True)
            failed.append(kind)
    if failed:
        raise SystemExit('Simulator failure: ' + ', '.join(failed))


def exercise(runtime, kind, name):
    device = sim('create', 'snajpagent fixture', kind, runtime['identifier'])
    directory = Path('build/ios/iphonesimulator')
    try:
        sim('boot', device)
        sim('bootstatus', device, '-b')
        provider = harness.FakeResponses(port=28463)
        try:
            def reply(handler, request, sequence):
                if sequence == 2:
                    start = time.monotonic()
                    stream(provider, handler, sequence)
                    print(f'{name} fixture finished writing in {time.monotonic()-start:.2f}s', flush=True)
                    return
                text = 'mobile-reply'
                provider.reply(handler, provider.response_body(sequence, text).encode(), close_header=True)

            provider.runtime_handler = reply
            provider.runtime_count_handler = lambda h, r: provider.reply(
                h, b'{"object":"response.input_tokens","input_tokens":20}', 'application/json')
            subprocess.run(['xcodebuild', '-project', 'ios/snajpagent.xcodeproj', '-scheme', 'snajpagent',
                            '-configuration', 'Release', '-destination', 'id=' + device,
                            '-derivedDataPath', str(directory / 'DerivedData'), '-parallel-testing-enabled', 'NO',
                            '-resultBundlePath', str(directory / (name + '.xcresult')), 'test'],
                           check=True, timeout=720)
            assert len(provider.requests) == 2, 'expected one prompt per launch'
            for call, prompt in zip(provider.requests, ['hello from iOS', 'second prompt']):
                assert prompt == call['latest'].strip(), call['latest']
        finally:
            provider.close()
    finally:
        subprocess.run(['xcrun', 'simctl', 'shutdown', device], timeout=60)
        sim('delete', device)


if __name__ == '__main__':
    main()
