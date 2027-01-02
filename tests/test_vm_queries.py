# SPDX-License-Identifier: GPL-2.0-only
"""Conversation panes share one owner and preserve private drafts and history."""

import json
import os
import re
import signal
import time
import unittest

from test_irc_queries import QueryFixture
from test_upload_client import FixtureChildren
import test_vm_frontend as frontend
from test_vm_frontend import Terminal
from tmux_terminal import free_loopback_port, read_events


class QueryWorkspaceTests(QueryFixture):
    snapshots = frontend.WorkspaceTests.snapshots
    wait_snapshot = frontend.WorkspaceTests.wait_snapshot

    def fixture_owners(self, term, ready):
        self.owners = super().fixture_owners(term, ready)
        return self.owners

    def setUp(self):
        super().setUp()
        self.path, _ = read_events(self.root / 'state')
        self.sid = self.path.parent.name
        self.term.write(b'/s d\r')
        self.term.wait_exit()
        self.child = self.workspace_start('-N', 'private-panes')
        self.child.command('attach ' + self.sid)
        self.child.attached()

    def workspace_start(self, *args):
        child = Terminal(self.root, args, rows=30, columns=220,
                         extra_env={'SNAJPAGENT_IRC_UI_KEY': 'irc-ui-secret', 'PAGER': ''})
        self.addCleanup(child.close)
        children = FixtureChildren(child.process.pid)
        self.addCleanup(children.close)
        self.terminals.append((child, children))
        self._terminals = [child]
        child.until(b'\x1b[?1049h')
        return child

    def state(self):
        return next(iter(self.snapshots().values()))['state']

    def buffers(self):
        return {b['route']['peer'] if isinstance(b['route'], dict) else 'rollout': b
                for owner in self.state()['buffers'] for b in owner['buffers']
                if not isinstance(b['route'], dict) or 'peer' in b['route']}

    def query(self, peer):
        self.child.write(b'i/query ' + peer.encode() + b'\r')
        self.child.repaint_until(b'[' + peer.encode() + b']')
        self.normal()

    def normal(self):
        self.child.write(b'\x1b')
        time.sleep(.06)
        self.child.write(b'\x1b')
        time.sleep(.06)

    def test_query_command_keeps_insert_mode_for_the_reply(self):
        child = self.child
        child.write(b'i/query query-peer\r')
        child.repaint_until(b'[query-peer]')
        self.wait_snapshot(lambda rows: rows and isinstance(
            self.state()['windows'][0]['history']['route'], dict))
        self.assertTrue(self.state()['windows'][0]['native'])
        child.write(b'immediate private reply\r')
        self.wait_wire(self.peer, b'PRIVMSG query-peer :immediate private reply')
        self.assertNotIn('immediate private reply', json.dumps(self.seen))
        self.normal()
        child.finish('qa')

    def test_bare_chat_after_private_conversations_keeps_channel_prompt(self):
        child = self.child
        child.write(b'i/query query-peer\r')
        child.painted_until(b'[query-peer]')
        child.write(b'/query observer\r')
        child.painted_until(b'[observer]')
        self.check_chat_prompt()

    def model_query(self):
        child = self.child
        child.resize(26, 99)
        self.direct('querybot', 'agent-only-message', notice=True)
        child.write(b'i/query query-peer\r')
        child.painted_until(b'[query-peer]')
        # Both identities have a tab for the same peer. Wait for each switch
        # rather than assuming which IRC event reached the pane first.
        def route():
            return self.state()['windows'][0]['history']['route'] or {}

        self.wait_snapshot(lambda rows: rows and route().get('identity') == 'operator' and
                           route().get('peer') == 'query-peer')
        for _ in range(3):
            previous = route()
            child.write(b'\t')
            self.wait_snapshot(lambda rows: rows and route() != previous)
            if route().get('identity') == 'agent':
                break
        self.assertEqual(route().get('identity'), 'agent')
        child.painted_until(b"viewing model's chat")

    def test_chat_from_model_query_returns_to_operator_prompt(self):
        self.model_query()
        self.check_chat_prompt()

    def test_normal_search_and_send_are_distinct_in_a_model_query(self):
        self.model_query()
        child = self.child
        self.normal()
        child.write(b'/chat\r')
        child.painted_until(b'Search: chat')
        self.assertEqual(self.state()['windows'][0]['history']['route']['identity'], 'agent')
        child.command('send /chat')
        child.painted_until(b'[#lab]')
        child.write(b'ioperator after send\r')
        self.wait_wire(self.peer, b'PRIVMSG #lab :operator after send')
        self.normal()
        child.finish('qa')

    def test_send_does_not_consume_a_private_draft(self):
        child = self.child
        child.write(b'i/query query-peer\r')
        child.painted_until(b'[query-peer]')
        child.write(b'keep private')
        child.painted_until(b'keep private')
        self.normal()
        child.command('send once; :qa')
        self.wait_wire(self.peer, b'PRIVMSG query-peer :once; :qa')
        child.write(b'i still private\r')
        self.wait_wire(self.peer, b'PRIVMSG query-peer :keep private still private')
        self.normal()
        child.finish('qa')

    def test_normal_model_query_accepts_commands(self):
        self.model_query()
        self.normal()
        self.child.painted_until(b'NORMAL')
        self.child.write(b'i')
        self.child.painted_until(b'INSERT')
        self.check_chat_prompt()

    def test_model_query_refuses_text_but_accepts_query(self):
        self.model_query()
        child = self.child
        child.write(b'must-not-send-as-model\r')
        child.painted_until(b'use /query query-peer to reply as yourself')
        child.painted_until(b'must-not-send-as-model')
        child.write(b'\x15/query observer\r')
        child.painted_until(b'[observer]')
        child.write(b'as the operator\r')
        self.wait_wire(self.observer, b'PRIVMSG observer :as the operator')
        self.peer.drain(.1)
        self.assertNotIn(b'must-not-send-as-model', self.peer.buf)
        self.assertNotIn('must-not-send-as-model', json.dumps(self.seen))
        self.normal()
        child.finish('qa')

    def test_insert_reconnects_a_disconnected_model_query(self):
        self.model_query()
        child = self.child
        # Lose a feedback receipt in our own tab, then switch back before
        # timeout. The last visible tab must permit the normal reconnect key.
        child.write(b'\x1b[Z')
        self.wait_snapshot(lambda rows: rows and
                           (self.state()['windows'][0]['history']['route'] or {}).get(
                               'identity') != 'agent')
        owner, = (pid for pid, identity in self.owners.items()
                  if identity and self.process_identity(pid) == identity)
        os.kill(owner, signal.SIGSTOP)
        try:
            child.write(b'cancel this\x03\t')
            child.painted_until(b"viewing model's chat")
            child.painted_until(b'Feedback receipt unknown', timeout=9)
        finally:
            os.kill(owner, signal.SIGCONT)
        child.write(b'i')
        self.check_chat_prompt()

    def check_chat_prompt(self):
        child = self.child
        child.output.clear()
        child.write(b'/chat\r')
        child.painted_until(b'[#lab]')
        child.write(b'channel reply after DMs')
        child.painted_until(b'channel reply after DMs')
        self.wait_snapshot(lambda rows: rows and any(
            isinstance(buf['route'], dict) and buf['route'].get('room') == '#lab' and
            buf['route']['identity'] == 'operator' and buf['draft'] == 'channel reply after DMs'
            for owner in self.state()['buffers'] for buf in owner['buffers']))
        child.write(b'\r')
        self.wait_wire(self.peer, b'PRIVMSG #lab :channel reply after DMs')
        self.assertNotIn(b'PRIVMSG query-peer :channel reply after DMs', self.peer.buf)
        self.assertNotIn(b'Feedback receipt unknown', child.output)
        self.normal()
        child.finish('qa')

    def test_tab_order_matches_standalone(self):
        child = self.child
        self.query('query-peer')
        child.write(b'i')

        def route_is(expected):
            def selected(rows):
                if not rows:
                    return False
                state = next(iter(rows.values()))['state']
                route = state['windows'][0].get('history', {}).get('route')
                if expected == 'rollout':
                    return route is None
                return (isinstance(route, dict) and route.get('identity') == 'operator' and
                        (route.get('peer') == expected or route.get('room') == expected))
            self.wait_snapshot(selected)

        route_is('query-peer')
        # Every single Tab must be published before another keystroke or an
        # Escape checkpoint. A changed draft must not be required.
        for expected in ('rollout', '#lab', 'query-peer'):
            child.write(b'\t')
            route_is(expected)
        for expected in ('#lab', 'rollout', 'query-peer'):
            child.write(b'\x1b[Z')
            route_is(expected)
        child.write(b'private draft\t')
        route_is('rollout')
        child.write(b'local draft\x1b[Z')
        route_is('query-peer')
        child.repaint_until(b'private draft')
        child.write(b'\x1b[Z')
        route_is('#lab')
        child.write(b'\x1b[Z')
        route_is('rollout')
        child.repaint_until(b'local draft')
        self.assertNotIn('private draft', json.dumps(self.seen))
        self.assertFalse(any(e['data'].get('text') == 'private draft'
                             for e in self.events() if e['type'] == 'irc_event_v2'))
        self.normal()
        child.finish('qa')

    def test_query_selects_origin_split_and_preserves_three_drafts(self):
        child = self.child
        self.query('query-peer')
        child.write(b'iunsent peer')
        self.normal()
        child.command('vsp')
        child.command('history')
        self.query('observer')
        child.write(b'iunsent observer')
        self.normal()
        child.command('sp')
        child.command('history')
        child.write(b'iunsent rollout')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and len(self.buffers()) == 3 and
                           self.buffers()['rollout']['draft'] == 'unsent rollout')
        self.assertEqual(self.buffers()['query-peer']['draft'], 'unsent peer')
        self.assertEqual(self.buffers()['observer']['draft'], 'unsent observer')
        state = self.state()
        self.assertEqual(len(state['buffers']), 1)
        routes = [w['history']['route'] for w in state['windows']]
        self.assertEqual([r['peer'] if r else 'rollout' for r in routes],
                         ['query-peer', 'observer', 'rollout'])
        child.command('close')
        child.command('close')
        child.finish('q')
        resumed = self.workspace_start('--resume', 'private-panes')
        resumed.repaint_until(b'[query-peer]')
        resumed.repaint_until(b'unsent peer')
        resumed.finish('q')

    def test_buffer_picker_cycle_and_read_only_agent_query(self):
        self.direct('queryop', 'operator chat body')
        self.direct('querybot', 'agent chat body', notice=True)
        child = self.child
        child.command('buffers')
        child.repaint_until(b"/query-peer [model's chat]")
        agent_id = re.search(rb"([0-9a-f]{8}) [^\x1b\r\n]*query-peer \[model's chat\]",
                             child.output)[1]
        child.write(b'/' + agent_id + b'\r\r')
        child.repaint_until(b"viewing model's chat")
        child.repaint_until(b'agent chat body')
        self.assertNotIn(b'operator chat body', child.output)
        child.write(b'i\x1b[200~never send from the agent identity\x1b[201~')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and self.state()['buffers'] and
                           len(self.state()['buffers'][0]['buffers']) == 6)
        self.assertTrue(all(not b['draft'] and not b['pending']
                            for b in self.state()['buffers'][0]['buffers']))
        child.command('bp')
        child.repaint_until(b'[query-peer]')
        child.command('bn')
        child.repaint_until(b"viewing model's chat")
        child.finish('qa')

    def test_two_windows_share_one_query_editor_and_undo(self):
        self.query('query-peer')
        child = self.child
        child.write(b'ishared text')
        self.normal()
        child.command('vsp')
        child.write(b'A suffix')
        self.normal()
        child.write(b'\x17w')
        child.repaint_until(b'shared text suffix')
        child.write(b'i\x1b')
        time.sleep(.06)
        child.repaint_until(b'shared text suffix')
        child.write(b'u')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and self.state()['buffers'] and
                           self.buffers().get('query-peer', {}).get('draft') == 'shared text')
        self.assertEqual(len(self.state()['buffers'][0]['buffers']), 5)
        child.command('close')
        child.finish('q')

    def test_visual_copy_and_addressed_split_preserve_private_destination(self):
        self.direct('queryop', 'copy this private line')
        self.query('query-peer')
        child = self.child
        child.write(b'/copy this private line\r')
        child.repaint_until(b'Match')
        child.write(b'v$y')
        child.repaint_until(b'Yanked')
        child.write(b'P')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and self.state()['buffers'] and
                           self.buffers().get('query-peer', {}).get('draft') == 'copy this private line')
        route = self.buffers()['query-peer']
        address = self.sid[:8] + '/' + route['endpoint'] + '/query-peer'
        child.command('vsp ' + address)
        child.command('workspace save')
        self.wait_snapshot(lambda rows: len(self.state()['windows']) == 2)
        self.assertEqual(self.state()['windows'][0]['history']['route'],
                         self.state()['windows'][1]['history']['route'])
        child.command('close')
        child.finish('q')

    def test_shutdown_checks_hidden_conversation_drafts(self):
        self.query('query-peer')
        child = self.child
        child.write(b'ikeep hidden private draft')
        self.normal()
        child.command('history')
        child.command('sessions quit')
        child.repaint_until(b'Unsent draft or unresolved submission')
        self.assertIsNone(child.process.poll())
        child.command('buffers')
        child.write(b'/query-peer\r\r')
        child.repaint_until(b'keep hidden private draft')
        child.finish('q')

    def test_scoped_private_commands_keep_the_conversation_window(self):
        self.query('query-peer')
        child = self.child
        child.write(b'i/me waves\r')
        self.wait_wire(self.peer, b'PRIVMSG query-peer :\x01ACTION waves\x01')
        child.repaint_until(b'/me waves')
        from test_vm_mouse import current_rows
        self.assertEqual(sum('/me waves' in row for row in current_rows(child).values()), 1)
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and self.state()['buffers'] and
                           not self.buffers().get('query-peer', {}).get('pending') and
                           bool(self.state()['buffers'][0]['reports']))
        self.assertEqual(self.state()['windows'][0]['kind'], 'transcript')
        self.assertEqual(self.state()['windows'][0]['history']['route']['peer'], 'query-peer')
        self.assertEqual(self.state()['buffers'][0]['reports'][-1]['command'], '/me waves')
        child.command('history')
        child.write(b'//me waves\r')
        child.repaint_until(b'No matches')
        child.finish('q')

    def test_nick_change_keeps_draft_pinned_and_recoverable(self):
        self.query('query-peer')
        child = self.child
        child.write(b'inever retarget this draft')
        self.peer.sock.sendall(b'NICK renamed-peer\r\n')
        self.wait(lambda: any(e['type'] == 'irc_event_v2' and
                             e['data'].get('text') == 'renamed-peer' for e in self.events()))
        replacement = self.connect('query-peer')
        child.write(b'\r')
        child.repaint_until(b'Submission rejected')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and self.state()['buffers'] and
                           self.buffers().get('query-peer', {}).get('draft') == 'never retarget this draft')
        child.output.clear()
        child.write(b'i\r')
        child.repaint_until(b'Input restored as a draft')
        self.normal()
        child.command('workspace save')
        self.wait_snapshot(lambda rows: rows and
            self.buffers().get('query-peer', {}).get('draft') == 'never retarget this draft')
        replacement.drain(.1)
        self.peer.drain(.1)
        self.assertNotIn(b'never retarget this draft', bytes(replacement.buf))
        self.assertNotIn(b'never retarget this draft', bytes(self.peer.buf))
        self.assertEqual(self.buffers()['query-peer']['route']['peer'], 'query-peer')
        child.finish('q')

    def test_private_history_search_and_submission_stay_in_query(self):
        self.direct('queryop', 'private history needle')
        self.observer.sock.sendall(b'PRIVMSG queryop :other conversation needle\r\n')
        self.wait(lambda: any(e['data'].get('text') == 'other conversation needle'
                             for e in self.events() if e['type'] == 'irc_event_v2'))
        self.query('query-peer')
        child = self.child
        child.repaint_until(b'private history needle')
        self.assertNotIn(b'other conversation needle', child.output)
        self.normal()
        child.write(b'/other conversation needle\r')
        child.repaint_until(b'No matches')
        child.write(b'/private history needle\r')
        child.repaint_until(b'Match')
        inputs = sum(e['type'] == 'input_received' for e in self.events())
        child.write(b'iprivate reply')
        self.wait_snapshot(lambda rows: rows and
                           self.buffers()['query-peer']['draft'] == 'private reply')
        child.repaint_until(b'private reply')
        from test_vm_mouse import current_rows
        prompt, = [row for row in current_rows(child).values() if 'private reply' in row]
        self.assertIn('[query-peer]', prompt)
        self.assertIn('queryop@', prompt)
        self.assertNotIn('fake/host-model/', prompt)
        child.write(b'\r')
        self.wait_wire(self.peer, b'PRIVMSG query-peer :private reply')
        self.wait(lambda: not self.buffers()['query-peer']['pending'])
        self.assertEqual(sum(e['type'] == 'input_received' for e in self.events()), inputs)
        self.assertNotIn('private reply', json.dumps(self.seen))
        self.normal()
        child.finish('qa')


