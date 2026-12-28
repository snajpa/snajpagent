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

    def test_create_submit_save_and_stop(self):
        self.send('resize', 26, 76, False)
        self.send('new', 'research')
        self.until(lambda: self.tabs[0][4] and self.tabs[0][1] == 'research')
        self.assertEqual(self.tabs[0][1], 'research')
        self.send('key', 'ihello from mobile\r')
        self.until(lambda: 'embedded-reply-marker' in self.visible_text())
        self.assertEqual(len(self.requests), 1)
        self.assertIn('hello from mobile', str(self.requests[0]))
        self.send('stop')
        self.assertEqual(self.proc.wait(timeout=8), 0)


if __name__ == '__main__':
    unittest.main()
