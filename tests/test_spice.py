#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the console tool through real Responses requests, optionally with QEMU."""

import base64
import json
import os
from pathlib import Path
import re
import resource
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

from tmux_terminal import FakeResponses


BINARY = Path(sys.argv.pop(1) if len(sys.argv) > 1 else './snajpagent').resolve()
QEMU = os.environ.get('SNAJPAGENT_TEST_QEMU')


def images(value):
    if isinstance(value, dict):
        if value.get('type') == 'input_image':
            yield base64.b64decode(value['image_url'].split(',', 1)[1], validate=True)
        else:
            for child in value.values():
                yield from images(child)
    if isinstance(value, list):
        for child in value:
            yield from images(child)


def outputs(request):
    return [part['output'] for part in request['input']
            if part.get('type') == 'function_call_output']


def select_tablet(path):
    # The BIOS keeps PS/2 selected. Switch the disposable fixture to absolute
    # input without installing a guest OS. Nothing runs QMP in the client.
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(4)
        sock.connect(str(path))
        with sock.makefile('rwb', buffering=0) as qmp:
            def send(command, **args):
                qmp.write(json.dumps(dict(execute=command, arguments=args)).encode() + b'\n')
                while True:
                    response = json.loads(qmp.readline())
                    if 'event' not in response:
                        return response['return']

            qmp.readline()
            send('qmp_capabilities')
            index = next(m['index'] for m in send('query-mice') if m['absolute'])
            send('human-monitor-command', **{'command-line': f'mouse_set {index}'})