class StatusTests(QueryFixture):
    workspace_start = QueryWorkspaceTests.workspace_start

    def test_status_with_an_irc_connection_waiting_for_a_room(self):
        endpoint = f'127.0.0.1:{free_loopback_port()}'
        self.term.write(f'/connect {endpoint}\r'.encode())
        self.term.until(b'outgoing connection added')
        before = len(self.seen)
        self.term.write(b'/s d\r')
        self.term.wait_exit()
        directory = read_events(self.root / 'state')[0].parent
        child = self.workspace_start('-N', 'status')
        child.command('attach ' + directory.name)
        child.attached()
        catalogue = directory / '.view-reports.jsonl'

        def reports():
            if not catalogue.exists():
                return []
            return [json.loads(row)['command'] for row in catalogue.read_text().splitlines()]

        child.write(b'i/status\r')
        self.wait(lambda: reports() == ['/status'])
        child.repaint_until(b'destination[2]: ' + endpoint.encode())
        child.write(b'\x1b[200~\n /status \n\x1b[201~\r')
        self.wait(lambda: reports() == ['/status', '/status'])
        # Other commands still carry both endpoints, including the empty room.
        child.write(b'/query query-peer ambiguous-message\r')
        child.repaint_until(b'select an explicit endpoint/nick')
        self.peer.drain(.1)
        self.assertNotIn(b'ambiguous-message', self.peer.buf)
        self.assertEqual(len(self.seen), before)
        self.assertFalse(any(e['type'] in ('input_received', 'steering_added') and
                             '/status' in e['data'].get('text', '') for e in self.events()))
        child.write(b'\x1b')
        child.painted_until(b'NORMAL')
        child.finish('workspace detach')


if __name__ == '__main__':
    unittest.main()
