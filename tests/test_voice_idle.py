#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fresh voice steering must wake the real idle owner, not resume its paused goal."""

import json
import os
import pty
import re
import select
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

import tmux_terminal as harness
from store_history import journal_paths, read_events

BINARY = Path(sys.argv.pop(1)).resolve()
ANSWER = 'The synthetic clock is paused; this is the requested status.'


class IdleVoiceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='snag-voice-idle-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.provider = harness.FakeResponses()
        self.addCleanup(self.provider.close)
        self.provider.runtime_handler = lambda handler, request, sequence: self.provider.reply(
            handler, self.provider.response_body(sequence, ANSWER).encode(), close_header=True)
        self.config = self.root / 'config.ini'
        harness.write_irc_config(self.config, self.provider.port, 'host-model')
        self.output = bytearray()

    def start(self, mode):
        master, slave = pty.openpty()
        self.master = master
        self.addCleanup(os.close, master)
        env = os.environ | {'TERM': 'xterm-256color', 'SNAJPAGENT_IRC_UI_KEY': 'irc-ui-secret'}
        try:
            self.child = subprocess.Popen(
                [str(BINARY), '--idle-voice-owner', str(self.config),
                 str(self.root / 'state'), mode], stdin=slave, stdout=slave, stderr=slave, env=env)
        finally:
            os.close(slave)
        self.addCleanup(self.stop)
        self.until(b'IDLE_SESSION')

    def stop(self):
        if self.child.poll() is None:
            self.child.terminate()
            try:
                self.child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.child.kill()
                self.child.wait(timeout=3)

    def pump(self, duration):
        end = time.monotonic() + duration
        while time.monotonic() < end:
            delay = max(0, min(.05, end - time.monotonic()))
            ready, _, _ = select.select([self.master], [], [], delay)
            if ready:
                try:
                    chunk = os.read(self.master, 65536)
                except OSError:
                    break
                if not chunk:
                    break
                self.output.extend(chunk)

    def until(self, marker):
        end = time.monotonic() + 8
        while marker not in self.output and time.monotonic() < end:
            self.pump(.05)
            if self.child.poll() is not None:
                break
        self.assertIn(marker, self.output, self.output.decode(errors='replace')[-3000:])

    def finish(self):
        os.write(self.master, b'/exit\r')
        self.until(b'IDLE_RESULT')
        self.pump(.1)
        self.assertEqual(self.child.wait(timeout=3), 0)
        self.assertIsNone(self.provider.failure)
        journal, = journal_paths(self.root / 'state')
        return read_events(journal)

    def wait_event(self, kind):
        end = time.monotonic() + 8
        while time.monotonic() < end:
            self.pump(.05)
            paths = journal_paths(self.root / 'state')
            if paths and any(e['type'] == kind for e in read_events(paths[0])):
                return
            if self.child.poll() is not None:
                break
        self.fail(f'{kind} missing: {self.output.decode(errors="replace")[-2000:]}')

    def test_fresh_voice_steering_dispatches_while_goal_stays_paused(self):
        self.start('paused-input')
        self.wait_event('turn_completed')
        self.until(b'idle: goal paused')
        self.pump(.3)
        events = self.finish()
        self.assertEqual(len(self.provider.requests), 1)
        request = self.provider.requests[0]['body']
        self.assertIn("So what's the status?", json.dumps(request['input']))
        self.assertEqual(sum(e['type'] == 'steering_added' for e in events), 1)
        self.assertEqual(sum(e['type'] == 'input_admitted' for e in events), 1)
        self.assertEqual(sum(e['type'] == 'response_started' for e in events), 1)
        self.assertEqual(sum(e['type'] == 'turn_completed' for e in events), 1)
        self.assertFalse(any(e['type'] == 'goal_resumed' for e in events))
        results = [e['data']['event'] for e in events if e['type'] == 'voice_event'
                   and e['data']['event'].get('type') == 'voice_result']
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0]['call_id'], 'fresh-idle-call')
        self.assertEqual(results[0]['status'], 'completed')
        self.assertIn(ANSWER, results[0]['text'])
        self.assertIn(b'steering=0 goal=2 active=0', self.output)

    def test_saved_voice_steering_dispatches_after_another_resume(self):
        self.start('paused-restored-input')
        self.wait_event('turn_completed')
        self.until(b'idle: goal paused')
        self.pump(.3)
        events = self.finish()
        self.assertEqual(len(self.provider.requests), 1)
        self.assertIn("So what's the status?", json.dumps(self.provider.requests[0]['body']))
        self.assertEqual(sum(e['type'] == 'steering_added' for e in events), 1)
        self.assertEqual(sum(e['type'] == 'input_admitted' for e in events), 1)
        self.assertEqual(sum(e['type'] == 'turn_completed' for e in events), 1)
        self.assertFalse(any(e['type'] == 'goal_resumed' for e in events))
        self.assertIn(b'steering=0 goal=2 active=0', self.output)

    def test_already_admitted_steering_is_not_replayed_for_a_paused_goal(self):
        self.start('paused-restored-admitted')
        self.until(b'Retained turn is idle because its goal is paused or blocked.')
        self.pump(.3)
        events = self.finish()
        self.assertEqual(self.provider.requests, [])
        self.assertEqual(sum(e['type'] == 'input_admitted' for e in events), 1)
        self.assertFalse(any(e['type'] in ('response_started', 'goal_resumed') for e in events))
        self.assertIn(b'steering=1 goal=2 active=1', self.output)

    def test_paused_retained_turn_without_fresh_input_stays_idle_and_explains_why(self):
        self.start('paused-idle')
        self.until(b'Retained turn is idle because its goal is paused or blocked.')
        self.pump(.3)
        events = self.finish()
        self.assertEqual(self.provider.requests, [])
        self.assertFalse(any(e['type'] in ('input_admitted', 'response_started', 'goal_resumed')
                             for e in events))
        self.assertIn(b'steering=0 goal=2 active=1', self.output)
        initial = re.search(rb'IDLE_VOICE_INITIAL ([^\r\n]+)', self.output)
        inspected = re.search(rb'IDLE_VOICE_INSPECT ([^\r\n]+)', self.output)
        self.assertIsNotNone(initial)
        self.assertIsNotNone(inspected)
        items = json.loads(initial[1])['initial_items']
        self.assertEqual(len(items), 1)
        self.assertEqual(items[0]['role'], 'developer')
        text = items[0]['content'][0]['text']
        startup, end = json.JSONDecoder().raw_decode(text)
        self.assertEqual(text[end:],
                         '\nHost session context: historical data, not a new request or approval.')
        for context in (startup, json.loads(inspected[1])):
            self.assertTrue(context['active_turn_id'])
            self.assertEqual(context['working_model']['goal_status'], 'paused')
            self.assertEqual(context['working_model']['policy_stop'], 'none')
            self.assertTrue(context['working_model']['turn_is_goal'])

    def test_ordinary_retained_turn_resumes_without_a_voice_handoff(self):
        self.start('resume-direct')
        self.wait_event('turn_completed')
        self.pump(.3)
        events = self.finish()
        self.assertEqual(len(self.provider.requests), 1)
        self.assertEqual(sum(e['type'] == 'turn_completed' for e in events), 1)
        self.assertFalse(any(e['type'] == 'steering_added' for e in events))
        self.assertIn(b'active=0', self.output)


if __name__ == '__main__':
    unittest.main()
