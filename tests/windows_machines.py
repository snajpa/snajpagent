#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the Windows program from a POSIX host: python3 tests/windows_machines.py EXE.

Set WINE to the loader. Optional peers: pyghmi, SNAJPAGENT_TEST_QEMU and a
loopback OpenSSH fixture (run as an unprivileged user with a passwd entry).
"""
import json
import os
from pathlib import Path
import pty
import pwd
import re
import select
import socket
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unittest
from unittest.mock import patch

from tmux_terminal import FakeResponses
import ssh_fixture
import vnc_fixture


EXE = [os.environ.get('WINE', 'wine64'), str(Path(sys.argv.pop(1)).resolve())]


def win(path):
    drive = os.environ.get('WIN_TEST_DRIVE', 'Z:')
    root = os.environ.get('WIN_TEST_ROOT', '/')
    return drive + '/' + str(path.resolve().relative_to(root))


def private(path, data):
    path.write_bytes(data)
    path.chmod(0o600)


def output(request):
    return [item['output'] for item in request['input']
            if item.get('type') == 'function_call_output'][-1]


class Machines(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.state = self.root / 'test state é'
        self.args = ['--dotdir', win(self.state)]
        self.env = dict(os.environ, HOME=str(self.root), NO_PROXY='127.0.0.1')
        self.run_exe(*self.args, "-l", "0")
        self.ini = self.state / 'config.d' / '10-machine.ini'
        self.ini.parent.mkdir(mode=0o700)

    def run_exe(self, *args):
        proc = subprocess.run([*EXE, *args], cwd=self.root, env=self.env,
                              capture_output=True, timeout=50)
        self.assertEqual(proc.returncode, 0, (proc.stdout[-400:], proc.stderr[-600:]))
        return proc.stdout

    def calls(self, *calls):
        provider = FakeResponses()
        self.addCleanup(provider.close)
        private(self.state / 'config.ini', (
            '[agent]\nprovider=fixture\nmodel=host-model\nauto_update=false\n'
            'max_turn_retries=0\nread_agents_md=false\n[provider fixture]\n'
            f'base_url=http://127.0.0.1:{provider.port}\napi_key="irc-ui-secret"\n'
            'exact_token_count=false\n[tool]\ndefault_yield_ms=12000\n').encode())
        requests = []

        def respond(handler, request, sequence):
            index = len(requests)
            requests.append(request)
            if index < len(calls):
                body = provider.function_body(sequence, f'call-{index}', *calls[index])
            else:
                body = provider.response_body(sequence, 'fixture complete')
            provider.reply(handler, body.encode(), close_header=True)

        provider.runtime_handler = respond
        self.run_exe(*self.args, '--no-listen', '--no-client', '-e', '--', 'Check the fixture')
        self.assertFalse(provider.failure, provider.failure)
        self.assertEqual(len(requests), len(calls) + 1)
        self.tools = {tool.get('name') for tool in requests[0]['tools']}
        return requests[1:]

    def test_inventory(self):
        self.assertIn(b'native', self.run_exe('busybox', 'sh', '-c', 'echo native | grep native'))
        config = (b'[endpoint desk]\nhost=127.0.0.1\nuser=test\nvnc_port=5901\n'
                  b'[ipmi lab]\nhost=127.0.0.1\nuser=test\npassword=${LAB_FIXTURE_PASSWORD}\n')
        self.env['LAB_FIXTURE_PASSWORD'] = 'fixture-password'
        private(self.ini, config)
        blocked, shell = self.calls(('ipmi', dict(endpoint='lab', command=['power', 'cycle'])),
                                    ('exec_command', dict(command='echo native | grep native')))
        names = {'endpoints', 'ssh_exec', 'scp', 'ipmi', 'vnc', 'spice'}
        self.assertTrue(names <= self.tools, names - self.tools)
        self.assertFalse({'ssh_tunnel', 'route', 'wireguard'} & self.tools)
        self.assertIn('control disabled', output(blocked))
        self.assertIn('native', output(shell))
        _, live = self.calls(('endpoints', dict(action='set', endpoint='work', source='desk')),
                             ('endpoints', dict(action='list')))
        self.assertIn('work', json.loads(output(live))['endpoints'])
        self.assertEqual(self.ini.read_bytes(), config)
        private(self.ini, config + b'[remote]\nenabled=false\n')
        self.calls()
        self.assertFalse(names & self.tools)

    def test_vnc(self):
        self.desktop(False)

    def test_ssh_vnc(self):
        self.desktop(True)

    def desktop(self, secure):
        endpoint = 'lab' if secure else 'desk'
        password = self.state / (endpoint + '.vnc')
        private(password, b'fixture\r\n')
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0))
            sock.listen()
            sock.settimeout(12)
            port = f'vnc_port={sock.getsockname()[1]}\n'
            if secure:
                self.ssh(port)
            else:
                private(self.ini, ('[endpoint desk]\nhost=127.0.0.1\nuser=test\n'
                                   'vnc_direct=true\n' + port).encode())
            done = threading.Event()

            def serve():
                for action in ('screen', 'click'):
                    conn, _ = sock.accept()
                    conn.settimeout(10)
                    with conn, conn.makefile('rb') as r, conn.makefile('wb') as w:
                        vnc_fixture.Peer(r, w).run(action)
                done.set()

            threading.Thread(target=serve, daemon=True).start()
            screen, click = self.calls(('vnc', dict(endpoint=endpoint, action='screen')),
                                       ('vnc', dict(endpoint=endpoint, action='click', x=1, y=0)))
            self.assertIn('2x1 desktop', output(click))
            self.assertEqual(vnc_fixture.first_pixel_png(screen), (2, 1, b'\x12\x34\x56\xff'))
            self.assertTrue(done.wait(2))
            password.chmod(0o644)
            failed, = self.calls(('vnc', dict(endpoint=endpoint, action='connect')))
            self.assertIn('private', output(failed))

    def ssh(self, extra=''):
        if os.getuid() == 0:
            self.skipTest('run unprivileged')
        try:
            pwd.getpwuid(os.getuid())
        except KeyError:
            self.skipTest('test sshd needs an unprivileged passwd entry')
        server = ssh_fixture.Server(self, self.state)
        private(self.ini, (f'[endpoint lab]\nhost=127.0.0.1\nuser={server.user}\n'
                           f'port={server.port}\nidentity={win(server.identity)}\n{extra}').encode())
        return server

    def test_ssh(self):
        server = self.ssh()
        original = self.root / 'test bytes'
        copy = self.root / 'copy é'
        private(original, bytes(range(256)) * 300)
        remote = str(server.root / 'remote')
        run = ('ssh_exec', dict(endpoint='lab', command='printf hello'))
        reply, upload, download = self.calls(
            run, ('scp', dict(endpoint='lab', direction='upload', local=win(original),
                              remote=remote)),
            ('scp', dict(endpoint='lab', direction='download', local=win(copy), remote=remote)))
        self.assertIn('hello', output(reply))
        self.assertTrue(copy.exists(), (output(upload), output(download)))
        self.assertEqual(copy.read_bytes(), original.read_bytes())
        self.assertEqual(server.logins(), 3)
        server.pin('other')
        failed, = self.calls(run)
        self.assertIn('not pinned', output(failed))
        self.assertEqual(server.logins(), 3)

    @unittest.skipUnless(os.environ.get('SNAJPAGENT_TEST_QEMU'), 'set SNAJPAGENT_TEST_QEMU')
    def test_spice(self):
        with patch.object(sys, 'argv', [__file__, EXE[1]]):
            import test_spice
        port = ssh_fixture.port()
        test_spice.Console.boot(self, 'vm', port=port, media=True)
        folder = self.root / 'files'
        folder.mkdir()
        iso = self.root / 'test.iso'
        iso.write_bytes(bytes(16 * 2048 + 1) + b'CD001' + bytes(2042))
        screen, key, share, insert, state, unshare, eject = self.calls(
            ('spice', dict(action='connect', client='vm', socket=f'127.0.0.1:{port}')),
            ('spice', dict(action='key', client='vm', key='a')),
            ('spice', dict(action='share', client='vm', path=win(folder))),
            ('spice', dict(action='insert', client='vm', path=win(iso))),
            ('spice', dict(action='list')),
            ('spice', dict(action='unshare', client='vm')),
            ('spice', dict(action='eject', client='vm')))
        self.assertIn('read-only', output(share))
        self.assertIn('CD redirected', output(insert))
        entry, = json.loads(output(state))
        self.assertEqual((entry['folder'], entry['iso']), (win(folder), win(iso)))
        self.assertIn('withdrawn', output(unshare))
        self.assertIn('eject', output(eject))
        self.assertIn('VM vm +', str(output(screen)))
        self.assertEqual(len(list(test_spice.images(output(screen)))), 1)
        self.assertIn('input sent', output(key))

    def test_ipmi(self):
        try:
            # The standalone harnesses consume a binary argument on import.
            with patch.object(sys, 'argv', [__file__, EXE[1]]), patch.dict(os.environ):
                import ipmi_interop as bmc
        except ModuleNotFoundError as exc:
            if exc.name != 'pyghmi':
                raise
            self.skipTest(str(exc))
        bmc.setUpModule()
        self.env['LAB_FIXTURE_PASSWORD'] = bmc.PASSWORD
        private(self.ini, bmc.profile.encode())
        self.assertIn(b'off', self.run_exe('ipmi', *self.args, 'lab', 'power', 'status'))
        status, = self.calls(('ipmi', dict(endpoint='lab', command=['power', 'status'])))
        self.assertIn('off', output(status))
        self.assertNotIn(bmc.PASSWORD, str(status))
        password = self.state / 'controller password'
        private(password, (bmc.PASSWORD + '\r\n').encode())
        private(self.ini, bmc.profile.replace('${LAB_FIXTURE_PASSWORD}', win(password)).encode())
        self.assertIn(b'off', self.run_exe('ipmi', *self.args, 'lab', 'power', 'status'))
        password.chmod(0o644)
        failed, = self.calls(('ipmi', dict(endpoint='lab', command=['power', 'status'])))
        self.assertIn('password unavailable', output(failed))
        self.assertNotIn(bmc.PASSWORD, str(failed))
        private(self.ini, (bmc.profile + 'privilege=admin\ncontrol=true\n').encode())
        self.run_exe('ipmi', *self.args, 'lab', 'power', 'on')
        self.assertEqual(bmc.lab.power, 'on')
        self.run_exe('ipmi', *self.args, 'lab', 'chassis', 'bootdev', 'pxe')
        self.assertEqual(bmc.lab.boot, 'network')
        self.run_exe('ipmi', *self.args, 'lab', 'power', 'off')
        self.assertEqual(bmc.lab.power, 'off')
        private(self.ini, (bmc.profile + 'privilege=admin\nsol=true\n').encode())
        self.serial(bmc.lab)

    def serial(self, lab):
        # This peer negotiates a one-byte SOL payload. Exercise the console
        # rather than piping input, which the operator-only command rejects.
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        termios.tcsetwinsize(slave, (24, 120))
        proc = subprocess.Popen([*EXE, 'ipmi', *self.args, 'lab', 'sol', 'activate'],
                                cwd=self.root, env=dict(self.env, TERM='xterm-256color'),
                                stdin=slave, stdout=slave, stderr=slave)
        self.addCleanup(ssh_fixture.stop, proc)
        received = bytearray()

        def until(text):
            # Wine may reposition the cursor after every character.
            end = time.monotonic() + 12
            while time.monotonic() < end:
                if select.select([master], [], [], .2)[0]:
                    chunk = os.read(master, 16384)
                    if b'\x1b[6n' in chunk:
                        os.write(master, b'\x1b[1;1R')
                    received.extend(chunk)
                    plain = re.sub(rb'\x1b\[[0-9;?]*[a-zA-Z]', b'', received)
                    if text in plain.replace(b' ', b''):
                        return
                elif proc.poll() is not None:
                    break
            self.fail(f'No {text!r} from SOL, exit={proc.poll()}')

        until(b'forhelp]')
        time.sleep(.25)  # The controller banner precedes the switch to raw input.
        os.write(master, b'ping\r')
        self.assertTrue(lab.ready.wait(6), (proc.poll(), lab.received))
        lab.sol.send_data(b'console reply\r\n')
        until(b'consolereply')
        os.write(master, b'~.')
        self.assertEqual(proc.wait(8), 0)


if __name__ == '__main__':
    unittest.main()
