# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the local terminal server with real PTYs and a disposable provider."""

import http.client
import json
import os
import select
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
from urllib.parse import urlsplit

import test_session_view as owners


class Terminal(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='web-')
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.state = self.home / 's'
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
        url = urlsplit(self.url)
        self.assertEqual((url.scheme, url.hostname), ('http', '127.0.0.1'))
        self.host = url.netloc
        self.headers = {'Origin': 'http://' + self.host, 'Authorization': 'Bearer ' + url.fragment}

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
        connection = http.client.HTTPConnection(self.host, timeout=6)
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

    def wait(self, needle, rows=None):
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
            for row, *runs in lines:
                self.screen[row] = ''.join(runs[4::5])
            if matched():
                return
        self.fail(f'missing {needle}: {self.screen}')


class WebTests(Terminal):
    def test_interactive_only(self):
        for args in (('-w', '-e'), ('-w', '-l'), ('-w', 'login'), ('-w', 'mcp'),
                     ('vm', '-w', '-l'), ('--web', '-w'), ('vm', '-w', '-w')):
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
        self.request('/input', b':qa!\r')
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
