# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the process-free mobile engine with real app pipes and a local provider."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import test_vm_app as mobile
import tmux_terminal as harness


class Embedded(unittest.TestCase):
    start = mobile.Display.start
    send = mobile.Display.send
    close = mobile.Display.close
    until = mobile.Display.until

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.home = str(Path(root.name).resolve())
        self.provider = harness.FakeResponses()
        self.addCleanup(self.provider.close)
        self.requests = []

        def reply(handler, request, sequence):
            self.requests.append(request)
            self.provider.reply(handler, self.provider.response_body(
                sequence, 'embedded-reply-marker').encode(), close_header=True)

        self.provider.runtime_handler = reply
        config = Path(self.home) / 'config.ini'
        harness.write_irc_config(config, self.provider.port, 'host-model')
        config.chmod(0o600)
        env = patch.dict(os.environ, HOME=self.home, SNAJPAGENT_IRC_UI_KEY='irc-ui-secret')
        env.start()
        self.addCleanup(env.stop)
        self.start('-N', 'embedded')
        self.until(lambda: len(self.tabs) == 1)

    def visible_text(self):
        return '\n'.join(''.join(row[5::5]) for row in self.grid[6:])

    def test_phone_banner(self):
        self.send('resize', 24, 46, False)
        self.send('new', 'Notes')
        self.until(lambda: self.tabs[0][4])
        self.send('resize', 25, 46, False)
        self.until(lambda: self.grid[0] == 25)
        self.assertIn(' · ~ · ', self.visible_text())
        self.assertNotIn(self.home[:12], self.visible_text())

    def test_create_submit_save_and_stop(self):
        self.send('resize', 26, 76, False)
        self.send('new', 'research')
        self.until(lambda: self.tabs[0][4] and self.tabs[0][1] == 'research')
        self.assertEqual(self.tabs[0][1], 'research')
        self.send('new', 'would-split')
        self.send('resize', 25, 72, False)
        self.until(lambda: self.grid[:2] == [25, 72])
        self.assertEqual(len(self.tabs), 1)
        self.send('edit')
        self.send('edit')  # Tapping twice must not insert a literal i.
        self.send('key', 'hello from mobile\r')
        self.until(lambda: 'embedded-reply-marker' in self.visible_text())
        self.assertEqual(len(self.requests), 1)
        self.assertEqual(self.provider.requests[0]['latest'].strip(), 'hello from mobile')
        names = {t.get('name') for t in self.requests[0]['tools']}
        self.assertIn('read_file', names)
        self.assertFalse(names.intersection({'exec_command', 'running_commands', 'write_stdin',
                                             'set_command_shell', 'send_file', 'ssh_exec'}))
        session = self.tabs[0][3]
        workspace = self.workspace
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=8), 0)
        self.start('--resume', workspace)
        self.until(lambda: self.tabs[0][3] == session)
        self.assertFalse(self.tabs[0][4])
        self.send('resume', '0' * 32)
        self.send('resize', 30, 80, False)
        self.until(lambda: self.grid[:2] == [30, 80])
        self.assertFalse(self.tabs[0][4])
        self.send('resume', session)
        self.until(lambda: self.tabs[0][4] and self.tabs[0][1] == 'research')
        self.send('resize', 50, 80, False)
        self.until(lambda: self.grid[0] == 50)
        self.assertIn('embedded-reply-marker', self.visible_text())
        self.assertNotIn('--resume', self.visible_text())
        self.assertNotIn(self.home[:12], self.visible_text())
        self.send('key', 'isecond prompt\r')
        self.until(lambda: len(self.requests) == 2 and not self.tabs[0][5])
        self.assertIn('second prompt', str(self.requests[-1]))
        self.assertEqual(session, self.tabs[0][3])
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=8), 0)


if __name__ == '__main__':
    unittest.main()
