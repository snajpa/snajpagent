#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Two independent session owners, one visible Vim voice conversation."""

import base64
import fcntl
import hashlib
import http.server
import json
import os
import struct
import tempfile
import threading
import time
import unittest
from pathlib import Path

import test_vm_frontend as vm
from store_history import journal_paths, read_events
from test_native_context_frames import frame
from test_remote_terminal import RemoteProcess
from tmux_terminal import write_irc_config


BUSY = b'Voice or dictation is active in another session'


class Realtime(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *_args):
        pass

    def send_event(self, **fields):
        data = json.dumps(fields).encode()
        self.wfile.write((struct.pack('!BB', 129, len(data)) if len(data) < 126 else
                          struct.pack('!BBH', 129, 126, len(data))) + data)

    def do_GET(self):
        if not self.server.duplex:
            self.server.rejections += 1
            self.send_error(400)
            return
        key = self.headers['Sec-WebSocket-Key']
        accept = hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode())
        self.send_response(101)
        self.send_header('Connection', 'Upgrade')
        self.send_header('Upgrade', 'websocket')
        self.send_header('Sec-WebSocket-Accept', base64.b64encode(accept.digest()).decode())
        self.end_headers()
        self.close_connection = True
        capture = threading.Event()
        self.server.calls.append(capture)
        try:
            while True:
                op, data = frame(self.rfile)
                if op == 8:
                    return
                if op != 1:
                    continue
                event = json.loads(data)
                if event['type'] == 'session.update':
                    event['type'] = 'session.updated'
                    body = json.dumps(event).encode()
                    self.wfile.write(struct.pack('!BBH', 129, 126, len(body)) + body)
                if event['type'] == 'input_audio_buffer.append' and event['audio']:
                    if getattr(self.server, 'browser', False):
                        if capture.is_set() or not any(base64.b64decode(event['audio'])):
                            continue
                        self.send_event(type='input_audio_buffer.committed', item_id='input')
                        self.send_event(type='conversation.item.input_audio_transcription.completed',
                                        item_id='input', content_index=0, transcript='fixture')
                    capture.set()
                if event['type'] == 'response.create' and getattr(self.server, 'browser', False):
                    self.send_event(type='response.created', response={
                        'id': 'r1', 'metadata': event['response']['metadata']})
                    self.send_event(type='response.output_audio.delta', response_id='r1',
                                    item_id='output', content_index=0,
                                    delta=base64.b64encode(struct.pack('<h', 4096) * 4800).decode())
        except (EOFError, ConnectionError):
            pass


