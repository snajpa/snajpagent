#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the console tool through real Responses requests, optionally with QEMU."""

import base64
import json
import os
from pathlib import Path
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


class Console(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='snag-spice-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.socket = self.root / 'display.sock'
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)

    def run_calls(self, calls, *, configured=True):
        provider = FakeResponses()
        self.addCleanup(provider.close)
        config = self.state / 'config.ini'
        endpoint = f'spice_socket={self.socket}\n' if configured else ''
        config.write_text('[agent]\nprovider=fixture\nmodel=host-model\n' + endpoint +
                          'max_turn_retries=0\n[provider fixture]\n'
                          f'base_url=http://127.0.0.1:{provider.port}\n'
                          'api_key="irc-ui-secret"\nexact_token_count=false\n'
                          '[ui]\ncolor=never\nmarkdown=false\npager=off\n')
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
                                 '--no-client', '-e', '--', 'Check the test console'],
                                env=dict(os.environ, HOME=str(self.root), G_DEBUG='fatal-criticals'),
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
        self.run_calls([], configured=False)

    def test_validation(self):
        calls = [dict(action='watch', interval_ms=0), dict(action='watch', frames=9),
                 dict(action='watch', padding=-1), dict(action='screen', socket='/invalid'),
                 dict(action='type', text='x\N{SNOWMAN}'), dict(action='key', key='ctrl+bogus'),
                 dict(action='click', x=0, y=0), dict(action='screen'), dict(action='disconnect')]
        responses = self.run_calls(calls)
        for r, word in zip(responses[1:], ['interval_ms', 'frames', 'padding', 'Unexpected',
                                           'ASCII', 'key', 'screen', 'SPICE', 'disconnected']):
            self.assertIn(word, json.dumps(r['input'][-1:])[:2000])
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
                                 '-drive', f'if=floppy,format=raw,readonly=on,file={boot}',
                                 '-boot', 'a', '-spice', f'unix=on,addr={self.socket},'
                                 'disable-ticketing=on,streaming-video=off'], cwd=self.root,
                                stdin=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 10
            while not (self.root / 'display.sock').exists():
                self.assertIsNone(qemu.poll(), 'QEMU failed to start')
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.02)
            time.sleep(1)
            requests = self.run_calls([dict(action='screen'),
                                       dict(action='watch', wait_ms=180),
                                       dict(action='key', key='a'),
                                       dict(action='watch', interval_ms=100, padding=4,
                                            wait_ms=2200, frames=2),
                                       dict(action='watch', wait_ms=200),
                                       dict(action='type', text='b'),
                                       dict(action='watch', interval_ms=70, wait_ms=1200),
                                       dict(action='disconnect')])
            frames = list(images(requests[-1]['input']))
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
