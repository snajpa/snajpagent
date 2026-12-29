# SPDX-License-Identifier: GPL-2.0-only
"""Private pipe used by the Android foreground service, without an SDK or tty."""
import http.client
import json
import re
import os
import select
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

import tmux_terminal as harness

BINARY = os.path.abspath(sys.argv.pop(1))


class Display(unittest.TestCase):
    def start(self, *args):
        self.proc = subprocess.Popen([BINARY, 'vm', '--internal-app', '--dotdir', self.home, *args],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, bufsize=0)
        self.buffer = b''
        self.header = None
        self.addCleanup(self.close, self.proc)

    def close(self, proc):
        if proc.poll() is None:
            proc.kill()
        proc.wait(timeout=5)
        for stream in (proc.stdin, proc.stdout, proc.stderr):
            stream.close()

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.home = root.name
        self.start('-N', 'app')

    def send(self, *request):
        self.proc.stdin.write(json.dumps(request).encode() + b'\n')

    def until(self, condition):
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            if b'\n' not in self.buffer:
                if not select.select([self.proc.stdout], [], [], .1)[0]:
                    continue
                chunk = self.proc.stdout.read(65536)
                if not chunk:
                    self.fail(self.proc.stderr.read())
                self.buffer += chunk
                continue
            frame, self.buffer = self.buffer.split(b'\n', 1)
            self.workspace, self.tabs, self.grid = json.loads(frame)
            header = (self.workspace, self.tabs, self.grid[:6])
            if len(self.grid) == 6:
                self.assertNotEqual(header, self.header, 'redundant empty app delta')
            self.header = header
            self.focus, = [tab[0] for tab in self.tabs if tab[2]]
            self.visible = self.grid[5].count(';')
            if condition():
                return
        self.fail('missing display update')

    def test_tab_geometry_and_restore(self):
        self.until(lambda: len(self.tabs) == 1)
        workspace = self.workspace
        self.assertTrue(workspace)
        self.send('key', ':help')  # A new tab must start in NORMAL, even mid-command.
        self.proc.stdin.write(b'["resize",32,')
        self.proc.stdin.write(b'54,false]\n["tab"]\n')
        self.until(lambda: len(self.tabs) == 2 and self.grid[:2] == [32, 54])
        self.assertEqual((self.focus, self.visible), (2, 1))
        self.send('key', ':workspaces\r')
        self.until(lambda: self.tabs[1][1] == 'workspaces')
        self.send('focus', 1)
        self.until(lambda: self.focus == 1)
        self.send('resize', 42, 154, True)
        self.until(lambda: self.visible == 2)
        self.assertEqual(len(self.grid[6:]), 42)
        # Tablet expansion changes the projection without changing grid size.
        ids = [t[0] for t in self.tabs]
        self.send('resize', 42, 154, False)
        self.until(lambda: self.visible == 1 and self.focus == 1)
        self.send('focus', 2)
        self.until(lambda: self.visible == 1 and self.focus == 2)
        self.send('resize', 42, 154, True)
        self.until(lambda: self.visible == 2 and self.focus == 2)
        self.assertEqual([t[0] for t in self.tabs], ids)
        self.send('resize', 23, 54, False)
        self.until(lambda: self.visible == 1)
        self.send('stop')
        self.assertEqual(self.proc.communicate(timeout=5), (b'', b''))
        self.assertEqual(self.proc.returncode, 0)
        self.start('--resume', workspace)
        self.until(lambda: self.workspace == workspace and len(self.tabs) == 2)
        self.send('resize', 42, 154, True)
        self.until(lambda: self.visible == 2)
        self.send('close')
        self.until(lambda: len(self.tabs) == 1)
        self.send('close')  # The menu cannot detach the workspace by closing its last tab.
        self.send('key', ':sessions\r')
        self.until(lambda: self.tabs[0][1] == 'sessions')
        self.send('key', ':qa\r')
        self.assertEqual(self.proc.wait(timeout=5), 0)

    def test_session_switcher(self):
        self.until(lambda: True)
        self.assertEqual(self.tabs[0][3:], ['', False, False, 0])
        self.send('new', 'plan | qa')  # Label, never an Ex command.
        self.until(lambda: self.tabs[0][1] == 'plan | qa' and self.tabs[0][4])
        first = self.tabs[0][3]
        self.assertRegex(first, r'^[0-9a-f]{32}$')
        self.send('new', 'investigate')
        self.until(lambda: len(self.tabs) == 2 and self.tabs[1][4])
        self.assertNotEqual(first, self.tabs[1][3])
        self.send('action', first, '/voice on')  # Stale focus.
        self.send('action', first, '/voice off|/exit')
        self.send('focus', 1)
        self.until(lambda: self.focus == 1)
        self.assertEqual(self.tabs[0][3:], [first, True, False, 0])
        self.send('action', first, '/voice off')
        self.send('close')
        self.until(lambda: len(self.tabs) == 1 and self.focus == 2)
        self.send('tab')  # All sessions after hiding an owner.
        self.until(lambda: len(self.tabs) == 2 and self.tabs[1][1] == 'sessions')
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=8), 0)

    def test_prompt_repaint(self):
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=5), 0)
        provider = harness.FakeResponses()
        self.addCleanup(provider.close)
        provider.runtime_handler = lambda h, r, s: provider.reply(
            h, provider.response_body(s, 'reply-marker').encode(), close_header=True)
        config = Path(self.home) / 'config.ini'
        harness.write_irc_config(config, provider.port, 'host-model')
        config.chmod(0o600)
        with patch.dict(os.environ, HOME=self.home, SNAJPAGENT_IRC_UI_KEY='irc-ui-secret'):
            self.start('-N', 'repaint')
        self.send('resize', 24, 64, False)
        self.send('new', 'Notes')
        self.until(lambda: self.tabs[0][4] and 'host-model' in str(self.grid[6:]))
        self.send('edit')
        self.send('edit')
        self.send('key', 'probe')
        self.until(lambda: 'probe' in str(self.grid[6:]))
        self.send('resize', 25, 64, False)
        self.until(lambda: self.grid[0] == 25)
        lines = [''] * self.grid[0]

        def reply():
            for row in self.grid[6:]:
                lines[row[0]] = ''.join(row[5::5])
            # Never publish just the erase between the old and new prompt.
            self.assertIn('host-model', ''.join(lines))
            return 'reply-marker' in ''.join(lines)

        reply()
        self.send('key', '\r')
        self.until(reply)
        self.assertEqual(provider.requests[0]['latest'].strip(), 'probe')
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=8), 0)

    def test_opt_in_web_mirror(self):
        self.until(lambda: True)
        self.send('resize', 28, 120, False)
        self.until(lambda: self.grid[:2] == [28, 120])
        self.send('key', ':web on 0\r')
        def link():
            lines = [''.join(row[5::5]) for row in self.grid[6:]]
            self.url = re.search(r'http://(127\.0\.0\.1:\d+)/#([^ ]+)', ''.join(lines))
            return self.url
        self.until(link)
        host, token = self.url.groups()
        web = http.client.HTTPConnection(host, timeout=4)
        self.addCleanup(web.close)
        web.request('POST', '/open', b'40 150', {'Origin': 'http://' + host,
                                                'Authorization': 'Bearer ' + token})
        stream = web.getresponse()
        self.addCleanup(stream.close)
        self.assertEqual(stream.status, 200)
        frame = stream.readline()
        self.assertNotIn(token.encode(), frame)
        self.assertEqual(json.loads(frame)[:2], [28, 120])
        self.send('key', ':web off\r:workspaces\r')
        self.until(lambda: self.tabs[0][1] == 'workspaces')
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=5), 0)

    def test_no_web_or_command_injection(self):
        self.until(lambda: True)
        self.send('focus', '1|qa')
        self.send('resize', -1, 2000000, True)
        self.send('key', ':workspaces\r')
        self.until(lambda: self.tabs[0][1] == 'workspaces')
        self.proc.stdin.close()
        self.assertEqual(self.proc.wait(timeout=5), 0)
        bad = subprocess.run([BINARY, 'vm', '--internal-app', '-w', '0'],
                             capture_output=True, timeout=3)
        self.assertNotEqual(bad.returncode, 0)


if __name__ == '__main__':
    unittest.main()
