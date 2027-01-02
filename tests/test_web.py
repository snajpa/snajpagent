# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the local terminal server with real PTYs and a disposable provider."""

import http.client
import json
import os
import re
import shlex
import signal
import socket
import select
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
from urllib.parse import urlsplit

import test_session_view as owners


class Terminal(unittest.TestCase):
    tls = None

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='web-')
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.state = self.home / 'state'
        self.state.mkdir(mode=0o700)
        self.env = dict(os.environ, HOME=str(self.home), TERM='dumb',
                        SNAJPAGENT_IRC_UI_KEY='irc-ui-secret')
        self.provider = owners.harness.FakeResponses()
        self.addCleanup(self.provider.close)
        self.provider.runtime_handler = lambda h, r, s: self.provider.reply(
            h, self.provider.response_body(s, 'Local test answer.').encode(), close_header=True)
        owners.harness.write_irc_config(self.state / 'config.ini', self.provider.port, 'host-model')
        self.addCleanup(self.stop_owners)

    def stop_owners(self):
        for path in self.state.glob('sessions/*/view.sock'):
            peer = owners.View(path.parent)
            try:
                peer.bind()
                peer.send(type='quit', generation=peer.generation)
                peer.until('exit')
            finally:
                peer.close()

    def start(self, *args):
        process = subprocess.Popen([owners.BINARY, *args, '--dotdir', self.state],
                                   cwd=self.home, env=self.env, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.process = process
        self.addCleanup(self.stop, process)
        self.assertTrue(select.select([process.stdout], [], [], 5)[0])
        self.assertIn(b'private', process.stdout.readline())
        self.url = process.stdout.readline().decode().strip()
        self.link(self.url)

    def link(self, link):
        url = urlsplit(link)
        self.assertEqual((url.scheme, url.hostname),
                         ('https' if self.tls else 'http', getattr(self, 'listen_address', '127.0.0.1')))
        self.host = url.netloc
        self.headers = {'Origin': url.scheme + '://' + self.host, 'Authorization': 'Bearer ' + url.fragment}

    def stop(self, process):
        if process.poll() is None:
            process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            raise
        finally:
            process.stdout.close()
            process.stderr.close()

    def request(self, path, body=b'', status=200, headers=None, method='POST'):
        connection = (http.client.HTTPSConnection(self.host, timeout=6, context=self.tls)
                      if self.tls else http.client.HTTPConnection(self.host, timeout=6))
        self.addCleanup(connection.close)
        connection.request(method, path, body, self.headers if headers is None else headers)
        response = connection.getresponse()
        self.addCleanup(response.close)
        self.assertEqual(response.status, status, path)
        return response

    def connect(self, vm, size=b'24 100'):
        self.stream = self.request('/open', size)
        self.assertEqual(self.stream.getheader('X-Vim'), '1' if vm else '0')
        self.headers['X-View'] = self.stream.getheader('X-View')
        self.screen = []

    def wait(self, needle, rows=None, keep=None):
        def matched():
            return needle in '\n'.join(self.screen) and (rows is None or len(self.screen) == rows)

        if matched():
            return
        until = time.monotonic() + 8
        while time.monotonic() < until:
            data = self.stream.readline()
            self.assertTrue(data, f'early EOF waiting for {needle}')
            height, width, y, x, mouse, panes, *lines = json.loads(data)
            if height != len(self.screen):
                self.screen = [''] * height
                self.runs = [()] * height
            for row, *runs in lines:
                self.screen[row] = ''.join(runs[4::5])
                self.runs[row] = runs
            if keep:
                self.assertIn(keep, '\n'.join(self.screen))
            if matched():
                return
        self.fail(f'missing {needle}: {self.screen}')


class WebTests(Terminal):
    def test_rollout_prompt_color_matches_single_session(self):
        config = self.state / 'config.ini'
        original = config.read_text()
        for color in ('always', 'never'):
            config.write_text(original.replace('color = never', f'color = {color}'))
            styles = []
            for vm in (False, True):
                name = f'parity-{color}-{vm}'
                self.start(*(['vm'] if vm else []), '-w', '-N', name)
                self.connect(vm)
                if vm:
                    self.wait('New session')
                    self.request('/input', f':new {name}\r'.encode())
                    self.wait('INSERT')
                self.wait('›')
                self.request('/input', b'parity-draft')
                self.wait('› parity-draft')
                row = next(r for r in self.runs if '› parity-draft' in ''.join(r[4::5]))
                i = next(i for i in range(0, len(row), 5) if '›' in row[i + 4])
                styles.append(tuple(row[i + 1:i + 4]))
                self.stop(self.process)
            self.assertEqual(styles[0], styles[1])
            self.assertEqual(bool(styles[0][1]), color == 'always')

    def test_interactive_only(self):
        for args in (('-w', '-e'), ('-w', '-l'), ('-w', 'login'), ('-w', 'mcp'),
                     ('vm', '-w', '-l'), ('vm', '-wrong=3210'), ('-w', '65536'),
                     ('-w', '0.0.0.0:8010'), ('vm', '--web='), ('vm', '-w', '--no-web'),
                     ('--no-web', '-w', '--resume'), ('--no-web', '-e'), ('vm', '--no-web', '-l'), ('--web', '-w'), ('vm', '-w', '-w')):
            with self.subTest(args=args):
                p = subprocess.run([owners.BINARY, *args], env=self.env, cwd=self.home,
                                   capture_output=True, timeout=5)
                self.assertEqual(p.returncode, 2)
                self.assertNotIn(b'http://127.', p.stdout)

    def test_launch_contract(self):
        self.start('vm', '-w')
        page = self.request('/', method='GET', headers={})
        self.assertEqual(page.getheader('Cache-Control'), 'no-store')
        self.assertIn("frame-ancestors 'none'", page.getheader('Content-Security-Policy'))
        self.assertIn(b'/terminal.js', page.read())
        self.request('/open', b'24 80', 403, headers={})
        self.request('/open', b'24 80', 403, headers=dict(self.headers, Origin='null'))
        self.request('/open', b'24 80', 403, headers=dict(self.headers, Host='localhost'))
        self.request('/open', b'0 0', 400)
        self.assertFalse((self.state / 'workspaces').exists())
        self.process.terminate()
        self.assertEqual(self.process.wait(timeout=4), 0)

    def test_workspace_reloads_without_restarting(self):
        self.start('vm', '-N', 'lab', '--web')
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':new\r')
        self.wait('INSERT')
        self.request('/input', b'Draft\x1b[27u:vsplit\r')
        self.wait('│')
        self.wait('NORMAL')
        first = self.headers.copy()
        self.request('/size', b'31 110')
        self.wait('Draft', 31)
        self.connect(True, b'31 110')
        self.wait('Draft')
        self.request('/input', b':help\r', 409, headers=first)
        self.assertEqual(len(list(self.state.glob('sessions/*/view.sock'))), 1)
        self.request('/input', b':wqa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_font_size_is_a_browser_display_control(self):
        self.start('vm', '-w')
        self.connect(True)
        self.wait('New session')
        for command, size in [('fontsize', 0), ('fontsize=11', 11), ('fontsize 15', 15)]:
            self.request('/input', f':set {command}\r'.encode())
            for _ in range(10):
                frame = json.loads(self.stream.readline())
                if isinstance(frame, dict):
                    break
            self.assertEqual(frame, {'fontsize': size})
        self.request('/input', b':set fontsize=49; split\r')
        self.wait('Use :set fontsize')
        self.assertNotIn('─', ''.join(self.screen))
        self.assertFalse(self.provider.requests)
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_slow_workspace_display_keeps_the_delta_base(self):
        self.start('vm', '-w')
        # A dense grid of horizontal rules makes one large display write.
        # Stop reading mid-frame, then edit just the command line. Even if
        # the kernel buffers the whole write, the edit must stay a delta.
        self.connect(True, b'320 3200')
        self.wait('New session')
        splits = ''.join(f'focus {i};split;' for level in range(6)
                         for i in range(1, 2 ** level + 1))
        self.request('/input', f':{splits}wincmd =\r'.encode())
        # Skip any outstanding small updates to the original session list.
        for _ in range(10):
            prefix = self.stream.readline(2048)
            if not prefix.endswith(b'\n'):
                break
        self.assertNotIn(b'\n', prefix)
        self.request('/input', b':edit-during-paint')
        frame = json.loads(prefix + self.stream.readline())
        self.assertEqual(frame[5].count(';'), 64)
        for _ in range(10):
            delta = self.stream.readline()
            self.assertTrue(delta)
            if b'edit-during-paint' in delta:
                break
        self.assertIn(b'edit-during-paint', delta)
        self.assertLess(len(json.loads(delta)[6:]), 320)
        self.request('/input', b'\x1b[27u:qa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_focus_recolors_existing_split_cells(self):
        config = self.state / 'config.ini'
        config.write_text(config.read_text().replace('color = never', 'color = always'))
        self.start('vm', '-w')
        self.connect(True, b'32 160')
        self.wait('New session')
        self.request('/input', b':vsplit\r')
        self.wait('│')
        self.assertIn('▶', ''.join(self.screen))
        self.request('/input', b':split\r')
        self.wait('▼')

        def dividers(row):
            runs = self.runs[row]
            return [(runs[i + 2], runs[i + 4]) for i in range(0, len(runs), 5)
                    if runs[i + 4] in ('│', '▶', '◀')]

        self.assertEqual(dividers(1), [(7, '│')])  # dim cyan
        self.assertEqual(dividers(28), [(4, '│')])  # bold yellow
        self.request('/input', b'\x17h')
        self.wait('◀')
        self.assertEqual(dividers(1), [(4, '│')])
        self.assertEqual(dividers(28), [(4, '│')])
        self.assertNotIn('▼', ''.join(self.screen))
        self.request('/input', b':qa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_ctrl_d_stops_only_the_session_in_the_editing_pane(self):
        self.start('vm', '-w')
        self.connect(True, b'24 140')
        self.wait('New session')
        self.request('/input', b':new first\r')
        self.wait('INSERT')
        self.request('/input', b'other-draft\x1b[27u:vsplit; new second\r')
        self.wait('│')
        self.wait('INSERT')
        self.request('/input', b'close-me')
        self.wait('close-me')
        self.request('/input', b'\x15\x04')
        self.wait('Session stopped', keep='other-draft')
        self.request('/input', b'i-still-editing')
        self.wait('other-draft-still-editing')
        self.assertNotIn('│', ''.join(self.screen))
        self.assertEqual(len(list(self.state.glob('sessions/*/view.sock'))), 1)
        self.assertFalse(self.provider.requests)
        self.request('/input', b'\x1b[27u:wqa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_all_preserves_drafts_and_deduplicates_sessions(self):
        self.start('vm', '-N', 'batch', '-w')
        self.connect(True, b'32 160')
        self.wait('New session')
        self.request('/input', b':new first\r')
        self.wait('INSERT')
        self.request('/input', b'first-unsent\x1b[27u:vsplit\r')
        self.wait('NORMAL')
        self.request('/input', b':vsplit; new second\r')
        self.wait('INSERT')
        self.request('/input', b'second-unsent\x1b[27u:all /model none\r')
        self.wait(':all [2] command completed', keep='first-unsent')
        self.assertIn('command completed', self.screen[-1])
        self.assertIn('second-unsent', '\n'.join(self.screen[:-1]))
        wanted = {p.parent.name[:8] for p in self.state.glob('sessions/*/view.sock')}
        self.assertEqual(len(wanted), 2)
        for n in (1, 2):
            self.request('/input', b':all?\r')
            self.wait(f':all [{n}/2]', keep='first-unsent')
            self.assertIn('command completed', self.screen[-1])
            wanted.remove(self.screen[-1].split('] ')[1].split()[0])
        self.assertFalse(wanted)
        self.request('/input', b':all\r')
        self.wait(':all [2]')
        self.request('/input', b'\x1b[200~first line\nsecond line\x1b[201~')
        self.wait('second line')
        self.request('/input', b'\r')
        self.wait(':all [2] discarded: model none', keep='second-unsent')
        self.request('/input', b':wqa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_all_terminal_cancel_and_results(self):
        child = self.tty('-N', 'batch-tty')
        child.command('new terminal-owner')
        child.painted_until(b'INSERT')
        child.write(b'terminal-unsent\x1b[27u:all\rcancel-me')
        child.painted_until(b':all [1] cancel-me')
        child.write(b'\x1b[27u:all /model none\r')
        child.painted_until(b'command completed')
        child.write(b':all?\r')
        child.painted_until(b':all [1/1]')
        child.write(b'i-continued')
        child.painted_until(b'terminal-unsent-continued')
        self.assertFalse(self.provider.requests)
        child.write(b'\x1b[27u')
        child.command('wqa!')

    def test_hosted_room_rollout_restores_prompt(self):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            port = listener.getsockname()[1]
        config = self.state / 'config.ini'
        with config.open('a') as out:
            out.write(f'\n[irc]\nlisten = 127.0.0.1:{port}\nroom_name = lab\n')
        self.start('vm', '-w')
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':new host\r')
        self.wait('INSERT')
        self.request('/input', b'/chat\r')
        self.wait('#lab')
        self.request('/input', b'/rollout\r')
        self.wait('── rollout ──')
        self.request('/input', b'after-switch')
        self.wait('› after-switch')
        self.request('/input', b'\r')
        self.wait('Local test answer.')
        self.request('/input', b'\x1b[27u:wqa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def tty(self, *args):
        import test_vm_frontend as vm
        vm.BINARY = owners.BINARY
        child = vm.Terminal(self.home, args, extra_env=dict(self.env, TERM='xterm-256color'))
        self.addCleanup(child.close)
        child.until(b'sessions')
        return child

    def test_resume_remembers_web(self):
        self.tty('-N', 'lab').finish()
        port = None
        for selector in (('-w', '--resume', 'lab'), ('--last',), ('-w', '--resume', 'lab')):
            self.start('vm', *selector)
            self.connect(True)
            self.wait('New session')
            self.request('/input', b':qa\r')
            self.assertEqual(self.process.wait(timeout=8), 0)
            saved, = self.state.glob('workspaces/*/workspace.json')
            self.assertNotIn(urlsplit(self.url).fragment, saved.read_text())
            port = port or urlsplit(self.url).port
            self.assertEqual(json.loads(saved.read_text())['state']['web'], port)
            self.assertEqual(urlsplit(self.url).port, port)
        self.tty('--no-web', '--resume', 'lab').finish()
        self.assertNotIn('web', json.loads(saved.read_text())['state'])
        child = self.tty('--last')
        child.command('web')
        child.painted_until(b'Web off')
        child.finish()

    def test_live_workspace_web(self):
        child = self.tty('-N', 'live')
        child.write(b':we\t on\r')
        child.repaint_until(b'http://127.')
        url = re.search(rb'http://127.0.0.1:\d+/#\w{32}', child.output)[0].decode()
        self.link(url)
        self.connect(True)
        self.wait('New session')
        child.command('set fontsize=11')
        child.painted_until(b'Use :set fontsize in the browser')
        self.request('/input', b':vsplit\r')
        self.wait('│')
        child.painted_until('│'.encode())
        self.assertNotIn(url, ''.join(self.screen))
        child.command('web off')
        child.painted_until(b'Web off')
        with self.assertRaises(OSError):
            socket.create_connection(('127.0.0.1', urlsplit(url).port), timeout=1).close()
        child.command('web on')
        child.repaint_until(b'http://127.')
        self.assertNotIn(url.encode(), child.output)
        child.finish()
        self.start('vm', '--last')
        self.connect(True)
        self.wait('│')
        self.request('/input', b':web off\r')
        self.assertEqual(self.process.wait(timeout=8), 0)
        self.tty('--last').finish()

    def test_only_latest_display_can_resume_same_workspace(self):
        self.start('vm', '-w', '-N', 'first')
        self.connect(True)
        self.wait('New session')
        replaced = self.stream.getheader('X-Return')
        self.connect(True)
        self.wait('New session')
        current = self.stream.getheader('X-Return')
        port = urlsplit(self.url).port
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)
        path, = self.state.glob('workspaces/*/web.resume')
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        for secret in (urlsplit(self.url).fragment, current[64:]):
            self.assertNotIn(secret, path.read_text())

        def auth(value):
            return dict(self.headers, Authorization='Bearer ' + value)

        self.start('vm', '-w', str(port), '-N', 'other')
        self.request('/probe', status=403, headers=auth(current[:32]))
        self.request('/resume', b'24 100', 403, headers=auth(current[64:]))
        self.stop(self.process)
        self.start('vm', '--resume', 'first')
        self.request('/probe', status=403, headers=auth(replaced[:32]))
        self.request('/resume', b'24 100', 403, headers=auth(replaced[64:]))
        self.request('/probe', status=403, headers=dict(auth(current[:32]), Origin='null'))
        probe = self.request('/probe', headers=auth(current[:32]))
        self.assertEqual(probe.read().decode(), current[32:64])
        self.connect(True)
        self.wait('New session')
        self.request('/resume', b'24 100', 403, headers=auth(current[64:]))
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_scroll_burst_reverses_at_edge_and_rejects_partial_updates(self):
        answer = ''.join(f'line-{n:03} more text\n' for n in range(60)) + 'end-marker'
        self.provider.runtime_handler = lambda h, r, s: self.provider.reply(
            h, self.provider.response_body(s, answer).encode(), close_header=True)
        self.start('-w')
        self.connect(False, b'12 100')
        self.wait('›')
        self.request('/input', b'scroll me\r')
        self.wait('end-marker')
        self.request('/scroll', b'-65535,65535')
        self.wait('line-000')
        self.request('/scroll', b'-65535,', 400)
        self.request('/scroll', b'-65535' + b',0' * 256, 400)
        self.request('/scroll', b'-3')
        self.wait('line-008')
        self.request('/scroll', b'65535,-65535')
        self.wait('end-marker')
        self.request('/input', b'/exit\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_single_overrides_and_terminal_preference(self):
        import test_vm_frontend as vm
        vm.BINARY = owners.BINARY
        self.start('-w', '-N', 'one')
        self.connect(False)
        self.wait('›')
        path, = self.state.glob('sessions/*/view.sock')
        sid = path.parent.name
        port = urlsplit(self.url).port
        self.interrupt(sid)
        self.start('-w', '--resume', '-N', 'one')
        self.assertEqual(urlsplit(self.url).port, port)
        self.connect(False)
        self.wait('›')
        self.interrupt(sid)
        with socket.socket() as busy:
            busy.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            busy.bind(('127.0.0.1', port))
            busy.listen()
            result = subprocess.run([owners.BINARY, '--dotdir', self.state, '--resume', sid],
                                    env=self.env, cwd=self.home, capture_output=True, timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b'-w 0 or --no-web', result.stderr)
            self.start('--last', '-w', '0')
            self.assertNotEqual(urlsplit(self.url).port, port)
            self.connect(False)
            self.wait('›')
            self.interrupt(sid)
        for options in (['--no-web'], []):
            child = vm.Terminal(self.home, [*options, '--resume', sid], subcommand=None,
                                extra_env=dict(self.env, TERM='xterm-256color'))
            self.addCleanup(child.close)
            child.until(b'Attached session')
            child.write(b'/session detach\r')
            child.wait_exit()
            self.assertEqual(child.process.returncode, 0)
            self.assertFalse((path.parent / 'web.resume').exists())

    def test_listen_and_rotate(self):
        with socket.socket() as reserved:
            reserved.bind(('127.0.0.1', 0))
            port = reserved.getsockname()[1]
        for args in (('-w', f'127.0.0.1:{port}', '-N', 'fixed'), ('--last',)):
            self.start('vm', *args)
            self.assertEqual(urlsplit(self.url).port, port)
            if args == ('--last',):
                self.request('/open', b'24 100', 403, headers=old)
            self.connect(True)
            old = self.headers
            self.wait('New session')
            self.request('/input', b':qa\r')
            self.assertEqual(self.process.wait(timeout=8), 0)
        self.start('-w', str(port), '-N', 'standalone')
        self.assertEqual(urlsplit(self.url).port, port)
        self.connect(False)
        self.wait('›')
        self.request('/input', b'/exit\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_explicit_ipv4_listener(self):
        address = os.environ.get('SNAJPAGENT_TEST_IPV4', '127.0.0.2')
        with socket.socket() as probe:
            try:
                probe.bind((address, 0))
            except OSError:
                if 'SNAJPAGENT_TEST_IPV4' in os.environ:
                    raise
                self.skipTest(f'{address} is not assigned on this host')
        self.listen_address = address
        self.start('vm', '-w', f'{address}:0', '-N', 'address')
        initial = self.url
        self.request('/open', b'24 100', 403,
                     headers={**self.headers, 'Host': '127.0.0.1:' + str(urlsplit(initial).port)})
        self.request('/open', b'24 100', 403,
                     headers={**self.headers, 'Authorization': 'Bearer invalid'})
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)
        self.start('vm', '--resume', 'address')
        self.assertEqual(urlsplit(self.url).netloc, urlsplit(initial).netloc)
        self.request('/open', b'24 100', 403,
                     headers={**self.headers, 'Authorization': 'Bearer ' + urlsplit(initial).fragment})
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_live_listen(self):
        child = self.tty('-N', 'ports')
        with socket.socket() as busy:
            busy.bind(('127.0.0.1', 0))
            busy.listen()
            port = busy.getsockname()[1]
            child.command(f'web on {port}')
            child.painted_until(b'Cannot start web server')
        child.command(f'web on localhost:{port}')
        child.repaint_until(f'http://127.0.0.1:{port}/#'.encode())
        child.finish()
        self.start('vm', '--last')
        self.assertEqual(urlsplit(self.url).port, port)
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':qa\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def interrupt(self, sid, vm=False, colored=False):
        self.process.send_signal(signal.SIGINT)
        status = self.process.wait(timeout=8)
        output = self.process.stderr.read().decode().strip()
        kind = 'workspace' if vm else 'session'
        header = f'• You can resume this {kind} with the following command:'
        if colored:
            header = '\x1b[1;32m' + header + '\x1b[0m'
        self.assertEqual(output.splitlines()[:1], [header], output)
        self.assertEqual(len(output.splitlines()), 2)
        command = shlex.split(output.splitlines()[1])
        self.assertEqual(command, [str(owners.BINARY)] + (['vm'] if vm else []) +
                         ['--dotdir', str(self.state), '--resume', sid])
        self.assertEqual(status, 0)
        return command

    def test_interrupt_single_and_reattach(self):
        self.start('-w', '-N', 'one', '--color=always')
        self.connect(False)
        self.wait('›')
        path, = self.state.glob('sessions/*/view.sock')
        sid = path.parent.name
        host, old = self.host, self.headers
        command = self.interrupt(sid, colored=True)
        self.start(*command[-2:])
        self.assertEqual(self.host, host)
        self.request('/open', b'24 100', 403, headers=old)
        self.connect(False)
        self.wait('›')
        self.interrupt(sid)
        self.assertEqual(list(self.state.glob('sessions/*/view.sock')), [path])

    def test_interrupt_configured_color(self):
        config = self.state / 'config.ini'
        config.write_text(config.read_text().replace('color = never', 'color = always'))
        self.start('-w', '-N', 'colored')
        self.connect(False)
        self.wait('›')
        path, = self.state.glob('sessions/*/view.sock')
        self.interrupt(path.parent.name, colored=True)

    def test_interrupt_after_switch(self):
        self.start('-w', '-N', 'destination')
        self.connect(False)
        self.wait('›')
        path, = self.state.glob('sessions/*/view.sock')
        sid = path.parent.name
        self.request('/input', b'/s d\r')
        self.assertEqual(self.process.wait(timeout=8), 0)
        self.start('-w', '-N', 'source')
        self.connect(False)
        self.wait('›')
        self.request('/input', f'/session attach {sid}\r'.encode())
        self.wait('Attached session')
        self.interrupt(sid)

    def test_interrupt_saved_workspace(self):
        self.start('vm', '-w', '-N', 'lab')
        self.connect(True)
        self.wait('New session')
        path, = self.state.glob('workspaces/*/workspace.json')
        command = self.interrupt(path.parent.name, vm=True)
        self.start('vm', *command[-2:])
        # The workspace already exists, even before a browser reconnects.
        self.interrupt(path.parent.name, vm=True)

    def test_interrupt_before_reconnect_remembers_selected_port(self):
        for vm in (False, True):
            with self.subTest(vm=vm):
                prefix = ['vm'] if vm else []
                self.start(*prefix, '-w', '-N', 'early')
                self.connect(vm)
                self.wait('New session' if vm else '›')
                target, = self.state.glob('workspaces/*/workspace.json' if vm
                                          else 'sessions/*/view.sock')
                sid = target.parent.name
                self.interrupt(sid, vm=vm)
                self.start(*prefix, '--resume', sid, '-w', '0')
                host = self.host
                self.interrupt(sid, vm=vm)
                self.start(*prefix, '--resume', sid)
                self.assertEqual(self.host, host)
                self.interrupt(sid, vm=vm)

    def test_empty_stored_session_resume_without_summary(self):
        self.start('-w', '-N', 'stored')
        self.connect(False)
        self.wait('›')
        path, = self.state.glob('sessions/*/view.sock')
        self.request('/input', b'/exit\r')
        self.assertEqual(self.process.wait(timeout=8), 0)
        self.start('--resume', path.parent.name)
        self.connect(False)
        self.wait('›')
        self.assertNotIn('history: 0 shown', '\n'.join(self.screen))
        self.request('/input', b'/history 0\r')
        self.wait('history: 0 shown')

    def test_interrupt_before_session_creation(self):
        self.start('-w')
        self.process.send_signal(signal.SIGINT)
        self.assertEqual(self.process.wait(timeout=4), 0)
        self.assertNotIn(b'You can resume', self.process.stderr.read())

    def test_workspace_stream_keeps_the_input_line(self):
        import threading
        ready = threading.Event()
        provider = self.provider

        def stream(handler, request, sequence):
            if not ready.wait(4):
                return
            parts = [f'line-{n:03} with **text** and `code`\n' for n in range(60)] + ['finished']
            text = ''.join(parts)

            def delta(value):
                return provider.event('response.output_text.delta', {
                    'item_id': f'msg_irc_ui_{sequence}', 'output_index': 0,
                    'content_index': 0, 'delta': value})

            start, end = provider.response_body(sequence, text).split(delta(text))
            handler.send_response(200)
            handler.send_header('Content-Type', 'text/event-stream')
            handler.send_header('Connection', 'close')
            handler.end_headers()
            handler.wfile.write(start.encode())
            for part in parts:
                handler.wfile.write(delta(part).encode())
                time.sleep(.01)
            handler.wfile.write(end.encode())
            handler.close_connection = True

        self.provider.runtime_handler = stream
        self.start('vm', '-w')
        self.connect(True)
        self.wait('New session')
        self.request('/input', b':new\r')
        self.wait('INSERT')
        self.request('/input', b'question\r')
        self.wait('question')
        self.request('/input', b'draft-kept')
        self.wait('draft-kept')
        ready.set()
        self.wait('finished', keep='draft-kept')
        self.request('/input', b'\x1b[27u:wqa!\r')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_single_session_and_prompt(self):
        self.start('-w', '-N', 'one')
        self.connect(False)
        self.wait('›')
        self.request('/input', 'Hello, svět!\r'.encode())
        self.wait('Local test answer.')
        self.request('/input', b'/exit\r')
        self.assertEqual(self.process.wait(timeout=8), 0)


if __name__ == '__main__':
    unittest.main()
