#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the console tool through real Responses requests, optionally with QEMU."""

import base64
import json
import os
from pathlib import Path
import re
import resource
import shutil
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

    def run_calls(self, calls, *, read_only=False, extra=''):
        provider = FakeResponses()
        self.addCleanup(provider.close)
        config = self.state / 'config.ini'
        config.write_text('[agent]\nprovider=fixture\nmodel=host-model\n'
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
                call = calls[index]
                if callable(call):
                    call = call()
                body = provider.function_body(sequence, f'spice-{index}', 'spice', call)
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
        self.assertIn('spice', set(tools))
        params = tools['spice']['parameters']
        self.assertEqual(params['required'], ['action'])
        self.assertIn('client', params['properties'])
        self.assertIn('socket', params['properties'])
        self.assertIn('connect', params['properties']['action']['enum'])
        for action in ('list', 'insert', 'eject', 'share', 'unshare'):
            self.assertIn(action, params['properties']['action']['enum'])
        self.assertIn('path', params['properties'])
        self.assertIn('writable', params['properties'])
        return requests

    def test_empty(self):
        requests = self.run_calls([dict(action='list')])
        self.assertEqual(json.loads(outputs(requests[-1])[0]), [])

    def test_read_only(self):
        with socket.socket(socket.AF_UNIX) as server:
            server.bind(str(self.socket))
            server.listen(1)
            server.setblocking(False)
            calls = [dict(action='connect', client='demo', socket=str(self.socket)),
                     dict(action='share', client='demo', path=str(self.root), writable=True),
                     dict(action='insert', client='demo', path=str(self.root / 'test.iso'))]
            requests = self.run_calls(calls, read_only=True)
            for result in outputs(requests[-1]):
                self.assertIn('read-only', result)
            with self.assertRaises(BlockingIOError):
                server.accept()

    @unittest.skipUnless(os.environ.get('SNAJPAGENT_TEST_SPICE_HOST') == '1',
                         'only standalone builds use the host worker')
    def test_missing_worker(self):
        from unittest.mock import patch
        with socket.socket(socket.AF_UNIX) as server:
            server.bind(str(self.socket))
            server.listen(1)
            server.setblocking(False)
            with patch.dict(os.environ, PATH=str(self.root)):
                request = self.run_calls([dict(action='connect', client='demo',
                                               socket=str(self.socket)), dict(action='list')])
            failure, clients = outputs(request[-1])
            self.assertIn('Python 3', failure)
            self.assertEqual(json.loads(clients), [])
            with self.assertRaises(BlockingIOError):
                server.accept()

    def test_stalled_server(self):
        def cpu():
            usage = resource.getrusage(resource.RUSAGE_CHILDREN)
            return usage.ru_utime + usage.ru_stime

        with socket.socket(socket.AF_UNIX) as server:
            server.bind(str(self.socket))
            server.listen(1)
            before = cpu()
            calls = [dict(action='connect', client='demo', socket=str(self.socket)),
                     dict(action='list')]
            requests = self.run_calls(calls,
                                      extra='[tool]\ndefault_yield_ms=50\nmax_wait_ms=1000\n')
            # In -e the input pump returns immediately. A one-second wait must sleep.
            self.assertLess(cpu() - before, 0.8)
            timeout, clients = outputs(requests[-1])
            self.assertEqual(json.loads(clients), [])
            if not QEMU and 'worker unavailable' in timeout:
                # Hosts without the runtime still run the schema, failure and
                # read-only checks. The real QEMU lane always requires it.
                import ctypes.util
                if not ctypes.util.find_library('spice-client-glib-2.0'):
                    self.skipTest('no system spice-client-glib runtime')
            self.assertIn('timed out', timeout)

    def test_validation(self):
        cases = [
            (dict(action='connect', client='test', socket='relative.sock'), 'absolute'),
            (dict(action='connect', client='test', socket='/' + 'a' * 200), 'socket'),
            (dict(action='connect', client='test'), 'socket'),
            (dict(action='connect', socket=str(self.socket)), 'client'),
            (dict(action='connect', client='bad name', socket=str(self.socket)), 'client'),
            (dict(action='connect', client='test', socket=str(self.socket)), 'socket'),
            (dict(action='watch', client='*', interval_ms=0), 'interval_ms'),
            (dict(action='watch', client='*', frames=9), 'frames'),
            (dict(action='watch', client='*', padding=-1), 'padding'),
            (dict(action='key', client='*', key='a'), 'client'),
            (dict(action='disconnect', client='*'), 'client'),
            (dict(action='share', client='*', path=str(self.root)), 'client'),
            (dict(action='insert', client='*', path=str(self.root)), 'client'),
            (dict(action='screen', client='absent'), 'connect'),
        ]
        requests = self.run_calls([call for call, _ in cases])
        results = outputs(requests[-1])
        self.assertEqual(len(results), len(cases))
        for (_, word), result in zip(cases, results):
            self.assertIn(word, result)
        self.assertFalse(list(images(requests)))

    def boot(self, name, *, media=False, optical=False):
        root = self.root / name
        root.mkdir(mode=0o700)
        path = root / 'display.sock'
        # Boot only this 512-byte guest. A key writes a red square; a second
        # write follows on the BIOS tick clock. No cursor blinks in mode 13h.
        asm = Path(__file__).with_name('spice_guest.S')
        obj, boot = root / 'guest.o', root / 'boot.bin'
        subprocess.run(['as', '--32', '-o', obj, asm], check=True)
        subprocess.run(['ld', '-m', 'elf_i386', '--oformat', 'binary', '-Ttext', '0x7c00',
                        '-o', boot, obj], check=True)
        self.assertEqual(boot.stat().st_size, 512)
        devices = []
        if media:
            devices = ['-device', 'virtio-serial-pci',
                       '-chardev', 'spiceport,id=dav,name=org.spice-space.webdav.0',
                       '-device', 'virtserialport,chardev=dav,name=org.spice-space.webdav.0']
        if media or optical:
            redir = 'usb-redir,bus=xhci.0,chardev=redir'
            devices += ['-device', 'qemu-xhci,id=xhci',
                        '-chardev', 'spicevmc,id=redir,name=usbredir',
                        '-device', redir + (',bootindex=1' if optical else '')]
        if optical:
            # Start at the firmware with no boot medium. Only the redirected
            # ISO can run the boot sector and write the debug port receipt.
            cd = root / 'cd'
            cd.mkdir()
            (cd / 'boot.img').write_bytes(boot.read_bytes().ljust(2048, b'\0'))
            subprocess.run(['genisoimage', '-quiet', '-b', 'boot.img', '-no-emul-boot',
                            '-boot-load-size', '4', '-o', 'boot.iso', cd], cwd=root, check=True)
        else:
            devices += ['-no-reboot', '-boot', 'a',
                        '-drive', f'if=floppy,format=raw,readonly=on,file={boot}']
        qemu = subprocess.Popen([QEMU, '-nodefaults', '-machine', 'pc,accel=tcg', '-m', '32M',
                                 '-vga', 'std', '-display', 'none', '-nic', 'none',
                                 '-device', 'piix3-usb-uhci', '-device', 'usb-tablet',
                                 *devices, '-qmp', 'unix:mon,server,nowait',
                                 '-trace', 'enable=input_event_*,file=events',
                                 '-debugcon', 'file:ready',
                                 '-spice', f'unix=on,addr={path},'
                                 'disable-ticketing=on,streaming-video=off'], cwd=root,
                                stdin=subprocess.DEVNULL, stderr=subprocess.PIPE)

        def stop():
            qemu.terminate()
            try:
                _, output = qemu.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                qemu.kill()
                qemu.wait()
                raise
            if qemu.returncode not in (0, -15):
                print(output.decode(errors='replace')[-600:], file=sys.stderr)

        self.addCleanup(stop)
        deadline = time.monotonic() + 10
        while not (root / 'mon').exists() or (not optical and
                (not (root / 'ready').exists() or not (root / 'ready').stat().st_size)):
            self.assertIsNone(qemu.poll(), 'QEMU failed to start')
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.02)
        select_tablet(root / 'mon')
        return path, qemu

    @unittest.skipUnless(QEMU, 'set SNAJPAGENT_TEST_QEMU to a SPICE-enabled qemu-system-x86_64')
    def test_guest(self):
        path, _ = self.boot('demo')
        calls = [
            dict(action='connect', socket=str(path)),
            dict(action='watch', wait_ms=180),
            dict(action='key', key='a'),
            dict(action='watch', interval_ms=100, padding=4, wait_ms=2200, frames=2),
            dict(action='watch', wait_ms=200),
            dict(action='type', text='b'),
            dict(action='watch', interval_ms=70, wait_ms=1200),
            dict(action='key', key='c'),
            dict(action='watch', interval_ms=350, padding=4, wait_ms=2200, frames=2),
            dict(action='move', x=40, y=80),
            dict(action='click', x=3000, y=0),
            dict(action='click', x=111, y=125),
            dict(action='key', key='ctrl+alt+tab'),
            dict(action='disconnect'),
            dict(action='watch', wait_ms=0),
            dict(action='connect', socket=str(path)),
        ]
        requests = self.run_calls([dict(call, client='demo') for call in calls])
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
        labels = [p['text'] for p in burst if p.get('text', '').startswith('VM demo +')]
        self.assertIn('x=0 y=0', labels[0])
        stamps = [int(re.search(r'VM demo \+(\d+) ms', note)[1]) for note in labels]
        self.assertGreaterEqual(stamps[1] - stamps[0], 350)
        self.assertIn('outside', results[10])
        self.assertIn('connect', results[14])
        self.assertEqual(len(list(images(results[15]))), 1)
        trace = (path.parent / 'events').read_text()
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

    @unittest.skipUnless(QEMU, 'set SNAJPAGENT_TEST_QEMU to a SPICE-enabled qemu-system-x86_64')
    def test_media(self):
        # Exercise the SPICE channels and lifecycle even without a guest OS.
        first, _ = self.boot('one', media=True)
        other, _ = self.boot('two')
        folder = self.root / 'exchange'
        folder.mkdir()
        alias = self.root / 'alias'
        alias.symlink_to(folder)
        invalid = self.root / 'wrong.iso'
        invalid.write_bytes(bytes(2048 * 32))
        iso = self.root / 'cd.iso'
        image = bytearray(2048 * 32)
        image[2048 * 16:2048 * 16 + 7] = b'\x01CD001\x01'
        iso.write_bytes(image)
        calls = [
            dict(action='connect', client='one', socket=str(first)),
            dict(action='connect', client='two', socket=str(other)),
            dict(action='list'),
            dict(action='share', client='two', path=str(folder)),
            dict(action='insert', client='two', path=str(iso)),
            dict(action='share', client='one', path=str(alias)),
            dict(action='share', client='one', path='/'),
            dict(action='share', client='one', path=str(folder), writable='true'),
            dict(action='insert', client='one', path=str(folder)),
            dict(action='share', client='one', path=str(folder)),
            dict(action='insert', client='one', path=str(iso)),
            dict(action='list'),
            dict(action='share', client='one', path=str(folder), writable=True),
            dict(action='insert', client='one', path=str(iso)),
            dict(action='unshare', client='one'),
            dict(action='eject', client='one'),
            dict(action='list'),
            dict(action='share', client='one', path=str(folder), writable=True),
            dict(action='insert', client='one', path=str(iso)),
            dict(action='list'),
            dict(action='disconnect', client='one'),
            dict(action='screen', client='two'),
            dict(action='connect', client='new', socket=str(first)),
            dict(action='insert', client='new', path=str(invalid)),
            dict(action='list'),
        ]
        results = outputs(self.run_calls(calls)[-1])

        def state(index, client='one'):
            return next(c for c in json.loads(results[index]) if c['client'] == client)

        self.assertTrue(state(2)['webdav'])
        self.assertIsNone(state(2)['folder'])
        self.assertIsNone(state(2)['iso'])
        self.assertEqual(state(2)['usb_free'], 1)
        self.assertIn('WebDAV', results[3])
        self.assertIn('usbredir', results[4])
        for i in (5, 6, 8):
            self.assertIn('path', results[i])
        self.assertIn('writable', results[7])
        self.assertIn('read-only', results[9])
        self.assertIn('CD', results[10])
        self.assertEqual(state(11)['folder'], str(folder))
        self.assertFalse(state(11)['writable'])
        self.assertEqual(state(11)['iso'], str(iso))
        self.assertEqual(state(11)['usb_free'], 0)
        self.assertEqual(state(11, 'two'), state(2, 'two'))
        self.assertIn('unshare', results[12])
        self.assertIn('eject', results[13])
        self.assertEqual(state(16), state(2))
        self.assertTrue(state(19)['writable'])
        self.assertEqual(state(19)['iso'], str(iso))
        self.assertEqual(iso.read_bytes(), image)
        self.assertEqual(len(list(images(results[21]))), 1)
        self.assertIn('ISO', results[23])
        self.assertEqual(state(24, 'new'), dict(state(2), client='new'))

    @unittest.skipUnless(QEMU and shutil.which('genisoimage'), 'needs QEMU and genisoimage')
    def test_boot_iso(self):
        path, _ = self.boot('optical', optical=True)
        calls = [dict(action='connect', socket=str(path)),
                 dict(action='watch', frames=8, interval_ms=200, wait_ms=1400),
                 dict(action='insert', path=str(path.parent / 'boot.iso')),
                 dict(action='screen'),
                 dict(action='key', key='ctrl+alt+delete'),
                 dict(action='watch', frames=8, interval_ms=450, wait_ms=4500)]
        results = outputs(self.run_calls([dict(call, client='boot') for call in calls])[-1])
        self.assertIn('CD redirected', results[2])
        self.assertIn('input sent', results[4])
        self.assertEqual((path.parent / 'ready').read_bytes(), b'\x01')

    @unittest.skipUnless(QEMU, 'set SNAJPAGENT_TEST_QEMU to a SPICE-enabled qemu-system-x86_64')
    def test_two_live_clients(self):
        a, _ = self.boot('a')
        b, _ = self.boot('b')
        calls = [
            dict(action='connect', client='one', socket=str(a)),
            dict(action='connect', client='two', socket=str(b)),
            dict(action='connect', client='one', socket=str(b)),
            dict(action='connect', client='three', socket=str(a)),
            dict(action='list'),
            dict(action='key', key='a'),
            dict(action='type', client='one', text='x\N{SNOWMAN}'),
            dict(action='key', client='two', key='ctrl+bogus'),
            dict(action='key', client='one', key='b'),
            dict(action='watch', client='two', wait_ms=250),
            dict(action='key', client='two', key='a'),
            dict(action='watch', client='*', frames=2, interval_ms=80, wait_ms=1800),
            dict(action='disconnect', client='one'),
            dict(action='list'),
            dict(action='key', client='one', key='b'),
            dict(action='watch', client='two', wait_ms=1800, padding=2),
            dict(action='screen', client='two'),
            dict(action='click', client='two', x=40, y=50),
            dict(action='disconnect', client='two'),
            dict(action='list'),
        ]
        results = outputs(self.run_calls(calls)[-1])
        self.assertEqual(len(results), len(calls))
        for index, name in enumerate(('one', 'two')):
            self.assertEqual(len(list(images(results[index]))), 1)
            self.assertIn(f'VM {name} +', str(results[index]))
        self.assertIn('already', results[2])
        self.assertIn('already', results[3])
        self.assertEqual({c['client']: c['socket'] for c in json.loads(results[4])},
                         {'one': str(a), 'two': str(b)})
        self.assertIn('client', results[5])
        self.assertIn('ASCII', results[6])
        self.assertIn('key', results[7])
        self.assertIn('No display changes', results[9])
        self.assertEqual(len(list(images(results[11]))), 2)
        width, height = struct.unpack('>II', next(images(results[0]))[16:24])
        sx, sy = width // 320, height // 200
        for name, x, y in (('one', 80, 100), ('two', 40, 30)):
            self.assertRegex(str(results[11]), rf'VM {name} \+\d+ ms; [^;]+; x={sx*x} y={sy*y} ')
        self.assertEqual([c['client'] for c in json.loads(results[13])], ['two'])
        self.assertIn('connect', results[14])
        self.assertIn(f'x={100*sx-2} y={60*sy-2} ', str(results[15]))
        self.assertIn('VM two +', str(results[16]))
        self.assertEqual(json.loads(results[19]), [])
        trace_a, trace_b = [(p.parent / 'events').read_text() for p in (a, b)]
        self.assertEqual(re.findall(r'key qcode (\S+), down 1', trace_a), ['b'])
        self.assertEqual(re.findall(r'key qcode (\S+), down 1', trace_b), ['a'])
        self.assertNotIn('input_event_btn ', trace_a)
        self.assertEqual(trace_b.count('input_event_btn '), 2)

    @unittest.skipUnless(QEMU, 'set SNAJPAGENT_TEST_QEMU to a SPICE-enabled qemu-system-x86_64')
    def test_lost_peer(self):
        a, _ = self.boot('a')
        b, second = self.boot('b')
        alias = self.root / 'alias.sock'
        alias.symlink_to(a)

        def stop_second():
            second.terminate()
            second.wait(timeout=5)
            return dict(action='watch', client='*', wait_ms=250)

        calls = [
            dict(action='connect', client='one', socket=str(a)),
            dict(action='connect', client='two', socket=str(b)),
            dict(action='connect', client='alias', socket=str(alias)),
            stop_second,
            dict(action='list'),
            dict(action='key', client='two', key='a'),
            dict(action='key', client='one', key='b'),
            dict(action='watch', client='*', wait_ms=1500),
        ]
        results = outputs(self.run_calls(calls)[-1])
        self.assertIn('already', results[2])
        self.assertEqual([c['client'] for c in json.loads(results[4])], ['one'])
        self.assertIn('connect', results[5])
        self.assertEqual(len(list(images(results[7]))), 1)
        self.assertIn('VM one +', str(results[7]))
        trace = (a.parent / 'events').read_text()
        self.assertEqual(re.findall(r'key qcode (\S+), down 1', trace), ['b'])


if __name__ == '__main__':
    unittest.main()