class VimVoice(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='svv-', dir='/tmp')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Realtime)
        # Only the file-backed evaluation executable may get a successful handshake.
        self.server.duplex = False
        self.server.rejections = 0
        self.server.calls = []
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.config = self.root / 'config.ini'
        write_irc_config(self.config, self.server.server_port, 'host-model')
        self.config.write_text(self.config.read_text() + '\n[audio]\nprovider=fake\n'
                               'realtime_model=gpt-realtime\n')
        pcm = self.root / 'in.pcm'
        pcm.write_bytes(bytes(48000))
        self.env = {'SNAG_VOICE_EVAL_OWNER': 'allow-live', 'SNAG_VOICE_EVAL_INPUT': str(pcm),
                    'SNAJPAGENT_IRC_UI_KEY': 'fixture', 'SNAJPAGENT_TEST_OPENAI_BASE': None}
        self.owners = {}
        self.first = self.start_owner('first')
        self.second = self.start_owner('second')
        self.child = vm.Terminal(self.root, ['-N', 'voices'], rows=38, columns=150,
                                 extra_env=self.env)
        self.addCleanup(self.child.close)
        self.child.until(b'sessions')
        self.attach(self.first)
        self.child.command('sp')
        self.attach(self.second)

    def start_owner(self, name):
        dotdir = self.root / 'state'
        env = dict(self.env, SNAG_VOICE_EVAL_OUTPUT=str(self.root / (name + '.out')),
                   SNAG_VOICE_EVAL_UPLINK=str(self.root / (name + '.uplink')))
        seen = set(journal_paths(dotdir)) if dotdir.exists() else set()
        child = RemoteProcess(self.root, [str(vm.BINARY), '--config', str(self.config),
                              '--dotdir', str(dotdir), '-N', name], wrapped=None, extra_env=env)
        self.addCleanup(child.close)
        child.until('›'.encode(), 10)
        journal, = set(journal_paths(dotdir)) - seen
        child.remember_children()
        self.owners[name] = child.children
        os.write(child.master, b'/s d\r')
        child.wait(0)
        return journal

    def attach(self, journal):
        self.child.command('attach ' + journal.parent.name)
        self.child.attached()
        self.child.repaint_until(('Attached session ' + journal.parent.name).encode())

    def voice(self, command, marker):
        self.child.write(b'/voice' + command + b'\r')
        self.child.repaint_until(marker)

    def switch(self):
        self.child.write(b'\x1b')
        self.child.read(.1)
        self.child.write(b'\x17wi')

    def test_reservation_and_failed_start(self):
        # Exercise the unmodified executable too, including lean builds. Never
        # accept a device-opening connection here, even if admission regresses.
        self.child.write(b'i')
        lock = self.root / 'state' / 'capture.lock'
        lock.touch(mode=0o600)
        with lock.open('r+b') as handle:
            fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.voice(b' on', BUSY)
            self.assertEqual(self.server.rejections, 0)
        self.child.write(b'/voice on\r')
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            self.child.read(.1)
            if any(row['type'] == 'voice_event' and
                   row['data']['event']['type'] == 'voice_stopped'
                   for row in read_events(self.second)):
                break
        else:
            self.fail('voice failed to shut down after startup failure')
        self.voice(b'', b'Voice: OFF')
        with lock.open('r+b') as handle:
            fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.child.finish()

    def start_capture(self):
        if vm.BINARY.name != 'voice-eval-driver':
            self.skipTest('requires the file-backed voice evaluation driver')
        self.server.duplex = True
        self.child.write(b'i/voice on\r')
        deadline = time.monotonic() + 7
        while time.monotonic() < deadline:
            self.child.read(.1)
            if b'VOICE MIC ON' in self.child.output:
                break
            if (b'lacks WebSocket support' in self.child.output or
                    b'requires WITH_AUDIO_DEVICE=1' in self.child.output):
                self.skipTest('duplex fixture requires WebSocket and audio support')
        else:
            self.child.repaint_until(b'VOICE MIC ON')
        self.assertTrue(self.server.calls[0].wait(3))

    def next_capture(self):
        self.child.write(b'/voice on\r')
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline and len(self.server.calls) < 2:
            self.child.read(.1)
        self.assertEqual(len(self.server.calls), 2)
        self.child.repaint_until(b'VOICE MIC ON')
        self.assertTrue(self.server.calls[1].wait(3))

    def test_owner_exit_releases_voice(self):
        self.start_capture()
        self.switch()
        self.voice(b' on', BUSY)
        self.owners['second'].close()
        self.next_capture()
        self.voice(b' off', b'Voice off;')

    def test_exclusive_voice(self):
        self.start_capture()
        self.switch()
        self.voice(b' on', BUSY)
        self.assertEqual(len(self.server.calls), 1)
        self.switch()
        self.voice(b' mute', b'VOICE MUTED')
        self.switch()
        self.voice(b'', b'Voice: OFF')
        self.child.write(b'/voice on\r')
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            self.child.read(.1)
            if sum(BUSY.decode() in line for line in vm.current_rows(self.child).values()) == 2:
                break
        else:
            self.fail('muted voice did not reserve the microphone')
        self.switch()
        self.voice(b' unmute', b'VOICE MIC ON')
        self.assertEqual(len(self.server.calls), 1)
        self.voice(b' off', b'Voice off;')
        self.switch()
        self.next_capture()
        self.child.finish()
        for journal in (self.first, self.second):
            deadline = time.monotonic() + 5
            while True:
                events = [e['data']['event']['type'] for e in read_events(journal)
                          if e['type'] == 'voice_event']
                if 'voice_stopped' in events or time.monotonic() >= deadline:
                    break
                time.sleep(.05)
            self.assertEqual(events.count('voice_started'), 1, events)
            self.assertEqual(events.count('voice_stopped'), 1, events)


if __name__ == '__main__':
    unittest.main()