class Console(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='snag-spice-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.socket = self.root / 'display.sock'
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)

    def run_calls(self, calls, *, configured=True, read_only=False, extra=''):
        provider = FakeResponses()
        self.addCleanup(provider.close)
        config = self.state / 'config.ini'
        endpoint = f'spice_socket={self.socket}\n' if configured else ''
        config.write_text('[agent]\nprovider=fixture\nmodel=host-model\n' + endpoint +
                          'max_turn_retries=0\n[provider fixture]\n'
                          f'base_url=http://127.0.0.1:{provider.port}\n'
                          'api_key="irc-ui-secret"\nexact_token_count=false\n'
                          '[ui]\ncolor=never\nmarkdown=false\npager=off\n' + extra)
        config.chmod(0o600)
        requests = []

        def respond(handler, request, sequence):
            index = len(requests)
            requests.append(request)
            if index < len(calls):
                body = provider.function_body(sequence, f'spice-{index}', 'spice', calls[index])
            else:
                body = provider.response_body(sequence, 'console test complete')
            provider.reply(handler, body.encode(), close_header=True)

        provider.runtime_handler = respond
        result = subprocess.run([str(BINARY), '--dotdir', str(self.state), '--no-listen',
                                 '--no-client', '-e', '--',
                                 '/ro inspect' if read_only else 'Check the test console'],
                                env=dict(os.environ, HOME=str(self.root),
                                         G_DEBUG='fatal-criticals'),
                                capture_output=True, text=True, timeout=35)
        self.assertEqual(result.returncode, 0, (result.stdout[-600:], result.stderr[-900:]))
        self.assertFalse(provider.failure, provider.failure)
        self.assertEqual(len(requests), len(calls) + 1, result.stderr[-1000:])
        tools = {t.get('name'): t for t in requests[0]['tools']}
        self.assertEqual('spice' in tools, configured)
        if configured:
            self.assertEqual(tools['spice']['parameters']['required'], ['action'])
            self.assertNotIn(str(self.socket), json.dumps(tools))
        return requests

    def test_disabled(self):
        requests = self.run_calls([dict(action='screen')], configured=False)
        self.assertIn('unavailable', outputs(requests[-1])[-1])

    def test_read_only(self):
        responses = self.run_calls([dict(action='screen')], read_only=True)
        self.assertIn('read-only', outputs(responses[-1])[-1])

    def test_stalled_server(self):
        def cpu():
            usage = resource.getrusage(resource.RUSAGE_CHILDREN)
            return usage.ru_utime + usage.ru_stime

        with socket.socket(socket.AF_UNIX) as server:
            server.bind(str(self.socket))
            server.listen(1)
            before = cpu()
            requests = self.run_calls([dict(action='screen'), dict(action='watch')],
                                      extra='[tool]\ndefault_yield_ms=50\nmax_wait_ms=1000\n')
            # In -e the input pump returns immediately. A one-second wait must sleep.
            self.assertLess(cpu() - before, 0.8)
            timeout, watch = outputs(requests[-1])
            self.assertIn('timed out', timeout)
            self.assertIn('screen', watch)

    def test_validation(self):
        calls = [dict(action='watch', interval_ms=0), dict(action='watch', frames=9),
                 dict(action='watch', padding=-1), dict(action='screen', socket='/invalid'),
                 dict(action='type', text='x\N{SNOWMAN}'), dict(action='key', key='ctrl+bogus'),
                 dict(action='click', x=0, y=0), dict(action='screen'), dict(action='disconnect')]
        responses = self.run_calls(calls)
        for r, word in zip(responses[1:], ['interval_ms', 'frames', 'padding', 'Unexpected',
                                           'ASCII', 'key', 'screen', 'SPICE', 'disconnected']):
            self.assertIn(word, outputs(r)[-1])
        self.assertFalse(list(images(responses)))

    @unittest.skipUnless(QEMU, 'set SNAJPAGENT_TEST_QEMU to a SPICE-enabled qemu-system-x86_64')
    def test_guest(self):
        # Boot only this 512-byte guest. A key writes a red square; a second
        # write follows on the BIOS tick clock. No cursor blinks in mode 13h.
        asm = Path(__file__).with_name('spice_guest.S')
        obj, boot = self.root / 'guest.o', self.root / 'boot.bin'
        subprocess.run(['as', '--32', '-o', obj, asm], check=True)
        subprocess.run(['ld', '-m', 'elf_i386', '--oformat', 'binary', '-Ttext', '0x7c00',
                        '-o', boot, obj], check=True)
        self.assertEqual(boot.stat().st_size, 512)
        qemu = subprocess.Popen([QEMU, '-nodefaults', '-machine', 'pc,accel=tcg', '-m', '32M',
                                 '-vga', 'std', '-display', 'none', '-nic', 'none', '-no-reboot',
                                 '-device', 'piix3-usb-uhci', '-device', 'usb-tablet',
                                 '-qmp', 'unix:mon,server,nowait',
                                 '-trace', 'enable=input_event_*,file=events',
                                 '-drive', f'if=floppy,format=raw,readonly=on,file={boot}',
                                 '-debugcon', 'file:ready', '-boot', 'a',
                                 '-spice', f'unix=on,addr={self.socket},'
                                 'disable-ticketing=on,streaming-video=off'], cwd=self.root,
                                stdin=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 10
            while not (self.root / 'ready').exists() or not (self.root / 'ready').stat().st_size:
                self.assertIsNone(qemu.poll(), 'QEMU failed to start')
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.02)
            select_tablet(self.root / 'mon')
            requests = self.run_calls([dict(action='screen'),
                                       dict(action='watch', wait_ms=180),
                                       dict(action='key', key='a'),
                                       dict(action='watch', interval_ms=100, padding=4,
                                            wait_ms=2200, frames=2),
                                       dict(action='watch', wait_ms=200),
                                       dict(action='type', text='b'),
                                       dict(action='watch', interval_ms=70, wait_ms=1200),
                                       dict(action='key', key='c'),
                                       dict(action='watch', interval_ms=350, padding=4,
                                            wait_ms=2200, frames=2),
                                       dict(action='move', x=40, y=80),
                                       dict(action='click', x=3000, y=0),
                                       dict(action='click', x=111, y=125),
                                       dict(action='key', key='ctrl+alt+tab'),
                                       dict(action='disconnect'),
                                       dict(action='watch', wait_ms=0),
                                       dict(action='screen')])
            frames = list(images(requests[7]['input']))
            self.assertEqual(len(frames), 4, str(requests[-1]['input'])[-600:])
            dimensions = [struct.unpack('>II', f[16:24]) for f in frames]
            width, height = dimensions[0]
            self.assertEqual((width % 320, height % 200), (0, 0))
            square = width // 320 * 8, height // 200 * 8
            self.assertEqual(dimensions[1:3], [(square[0] + 8, square[1] + 8)] * 2)
            self.assertEqual(dimensions[3], square)
            self.assertIn('No display changes', json.dumps(requests[2]['input']))
            self.assertEqual(len(list(images(requests[5]['input']))), 3)
            self.assertIn(f'x={width // 320 * 40 - 4} y={height // 200 * 30 - 4}',
                          json.dumps(requests[4]['input']))
            results = outputs(requests[-1])
            burst = results[8]
            self.assertEqual(len(list(images(burst))), 2)
            labels = [p['text'] for p in burst if p.get('text', '').startswith('VM +')]
            self.assertIn('x=0 y=0', labels[0])
            stamps = [int(re.search(r'VM \+(\d+) ms', note)[1]) for note in labels]
            self.assertGreaterEqual(stamps[1] - stamps[0], 350)
            self.assertIn('outside', results[10])
            self.assertIn('screen', results[14])
            self.assertEqual(len(list(images(results[15]))), 1)
            trace = (self.root / 'events').read_text()
            self.assertEqual(trace.count('input_event_abs '), 4, trace)
            self.assertEqual(trace.count('input_event_btn '), 2, trace)
            self.assertIn('button left, down 1', trace)
            self.assertIn('button left, down 0', trace)
            for key in ('ctrl', 'alt', 'tab'):
                self.assertIn(f'key qcode {key}, down 1', trace)
                self.assertIn(f'key qcode {key}, down 0', trace)
            retained = [p.read_bytes() for p in (self.state / 'sessions').glob('*/media/*')
                        if p.is_file()]
            for image in frames:
                self.assertIn(image, retained)
        finally:
            qemu.terminate()
            try:
                _, output = qemu.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                qemu.kill()
                qemu.wait()
                raise
            if qemu.returncode not in (0, -15):
                print(output.decode(errors='replace')[-600:], file=sys.stderr)


if __name__ == '__main__':
    unittest.main()
