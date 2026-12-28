# SPDX-License-Identifier: GPL-2.0-only
"""Explicit owner startup, asynchronous lifetime and saved-workspace boundaries."""

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
import unittest
import test_vm_frontend as frontend
from store_history import journal_paths, read_events

BINARY = frontend.BINARY
from test_vm_frontend import rollout


class LaunchTests(unittest.TestCase):
    snapshots = frontend.WorkspaceTests.snapshots

    def wait_snapshot(self, predicate):
        def ready(rows):
            for child in self.terminals:
                while child.read(0):
                    pass
            return predicate(rows)
        return frontend.WorkspaceTests.wait_snapshot(self, ready)

    def setUp(self):
        frontend.WorkspaceTests.setUp(self)
        self.terminals = []
        self.provider = frontend.harness.FakeResponses()
        self.addCleanup(self.provider.close)
        self.provider.runtime_handler = lambda handler, request, sequence: self.provider.reply(
            handler, self.provider.response_body(sequence, 'launch-answer-marker').encode(),
            close_header=True)
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)
        self.config = self.state / 'config.ini'
        frontend.harness.write_irc_config(self.config, self.provider.port, 'host-model')
        self.config.write_text(self.config.read_text().replace('${SNAJPAGENT_IRC_UI_KEY}',
                                                              '"irc-ui-secret"'))
        self.config.chmod(0o600)
        self.addCleanup(frontend.stop_owners, self.state)

    def owner_pids(self):
        return frontend.owner_pids(self.state)

    def start(self, *args, **kwargs):
        child = frontend.WorkspaceTests.start(self, *args, **kwargs)
        self.terminals.append(child)
        return child

    def cli(self, *args):
        return subprocess.run([str(BINARY), '--dotdir', str(self.state), *args],
                              cwd=self.root, env={**os.environ, 'HOME': str(self.root)},
                              capture_output=True, timeout=15)

    def journals(self):
        return journal_paths(self.state)

    def events(self, journal):
        return read_events(journal)

    def ready(self, child, count=1):
        child.attached(10)
        self.assertEqual(len(self.journals()), count)
        child.command('workspace save')
        rows = self.wait_snapshot(lambda rows: rows and
            any(row['state'].get('buffers') and
                all(rollout(buffer).get('base') for buffer in row['state']['buffers'])
                for row in rows.values()))
        state = next(row['state'] for row in rows.values() if row['state'].get('buffers'))
        sid = next(window['history']['session'] for window in state['windows']
                   if window['kind'] == 'transcript')
        return next(path for path in self.journals() if path.parent.name == sid)

    def seed(self):
        result = self.cli('-e', '--', 'retained seed')
        self.assertEqual(result.returncode, 0, result.stderr)
        journal, = self.journals()
        return journal

    def status(self, sid, wanted):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            result = self.cli('-l')
            self.assertEqual(result.returncode, 0, result.stderr)
            rows = [row.split('\t') for row in result.stdout.decode().splitlines()[1:]]
            status = next((row[4] for row in rows if sid.startswith(row[0])), None)
            if status == wanted:
                return
            for child in self.terminals:
                while child.read(0):
                    pass
            time.sleep(.02)
        self.fail((sid, wanted, status))

    def barrier(self, fail=False):
        # Replace only this fixture's executable path after the VM has loaded it.
        # The fresh bootstrap pauses before exec; production code needs no hooks.
        copy = self.root / 'launch-binary'
        shutil.copy2(BINARY, copy)
        frontend.BINARY = copy
        try:
            child = self.start('-N', 'barrier')
        finally:
            frontend.BINARY = BINARY
        replacement = copy.with_suffix('.new')
        receipt = self.root / 'bootstrap.json'
        release = self.root / 'release'
        replacement.write_text(f'''#!{sys.executable}
import json, os, signal, sys, termios, time
from pathlib import Path
mode = termios.tcgetattr(0)
mode[6] = [x[0] if isinstance(x, bytes) else x for x in mode[6]]
blocked = sorted(int(s) for s in signal.pthread_sigmask(signal.SIG_BLOCK, []))
Path({str(receipt)!r}).write_text(json.dumps(dict(pid=os.getpid(), modes=mode,
    group=os.getpgrp(), blocked=blocked)))
deadline = time.monotonic() + 15
while not Path({str(release)!r}).exists() and time.monotonic() < deadline:
    time.sleep(.01)
if {fail!r}:
    raise SystemExit(17)
os.execv({str(BINARY)!r}, [{str(BINARY)!r}] + sys.argv[1:])
''')
        replacement.chmod(0o700)
        replacement.replace(copy)
        self.addCleanup(release.touch)
        return child, receipt, release

    def wait_file(self, path):
        deadline = time.monotonic() + 5
        while not path.exists() and time.monotonic() < deadline:
            for child in self.terminals:
                child.read(0)
            time.sleep(.01)
        self.assertTrue(path.exists(), path)
        return json.loads(path.read_text())

    def test_insert_cannot_edit_or_start_a_stored_session(self):
        journal = self.seed()
        before = journal.read_bytes()
        child = self.start('-N', 'insert-unavailable', columns=160)
        child.command('history ' + journal.parent.name)
        child.repaint_until(b'launch-answer-marker')
        for key in (b'i', b'a', b'I', b'A', b'\x1b[2~', b'\ti'):
            child.write(key)
            child.repaint_until(b'NORMAL  Owner attachment unavailable')
            self.assertNotIn(b'INSERT', child.output)
            child.command('wa', escape=False)
            child.repaint_until(b'Workspace saved')
            state = next(iter(self.snapshots().values()))['state']
            self.assertFalse(state['windows'][0]['native'])
            self.assertEqual(rollout(state['buffers'][0])['draft'], '')
        self.assertEqual(self.owner_pids(), [])
        self.assertEqual(journal.read_bytes(), before)
        child.finish()

    def test_stored_session_typeahead_waits_for_startup(self):
        journal = self.seed()
        sid = journal.parent.name
        child, receipt, release = self.barrier()
        child.command('session ' + sid)
        self.wait_file(receipt)
        child.write(b'iinput-during-owner-startup\r')
        release.touch()
        child.repaint_until(b'launch-answer-marker', timeout=10)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            inputs = [e['data']['text'] for e in self.events(journal)
                      if e['type'] == 'input_received']
            if 'input-during-owner-startup' in inputs:
                break
            child.read(.02)
        self.assertEqual(inputs.count('input-during-owner-startup'), 1)
        child.finish('wqa!')
        self.status(sid, 'stored')

    def test_startup_typeahead_keeps_escape_and_background_draft(self):
        journal = self.seed()
        sid = journal.parent.name
        child, receipt, release = self.barrier()
        child.command('session ' + sid)
        self.wait_file(receipt)
        child.write(b'ikept-before-owner-ready\x1b')
        child.command('sessions')
        release.touch()
        self.status(sid, 'detached')
        child.repaint_until(b'New session')
        child.command('attach ' + sid)
        child.attached()
        child.repaint_until(b'kept-before-owner-ready')
        self.assertFalse(any(e['type'] == 'input_received' and
                             e['data']['text'] == 'kept-before-owner-ready'
                             for e in self.events(journal)))
        child.write(b'i\r')
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            inputs = [e['data']['text'] for e in self.events(journal)
                      if e['type'] == 'input_received']
            if 'kept-before-owner-ready' in inputs:
                break
            child.read(.02)
        self.assertEqual(inputs.count('kept-before-owner-ready'), 1)
        child.finish('wqa!')
        self.status(sid, 'stored')

    def test_failed_startup_keeps_typeahead_for_explicit_recovery(self):
        journal = self.seed()
        sid = journal.parent.name
        child, receipt, release = self.barrier(fail=True)
        child.command('session ' + sid)
        self.wait_file(receipt)
        child.write(b'ikept-after-startup-failure\r')
        release.touch()
        child.repaint_until(b'Owner attachment unavailable', timeout=10)
        self.assertEqual(self.owner_pids(), [])
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and any(
            row['state'].get('native_input') for row in rows.values()))
        child.command('recover')
        child.repaint_until(b'Frontend input recovered as unsent text')
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and any(
            any(b['draft'] == 'kept-after-startup-failure\n'
                for owner in row['state']['buffers'] for b in owner['buffers'])
            for row in rows.values()))
        self.assertFalse(any(e['type'] == 'input_received' and
                             e['data']['text'] == 'kept-after-startup-failure'
                             for e in self.events(journal)))
        child.finish('q')

    def test_session_picker_first_entry_starts_a_new_session(self):
        child = self.start('-N', 'picker-new')
        child.repaint_until(b'New session')
        self.assertEqual(self.journals(), [])
        child.write(b'\r')
        journal = self.ready(child)
        child.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_session_picker_keeps_existing_selection_across_refresh(self):
        existing = self.seed()
        child = self.start('-N', 'picker-existing')
        child.repaint_until(existing.parent.name[:8].encode())
        child.repaint_until(b'New session')
        child.write(b'jR')
        child.repaint_until(b'sessions  2/2')
        child.write(b'\r')
        self.assertEqual(self.ready(child), existing)
        child.command('sessions')
        child.repaint_until(b'New session')
        child.write(b'gg\r')
        self.ready(child, 2)
        self.assertEqual(len(self.owner_pids()), 2)
        child.finish('qa')

    def test_session_picker_new_entry_remains_available_under_a_filter(self):
        existing = self.seed()
        before = existing.read_bytes()
        child = self.start('-N', 'picker-filtered')
        child.repaint_until(existing.parent.name[:8].encode())
        child.write(b'/nothing-matches-this-session\r')
        child.repaint_until(b'sessions  1/1 /nothing-matches-this-session')
        child.repaint_until(b'New session')
        child.write(b'\r')
        self.ready(child, 2)
        self.assertEqual(existing.read_bytes(), before)
        self.assertEqual(len(self.owner_pids()), 1)
        child.finish('wqa!')

    def test_insert_ends_when_the_owner_exits(self):
        child = self.start('-N', 'lost-control')
        child.command('new temporary')
        journal = self.ready(child)
        child.write(b'iunsent')
        child.repaint_until(b'unsent')
        child.repaint_until(b'INSERT')
        pid, = self.owner_pids()
        os.kill(pid, signal.SIGKILL)
        self.status(journal.parent.name, 'stored')
        child.repaint_until(b'NORMAL')
        self.assertNotIn(b'RECOVER  Owner connection lost', child.output)
        child.write(b'A')
        child.repaint_until(b'NORMAL  Owner attachment unavailable')
        self.assertEqual(self.owner_pids(), [])
        child.finish()

    def test_workspace_save_and_exit_after_an_owner_dies(self):
        child = self.start('-N', 'one-stopped', columns=180)
        child.command('new first')
        first = self.ready(child).parent.name
        pid, = self.owner_pids()
        child.write(b'ifirst draft\x1b:w\r')
        child.repaint_until(b'Workspace saved')
        child.command('vsp')
        child.command('new second')
        self.wait_snapshot(lambda rows: len(next(iter(rows.values()))['state']['buffers']) == 2)
        self.ready(child, 2)
        second, = [j.parent.name for j in self.journals() if j.parent.name != first]
        self.assertIn(pid, self.owner_pids())
        os.kill(pid, signal.SIGKILL)
        self.status(first, 'stored')
        child.write(b'isecond draft\x1b:w\r')
        child.repaint_until(b'Workspace saved', timeout=2)
        saved = next(iter(self.snapshots().values()))['state']
        self.assertEqual({b['session']: rollout(b)['draft'] for b in saved['buffers']},
                         {first: 'first draft', second: 'second draft'})
        child.command('sp')
        child.finish('qa')
        self.status(second, 'detached')
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual(len(state['windows']), 3)
        resumed = self.start('--resume', 'one-stopped', columns=180, expect=b'\x1b[?1049h')
        self.status(second, 'attached')
        resumed.repaint_until(b'second draft')
        self.status(first, 'attached')
        resumed.repaint_until(b'first draft')
        self.assertEqual(len(self.owner_pids()), 2)
        resumed.finish('wqa!')

    def test_workspace_save_and_exit_after_session_quit(self):
        child = self.start('-N', 'stop-one', columns=180)
        child.command('new survivor')
        first = self.ready(child).parent.name
        child.command('vsp')
        child.command('new disposable')
        self.wait_snapshot(lambda rows: len(next(iter(rows.values()))['state']['buffers']) == 2)
        self.ready(child, 2)
        second, = [j.parent.name for j in self.journals() if j.parent.name != first]
        child.command('session quit')
        self.status(second, 'stored')
        self.wait_snapshot(lambda rows: len(next(iter(rows.values()))['state']['windows']) == 1)
        child.write(b'ikept after quit\x1b:workspace save\r')
        child.repaint_until(b'Workspace saved')
        child.finish('q')
        self.status(first, 'detached')
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual(len(state['windows']), 1)
        self.assertEqual(state['windows'][0]['history']['session'], first)
        self.assertEqual(rollout(next(b for b in state['buffers'] if b['session'] == first))['draft'],
                         'kept after quit')

    def test_workspace_detach_preserves_all_owners_and_drafts(self):
        child = self.start('-N', 'multi-detach', columns=180)
        child.command('new alpha')
        first = self.ready(child)
        child.write(b'ialpha draft\x1b')
        time.sleep(.06)
        child.command('vsp')
        child.command('new beta')
        self.wait_snapshot(lambda rows: any(len(r['state'].get('buffers', [])) == 2
                                           for r in rows.values()))
        self.ready(child, 2)
        second, = [j for j in self.journals() if j != first]
        child.write(b'ibeta draft\x1b')
        time.sleep(.06)
        pids = self.owner_pids()
        self.assertEqual(len(pids), 2)
        child.finish('workspace d')
        for journal in (first, second):
            self.status(journal.parent.name, 'detached')
        self.assertEqual(self.owner_pids(), pids)
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual({rollout(b)['draft'] for b in state['buffers']},
                         {'alpha draft', 'beta draft'})
        resumed = self.start('--resume', 'multi-detach', columns=180, expect=b'\x1b[?1049h')
        for journal in (first, second):
            self.status(journal.parent.name, 'attached')
        resumed.repaint_until(b'alpha draft')
        resumed.repaint_until(b'beta draft')
        self.assertEqual(self.owner_pids(), pids)
        self.assertEqual(len(next(iter(self.snapshots().values()))['state']['windows']), 2)
        resumed.finish('wqa!')
        for journal in (first, second):
            self.status(journal.parent.name, 'stored')

    def test_new_named_owner_submits_and_survives_workspace_close(self):
        child = self.start('-N', 'layout')
        name = 'agent $(touch sentinel) ; α'
        child.command('new ' + json.dumps(name, ensure_ascii=False))
        journal = self.ready(child)
        created = self.events(journal)
        self.assertEqual(next(e['data']['name'] for e in created if e['type'] == 'session_named'), name)
        self.assertFalse((self.root / 'sentinel').exists())
        self.assertFalse(any(e['type'] == 'input_received' for e in created))
        child.write(b'iworkspace-launch-prompt\r')
        child.until(b'launch-answer-marker', 10)
        child.write(b'\x1b')
        time.sleep(.06)
        child.finish('q')
        self.status(journal.parent.name, 'detached')
        self.assertEqual(len([e for e in self.events(journal) if e['type'] == 'input_received']), 1)
        resumed = self.start('--resume', 'layout', expect=b'\x1b[?1049h')
        resumed.attached()
        resumed.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_resume_restarts_shared_session_once_and_preserves_input(self):
        journal = self.seed()
        sid = journal.parent.name
        child = self.start('-N', 'saved', '--session', sid, columns=180, expect=b'\x1b[?1049h')
        self.ready(child)
        child.write(b'iunsent on shutdown\x1b:vsp; focus 1\r')
        child.repaint_until(b'unsent on shutdown')
        child.finish('wqa!')
        self.status(sid, 'stored')
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual(len(state['windows']), 2)
        self.assertEqual(state['focus'], 1)
        count = len([e for e in self.events(journal) if e['type'] == 'input_received'])
        restored = self.start('--last', columns=180, expect=b'\x1b[?1049h')
        self.status(sid, 'attached')
        restored.repaint_until(b'unsent on shutdown')
        self.assertEqual(len(self.owner_pids()), 1)
        self.assertEqual(self.journals(), [journal])
        self.assertEqual(len([e for e in self.events(journal) if e['type'] == 'input_received']), count)
        restored.command('wa')
        restored.repaint_until(b'Workspace saved')
        after = next(iter(self.snapshots().values()))['state']
        self.assertEqual(after['layout'], state['layout'])
        self.assertEqual(after['focus'], state['focus'])
        self.assertTrue(all(w['native'] and w['history']['follow'] for w in after['windows']))
        restored.write(b'A continued\r')
        restored.repaint_until(b'unsent on shutdown continued')
        deadline = time.monotonic() + 5
        while len(self.provider.requests) < 2 and time.monotonic() < deadline:
            restored.read(.02)
        self.assertEqual(len(self.provider.requests), 2)
        restored.finish('wqa!')
        inputs = [e['data']['text'] for e in self.events(journal) if e['type'] == 'input_received']
        self.assertEqual(inputs[count:], ['unsent on shutdown continued'])

    def test_resume_reattaches_a_released_session_but_leaves_browsing_alone(self):
        history = self.seed()
        original = history.read_bytes()
        child = self.start('-N', 'released', columns=200)
        child.command('new working')
        journal = self.ready(child, 2)
        sid = journal.parent.name
        child.write(b'iunsent-work\x1b:detach\r')
        self.status(sid, 'detached')
        child.command('vsp')
        child.command('history ' + history.parent.name)
        child.repaint_until(b'launch-answer-marker')
        child.finish('qa')
        owners = self.owner_pids()
        restored = self.start('--resume', 'released', columns=200, expect=b'Workspace restored')
        self.status(sid, 'attached')
        restored.repaint_until(b'unsent-work')
        restored.command('focus 1')
        restored.write(b'A-resumed\x1b:wa\r')
        restored.repaint_until(b'Workspace saved')
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual([w['native'] for w in state['windows']], [True, False])
        working = next(b for b in state['buffers'] if b['session'] == sid)
        self.assertEqual(rollout(working)['draft'], 'unsent-work-resumed')
        self.assertEqual(self.owner_pids(), owners)
        self.status(history.parent.name, 'stored')
        self.assertEqual(history.read_bytes(), original)
        restored.finish('wqa!')

    def test_resume_recovers_controlled_history_as_live_panes(self):
        child = self.start('-N', 'controlled', columns=180)
        child.command('new alpha')
        journal = self.ready(child)
        child.write(b'iheld draft\x1b:vsp\r')
        child.repaint_until(b'held draft')
        child.finish('qa')
        sid = journal.parent.name
        self.status(sid, 'detached')
        owners = self.owner_pids()
        # A previous failed restore saved the control request but lost the
        # native editor flag. Both FOLLOW and HOLD variants occur in the wild.
        path, = self.state.glob('workspaces/*/workspace.json')
        saved = json.loads(path.read_text())
        self.assertTrue(saved['state']['buffers'][0]['control'])
        for i, window in enumerate(saved['state']['windows']):
            window['native'] = False
            window['history']['follow'] = bool(i)
        path.write_text(json.dumps(saved))
        restored = self.start('--resume', 'controlled', columns=180, expect=b'Workspace restored')
        self.status(sid, 'attached')
        restored.repaint_until(b'held draft')
        restored.command('wa')
        restored.repaint_until(b'Workspace saved')
        state = next(iter(self.snapshots().values()))['state']
        self.assertTrue(all(w['native'] and w['history']['follow'] for w in state['windows']))
        self.assertEqual(self.owner_pids(), owners)
        restored.finish('wqa!')

    def test_picker_enter_resumes_and_live_selection_keeps_same_owner(self):
        journal = self.seed()
        child = self.start('-N', 'picker')
        child.repaint_until(journal.parent.name[:8].encode())
        child.write(b'j\r')
        self.ready(child)
        pids = self.owner_pids()
        self.assertEqual(len(pids), 1)
        child.command('q')
        child.wait_exit()
        again = self.start('--session', journal.parent.name, expect=b'\x1b[?1049h')
        self.ready(again)
        self.assertEqual(self.owner_pids(), pids)
        again.finish('wqa!')

    def test_startup_error_is_reported_without_replacing_old_owner(self):
        child = self.start('-N', 'failure')
        child.command('new first')
        journal = self.ready(child)
        self.config.write_text('[agent]\nunknown_launch_setting = true\n')
        child.command('vsp')
        child.command('new broken')
        child.repaint_until(b'invalid configuration at line 2', 10)
        self.assertEqual(len(self.journals()), 1)
        self.assertEqual(len(self.owner_pids()), 1)
        child.write(b'\x17h')
        child.attached()
        child.finish('wqa!')
        self.assertTrue(journal.exists())

    def test_help_keeps_the_launch_target_and_focus(self):
        child, receipt, release = self.barrier()
        child.command('new slow')
        self.wait_file(receipt)
        child.command('help')
        child.repaint_until(b'q or :q')
        release.touch()
        child.repaint_until(b'Session ready:', 10)
        child.command('workspace save')
        rows = self.wait_snapshot(lambda rows: rows and
            [w['kind'] for w in next(iter(rows.values()))['state']['windows']] ==
            ['transcript', 'help'])
        state = next(iter(rows.values()))['state']
        self.assertEqual(state['focus'], state['windows'][1]['id'])
        child.command('q')
        self.ready(child)
        child.finish('wqa!')

    def test_slow_launch_does_not_take_over_repurposed_window(self):
        child, receipt, release = self.barrier()
        child.command('new slow')
        saved = self.wait_file(receipt)
        self.assertEqual(frontend.normalized_modes(saved['modes']), child.original)
        self.assertEqual(saved['blocked'], [])
        self.assertEqual(saved['group'], saved['pid'])
        child.command('workspaces')
        child.repaint_until(b'workspaces')
        release.touch()
        child.repaint_until(b'Session ready:', 10)
        child.command('workspace save')
        rows = self.wait_snapshot(lambda rows: next(iter(rows.values()))['state']['windows'][0]['kind']
                                 == 'workspaces')
        self.assertEqual(next(iter(rows.values()))['state']['windows'][0]['kind'], 'workspaces')
        journal, = self.journals()
        self.status(journal.parent.name, 'detached')
        child.command('session ' + journal.parent.name)
        self.ready(child)
        child.finish('wqa!')

    def test_exec_failure_reports_then_allows_explicit_retry(self):
        copy = self.root / 'exec-retry-binary'
        shutil.copy2(BINARY, copy)
        frontend.BINARY = copy
        try:
            child = self.start('-N', 'exec-retry')
        finally:
            frontend.BINARY = BINARY
        replacement = copy.with_suffix('.new')
        replacement.write_bytes(b'not an executable image\n')
        replacement.chmod(0o700)
        replacement.replace(copy)
        child.command('new failed')
        child.repaint_until(b'Cannot start session owner')
        self.assertEqual(self.journals(), [])
        deadline = time.monotonic() + 5
        while self.owner_pids() and time.monotonic() < deadline:
            child.read(.02)
        self.assertEqual(self.owner_pids(), [])
        shutil.copy2(BINARY, replacement)
        replacement.replace(copy)
        child.command('new retried')
        journal = self.ready(child)
        self.assertFalse(any(e['type'] == 'input_received' for e in self.events(journal)))
        child.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_frontend_loss_during_bootstrap_preserves_launch_and_private_pty(self):
        child, receipt, release = self.barrier()
        child.command('new survivor')
        self.wait_file(receipt)
        child.finish('q')
        # Close the actual PTY before allowing exec to establish the native owner.
        child.close()
        self._cleanups = [item for item in self._cleanups if item[0] != child.close]
        self.terminals.remove(child)
        release.touch()
        deadline = time.monotonic() + 10
        while not self.journals() and time.monotonic() < deadline:
            time.sleep(.02)
        journal, = self.journals()
        self.status(journal.parent.name, 'detached')
        restored = self.start('--resume', 'barrier')
        restored.repaint_until(journal.parent.name[:8].encode())
        self.assertEqual(len(self.journals()), 1)
        restored.write(b'j\r')
        self.ready(restored)
        restored.finish('wqa!')

    def test_repeated_resume_in_splits_joins_one_pending_launch(self):
        journal = self.seed()
        child, receipt, release = self.barrier()
        child.command('session ' + journal.parent.name)
        self.wait_file(receipt)
        child.command('vsp')
        child.command('session ' + journal.parent.name)
        child.repaint_until(b'already starting')
        self.assertEqual(len(self.owner_pids()), 1)
        release.touch()
        self.ready(child)
        child.command('workspace save')
        self.wait_snapshot(lambda rows:
            all(window['history']['session'] == journal.parent.name
                for window in next(iter(rows.values()))['state']['windows']))
        self.assertEqual(len(self.owner_pids()), 1)
        child.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_irc_bind_failure_reports_retained_session_and_can_be_retried(self):
        listener = socket.socket()
        self.addCleanup(listener.close)
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        child = self.start('-N', 'irc-failure')
        original = self.config.read_text()
        self.config.write_text(original + f'[irc]\nlisten = 127.0.0.1:{listener.getsockname()[1]}\n')
        child.command('new')
        child.repaint_until(b'cannot listen on IRC endpoint', 10)
        self.assertEqual(self.journals(), [])
        child.command('new retained-failure')
        deadline = time.monotonic() + 5
        while not self.journals() and time.monotonic() < deadline:
            child.read()
        child.repaint_until(b'cannot listen on IRC endpoint', 10)
        journal, = self.journals()
        self.status(journal.parent.name, 'stored')
        self.assertFalse(any(e['type'] == 'input_received' for e in self.events(journal)))
        listener.close()
        child.command('session ' + journal.parent.name)
        self.ready(child)
        child.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_live_busy_owner_is_never_replaced(self):
        first = self.start('-N', 'controller')
        first.command('new occupied')
        journal = self.ready(first)
        pids = self.owner_pids()
        second = self.start('-N', 'observer', '--session', journal.parent.name, expect=b'\x1b[?1049h')
        second.repaint_until(b'controller')
        self.assertEqual(self.owner_pids(), pids)
        self.status(journal.parent.name, 'attached')
        second.finish('q')
        first.finish('wqa!')

    def test_tiny_terminal_can_start_unnamed_owner(self):
        child = self.start('-N', 'tiny')
        child.resize(2, 8)
        child.command('new')
        deadline = time.monotonic() + 5
        while not self.journals() and time.monotonic() < deadline:
            child.read()
        self.assertEqual(len(self.journals()), 1)
        child.resize(12, 100)
        journal = self.ready(child)
        child.finish('wqa!')
        self.status(journal.parent.name, 'stored')

    def test_multiple_explicit_new_requests_create_independent_owners(self):
        child = self.start('-N', 'many')
        child.write(b':new first\r:vsp\r:new second\r')
        child.attached(10)
        deadline = time.monotonic() + 10
        while len(self.journals()) < 2 and time.monotonic() < deadline:
            child.read()
        self.assertEqual(len(self.journals()), 2, bytes(child.output[-5000:]))
        self.assertEqual(len(self.owner_pids()), 2)
        child.command('workspace save')
        self.wait_snapshot(lambda rows: len(next(iter(rows.values()))['state']['buffers']) == 2 and
            all(rollout(buffer).get('base') for buffer in next(iter(rows.values()))['state']['buffers']))
        state = next(iter(self.snapshots().values()))['state']
        self.assertEqual({window['history']['session'] for window in state['windows']},
                         {path.parent.name for path in self.journals()})
        self.assertEqual(list((self.state / 'sessions').glob('.creating-*')), [])
        listing = self.cli('-l')
        self.assertEqual(listing.returncode, 0, listing.stderr)
        self.assertEqual({row.split('\t')[1] for row in
                          listing.stdout.decode().splitlines()[1:]}, {'first', 'second'})
        child.finish('wqa!')
        for journal in self.journals():
            self.status(journal.parent.name, 'stored')


if __name__ == '__main__':
    unittest.main()
