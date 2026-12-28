# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the model-facing tools against real disposable native owners and Vim."""

import json
import os
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

from irc_client import IRCClient
from test_vm_control import frontend, owners


class SessionTools(unittest.TestCase):
    start = frontend.WorkspaceTests.start
    snapshots = frontend.WorkspaceTests.snapshots
    wait_snapshot = frontend.WorkspaceTests.wait_snapshot

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='snag-tools-')
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)
        self.env = dict(os.environ, HOME=str(self.root), SNAJPAGENT_IRC_UI_KEY='irc-ui-secret')
        self.controller = owners.harness.FakeResponses()
        self.addCleanup(self.controller.close)
        self.worker = owners.harness.FakeResponses()
        self.addCleanup(self.worker.close)
        self.worker.runtime_handler = lambda h, r, s: self.worker.reply(
            h, self.worker.response_body(s, 'worker answer').encode(), close_header=True)
        self.config = self.root / 'controller.ini'
        owners.harness.write_irc_config(self.config, self.controller.port, 'host-model')
        owners.harness.write_irc_config(self.state / 'config.ini', self.worker.port, 'host-model')
        self.addCleanup(self.stop_owners)
        self._terminals = []

    def stop_owners(self):
        for path in self.state.glob('sessions/*/view.sock'):
            peer = owners.View(path.parent)
            try:
                peer.bind()
                peer.send(type='quit', generation=peer.generation)
                peer.until('exit')
            finally:
                peer.close()

    def invoke(self, action, tool='sessions', read_only=False, level=0, **args):
        requests = []

        def respond(handler, request, sequence):
            requests.append(request)
            if len(requests) == 1:
                body = self.controller.function_body(sequence, 'act', tool, dict(args, action=action))
            else:
                body = self.controller.response_body(sequence, 'done')
            self.controller.reply(handler, body.encode(), close_header=True)

        self.controller.runtime_handler = respond
        command = [str(frontend.BINARY), '--dotdir', str(self.state), '--config',
                   str(self.config), *(['-v'] * level), '-e', '--',
                   '/ro inspect' if read_only else 'exercise model tools']
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              cwd=self.root, env=self.env) as process:
            deadline = time.monotonic() + 40
            while process.poll() is None and self._terminals and time.monotonic() < deadline:
                for child in self._terminals:
                    child.read(.02)
            try:
                stdout, stderr = process.communicate(timeout=40)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()
                raise
        self.assertEqual(process.returncode, 0, (stdout, stderr))
        self.display = stderr.decode()
        self.assertIn(tool, {t.get('name') for t in requests[0]['tools']})
        self.assertEqual(len(requests), 2)
        output, = [item['output'] for item in requests[1]['input']
                   if item.get('type') == 'function_call_output']
        return json.loads(output) if output.startswith('{') else output

    def wait(self, predicate):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(.025)
        self.fail('owner did not reach expected state')

    def test_owner_lifecycle(self):
        workdir = self.root / 'worker'
        workdir.mkdir()
        started = self.invoke('start', name='worker', workdir=str(workdir))
        self.assertIsInstance(started, dict, started)
        sid = started['session']
        directory = self.state / 'sessions' / sid
        self.assertEqual(started['status'], 'started')
        self.assertIn(sid, [row['id'] for row in self.invoke('list')['sessions']])
        self.assertEqual(self.invoke('status', id=sid)['name'], 'worker')
        self.assertIn('already running', self.invoke('resume', id=sid))
        self.assertIn('full IDs', self.invoke('status', id='z' * 32))
        self.assertIn('plain text', self.invoke('send', id=sid, text='/exit'))
        sent = self.invoke('send', id=sid, text='worker assignment')
        self.assertEqual(sent['status'], 'committed', sent)
        self.assertEqual(self.invoke('receipt', id=sid, request=sent['id']), sent)
        self.wait(lambda: any(e['type'] == 'turn_completed' for e in
                              owners.read_events(directory / 'journal.bin')))
        self.assertEqual(self.invoke('quit', id=sid)['intent'], 'quit')
        self.wait(lambda: not (directory / 'view.sock').exists())
        page = self.invoke('output', id=sid)
        self.assertIn('worker answer', page)
        self.assertNotIn('worker assignment', page)
        self.assertEqual(self.invoke('resume', id=sid), {'status': 'resumed', 'session': sid})
        self.assertEqual(self.invoke('quit', id=sid)['intent'], 'quit')
        self.wait(lambda: not (directory / 'view.sock').exists())
        events = owners.read_events(directory / 'journal.bin')
        texts = [e['data']['text'] for e in events if e['type'] == 'input_received']
        self.assertEqual(len(texts), 1)
        self.assertIn('[Agent message from session ', texts[0])
        self.assertTrue(texts[0].endswith('worker assignment'))
        self.assertIn(str(workdir), json.dumps(events[0]))

    def test_read_only(self):
        self.invoke('start', read_only=True, name='forbidden')
        self.assertFalse(list(self.state.glob('sessions/*/view.sock')))
        self.assertEqual(len(list(self.state.glob('sessions/*/journal.bin'))), 1)

    def test_irc_start_requires_caller_host(self):
        self.assertIn('Host IRC', self.invoke('start', name='isolated', irc_nick='guest'))
        self.assertFalse(list(self.state.glob('sessions/*/view.sock')))

    def test_standby_owners_in_workspace(self):
        port = owners.harness.free_loopback_port()
        endpoint = f'127.0.0.1:{port}'
        requests = []

        def respond(handler, request, sequence):
            requests.append(request)
            if sequence == 1:
                body = self.worker.functions_body(sequence, [
                    ('host', 'irc_host', {'endpoint': endpoint}),
                    ('one', 'sessions', {'action': 'start', 'name': 'east', 'irc_nick': 'map'}),
                    ('two', 'sessions', {'action': 'start', 'name': 'west', 'irc_nick': 'ink'})])
            else:
                body = self.worker.response_body(sequence, 'ready')
            self.worker.reply(handler, body.encode(), close_header=True)

        self.worker.runtime_handler = respond
        sid = self.invoke('start')['session']
        self.invoke('send', id=sid, text='start peers')
        self.wait(lambda: len(requests) >= 2)
        outputs = {item['call_id']: item['output'] for item in requests[1]['input']
                   if item.get('type') == 'function_call_output'}
        self.assertIn('started', outputs['one'], outputs)
        east, west = [json.loads(outputs[key])['session'] for key in ('one', 'two')]
        child = self.start('-N', 'join', columns=132, rows=32)
        wid, = self.snapshots()
        self.invoke('command', 'vim_workspace', id=wid, command='attach ' + sid)
        # attached() sends Escape for keyboard navigation. This test uses
        # model commands, which must not race a partial key sequence.
        def ready():
            pane, = self.invoke('inspect', 'vim_workspace', id=wid)['windows']
            return pane['controlled'] and not pane['syncing'] and not pane['starting']

        self.wait(ready)
        layout = f'vsplit; attach {east}; split; attach {west}; focus 1'
        result = self.invoke('command', 'vim_workspace', id=wid, command=layout)
        self.assertEqual(result.get('focus'), 1, result)
        panes = {p['session']: p for p in result['windows']}
        self.assertEqual(set(panes), {sid, east, west})
        self.assertLess(panes[sid]['column'], panes[east]['column'])
        self.assertEqual(panes[west]['column'], panes[east]['column'])
        self.assertLess(panes[east]['row'], panes[west]['row'])
        child.repaint_until(b'[map]')
        child.repaint_until(b'[ink]')
        self.assertNotIn('Reconciling saved drafts', ' '.join(frontend.current_rows(child).values()))
        info = self.invoke('inspect', 'vim_workspace', id=wid)
        self.assertTrue(all(p['controlled'] and p['visible'] for p in info['windows']), info)
        for owner, name, nick in ((east, 'east', 'map'), (west, 'west', 'ink')):
            pane, = [p for p in info['windows'] if p['session'] == owner]
            self.assertEqual(pane['name'], name)
            peer = owners.View(self.state / 'sessions' / owner)
            try:
                dest, = peer.until('state')['state']['destinations']
                self.assertEqual((dest['endpoint'], dest['model'], dest['joined']),
                                 (endpoint, nick, True))
            finally:
                peer.close()
        self.assertEqual(len(requests), 2, 'joining must not run a model turn')
        # A real message, unlike roster changes, still reaches the waiting model.
        client = IRCClient(port, 'editor', join=False)
        self.addCleanup(client.close)
        client.sock.sendall(b'PRIVMSG map :route-marker\r\n')
        self.wait(lambda: len(requests) > 2)
        self.assertIn('route-marker', json.dumps(requests[2]['input']))
        child.finish()

    def test_attach_busy_owner_then_transfer_during_turn(self):
        release = threading.Event()
        self.addCleanup(release.set)

        def held(handler, request, sequence):
            release.wait(10)
            self.worker.reply(handler, self.worker.response_body(sequence, 'still here').encode())

        self.worker.runtime_handler = held
        sid = self.invoke('start', name='existing')['session']
        directory = self.state / 'sessions' / sid
        peer = owners.View(directory)
        self.addCleanup(peer.close)
        peer.bind()
        draft = peer.replace_draft(peer.draft()['revision'], 'unsent marker')['draft']
        child = self.start('-N', 'transfer')
        wid, = self.snapshots()

        def pane():
            return self.invoke('inspect', 'vim_workspace', id=wid)['windows'][0]

        self.invoke('command', 'vim_workspace', id=wid, command='attach ' + sid)
        self.wait(lambda: 'controller' in (pane()['attachment'] or ''))
        self.assertNotIn('unsent marker', json.dumps(pane()))
        self.assertFalse(pane()['controlled'])
        self.invoke('send', id=sid, text='keep working')
        self.assertEqual(peer.draft(), draft)
        peer.send(type='detach', generation=peer.generation)
        peer.until('detached')
        self.invoke('command', 'vim_workspace', id=wid, command='attach ' + sid)
        child.repaint_until(b'unsent marker')
        self.assertTrue(pane()['controlled'])
        self.assertTrue(self.invoke('status', id=sid)['active'])
        release.set()
        child.repaint_until(b'still here')
        child.finish()
        events = owners.read_events(directory / 'journal.bin')
        self.assertEqual(sum(e['type'] == 'turn_started' for e in events), 1)

    def test_live_steer_queue_and_control(self):
        started = threading.Event()
        release = threading.Event()
        self.addCleanup(release.set)

        def held(handler, request, sequence):
            started.set()
            release.wait(10)
            self.worker.reply(handler, self.worker.response_body(sequence, 'released').encode())

        self.worker.runtime_handler = held
        sid = self.invoke('start')['session']
        directory = self.state / 'sessions' / sid
        peer = owners.View(directory)
        self.addCleanup(peer.close)
        peer.bind()
        draft = peer.replace_draft(peer.draft()['revision'], 'unsent draft')['draft']
        self.assertEqual(self.invoke('quit', id=sid)['type'], 'error')
        self.assertEqual(self.invoke('send', id=sid, text='start work')['status'], 'committed')
        self.assertTrue(started.wait(5))
        self.assertTrue(self.invoke('status', id=sid)['active'])
        queued = self.invoke('queue', id=sid, text='do next')
        self.assertEqual(queued['event'], 'future_turn_queued', queued)
        self.assertEqual(self.invoke('send', id=sid, text='adjust')['event'], 'steering_added')
        self.assertEqual(peer.draft(), draft)
        peer.replace_draft(draft['revision'], '')
        peer.send(type='detach', generation=peer.generation)
        peer.until('detached')
        self.assertEqual(self.invoke('cancel', id=sid)['intent'], 'cancel')
        release.set()
        self.assertEqual(self.invoke('quit', id=sid)['intent'], 'quit')
        self.wait(lambda: not (directory / 'view.sock').exists())

    def test_detached_draft(self):
        sid = self.invoke('start')['session']
        directory = self.state / 'sessions' / sid
        peer = owners.View(directory)
        self.addCleanup(peer.close)
        peer.bind()
        draft = peer.replace_draft(peer.draft()['revision'], 'unsent draft')['draft']
        peer.send(type='detach', generation=peer.generation)
        peer.until('detached')
        refused = self.invoke('quit', id=sid)
        self.assertIn('draft', refused.get('message', ''), refused)
        check = owners.View(directory)
        self.addCleanup(check.close)
        check.bind()
        self.assertEqual(check.draft(), draft)
        check.replace_draft(draft['revision'], '')
        check.send(type='detach', generation=check.generation)
        check.until('detached')
        self.assertEqual(self.invoke('quit', id=sid)['intent'], 'quit')
        self.wait(lambda: not (directory / 'view.sock').exists())

    def test_verbosity(self):
        sid = self.invoke('start')['session']
        self.assertNotIn('→ sessions', self.display)
        self.assertNotIn('← sessions', self.display)
        for level in (1, 2, 3):
            self.invoke('send', level=level, id=sid, text='payload-marker')
            self.assertRegex(self.display, r'→ sessions \[[0-9a-f]{8}\]  send ' + sid[:8])
            self.assertRegex(self.display, r'← sessions \[[0-9a-f]{8}\]  succeeded')
            self.assertEqual('payload-marker' in self.display, level >= 2)
            self.assertEqual('committed' in self.display, level >= 2)
            self.assertEqual('workdir:' in self.display, level >= 3)
        result = self.invoke('list', level=1)
        child = self.start('-N', 'replay', rows=24, columns=120)
        wid, = self.snapshots()
        self.invoke('command', 'vim_workspace', level=1, id=wid,
                    command='history ' + result['caller'])
        self.assertRegex(self.display, r'→ vim_workspace \[[0-9a-f]{8}\]  command ' + wid[:8])
        self.assertNotIn(result['caller'], self.display)
        child.repaint_until(b'done')
        self.assertNotIn(b'sessions [', child.output)
        child.command('verbosity 1')
        child.repaint_until(b']  list')
        self.assertNotIn(b'"caller"', child.output)
        child.command('verbosity 2')
        child.repaint_until(b'"caller"')
        child.finish()

    def test_workspace_owners(self):
        child = self.start('-N', 'owners', extra_env={'SNAJPAGENT_IRC_UI_KEY': 'irc-ui-secret'})
        wid, = self.snapshots()

        def ex(command):
            return self.invoke('command', 'vim_workspace', id=wid, command=command)

        def attached():
            pane = self.invoke('inspect', 'vim_workspace', id=wid)['windows'][-1]
            return pane['controlled'] and not pane['syncing']

        self.assertEqual(ex('vsp; wincmd h')['focus'], 1)
        self.assertEqual(ex('wincmd l; new test-owner')['status'], 'dispatched')
        self.wait(attached)
        info = self.invoke('inspect', 'vim_workspace', id=wid)
        sid = info['windows'][-1]['session']
        self.assertEqual(self.invoke('status', id=sid)['name'], 'test-owner')
        partial = ex('session detach; focus 1')
        self.assertIn('ends', partial['message'])
        self.assertIn('inspect', partial['recovery'])
        self.assertEqual(self.invoke('inspect', 'vim_workspace', id=wid)['focus'], 2)
        self.wait(lambda: not attached())
        self.assertEqual(ex('attach ' + sid)['status'], 'dispatched')
        self.wait(attached)
        stopped = ex('session quit')
        self.assertEqual(stopped.get('status'), 'dispatched', stopped)
        self.wait(lambda: not (self.state / 'sessions' / sid / 'view.sock').exists())
        child.finish()

    def test_workspace(self):
        child = self.start('-N', 'model-layout')
        wid, = self.snapshots()
        workspace = self.state / 'workspaces' / wid
        self.wait(lambda: (workspace / 'view.sock').exists())
        listed = self.invoke('list', 'vim_workspace')['workspaces']
        self.assertEqual(listed[0]['id'], wid)
        self.assertTrue(listed[0]['open'])

        def ex(command):
            return self.invoke('command', 'vim_workspace', id=wid, command=command)

        initial = self.invoke('inspect', 'vim_workspace', id=wid)
        self.assertEqual(initial['focus'], 1, initial)
        split = ex(':vsp; split; focus 1; wincmd >; w')
        self.assertEqual(split['layout']['weight'], 5500, split)
        self.assertEqual(split['layout']['second']['split'], 'horizontal')
        self.assertEqual(self.snapshots()[wid]['state']['layout'], split['layout'])
        self.assertEqual(ex('focus 3; close; wincmd =')['layout']['weight'], 5000)
        self.assertEqual(ex('focus 999')['type'], 'error')
        self.assertEqual(ex('split\nqa!')['type'], 'error')
        self.assertEqual(ex('help; qa!')['type'], 'error')
        # Ex commands run in order. Help opens a split even though qa! is
        # rejected. Inspect that partial result, then close just the help pane.
        info = self.invoke('inspect', 'vim_workspace', id=wid)
        self.assertEqual(len(info['windows']), 3, info)
        self.assertEqual(len(ex('close')['windows']), 2)
        for command in ('qall!', 'quitall', 'wq', 'wqal!', 'wqall', 'exit', 'xi!', 'xall', 'qu!'):
            self.assertEqual(ex(command)['type'], 'error', command)
        self.assertEqual(len(ex('close')['windows']), 1)
        self.assertEqual(ex('close')['type'], 'error')
        child.finish()
        self.assertFalse((workspace / 'view.sock').exists())
        self.assertIn('Open this workspace', self.invoke('inspect', 'vim_workspace', id=wid))


if __name__ == '__main__':
    unittest.main()
