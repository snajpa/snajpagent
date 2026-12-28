# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the unmodified app on a new, disposable simulator and local fixture."""
import json
from pathlib import Path
import subprocess
import tmux_terminal as harness
from mobile_stream import stream


def sim(*args):
    return subprocess.check_output(['xcrun', 'simctl', *args], text=True, timeout=180).strip()


def main():
    runtimes = json.loads(sim('list', 'runtimes', '-j'))['runtimes']
    ios = [r for r in runtimes if r['isAvailable'] and r['name'].startswith('iOS ')]
    runtime = next((r for r in ios if r['version'].startswith('18.')), ios[-1])
    for kind, name in [('iPhone-16', 'Phone'), ('iPad-Pro-11-inch-M4', 'Pad')]:
        exercise(runtime, kind, name)


def exercise(runtime, kind, name):
    device = sim('create', 'snajpagent fixture', 'com.apple.CoreSimulator.SimDeviceType.' + kind,
                 runtime['identifier'])
    directory = Path('build/ios/iphonesimulator')
    try:
        sim('boot', device)
        sim('bootstatus', device, '-b')
        provider = harness.FakeResponses(port=28463)
        try:
            def reply(handler, request, sequence):
                if sequence == 2:
                    return stream(provider, handler, sequence)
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
