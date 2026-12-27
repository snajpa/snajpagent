#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the tool catalog, process journal and desktop image path without a network peer."""
import json
import os
import sys
import unittest

import skills
import test_running


@unittest.skipIf(os.name != 'posix', 'POSIX host utilities')
class RemoteTools(unittest.TestCase):
    tearDown = skills.SkillsCase.tearDown
    execute = skills.RuntimeSkills.execute
    plan = test_running.RunningCommands.plan
    outputs = staticmethod(test_running.RunningCommands.outputs)

    def setUp(self):
        skills.SkillsCase.setUp(self)
        self.dotdir = self.home / 'state with spaces'
        self.dotdir.mkdir(mode=0o700)
        self.provider = skills.RuntimeSkills.configured_provider(self)
        self.profiles = self.dotdir / 'remotes.json'
        self.profiles.write_text(json.dumps({
            'desk': {'host': 'desk.invalid', 'user': 'tester', 'port': 2022,
                     'identity': '/private/path with spaces', 'vnc_port': 5901,
                     'irc_local': 7100, 'irc_remote': 7200},
            'link': {'wg_client': 'outbound', 'wg_server': 'inbound'},
            'store': {'host': '2001:db8::1', 'user': 'files'},
        }))
        self.profiles.chmod(0o600)
        self.log = self.root / 'calls'
        self.environment.update(PATH=f"{self.root}:{os.environ['PATH']}", LOG=str(self.log))
        for name in ('ssh', 'scp', 'wg', 'wg-quick'):
            path = self.root / name
            path.write_text('''#!/usr/bin/env python3
import json, os, sys
with open(os.environ['LOG'], 'a') as f:
    print(json.dumps([os.path.basename(sys.argv[0]), *sys.argv[1:]]), file=f)
print('called', os.path.basename(sys.argv[0]), 'irc-ui-secret')
''')
            path.chmod(0o700)

    def run_calls(self, calls, prompt='Use the configured endpoints.'):
        requests = self.plan(self.provider, calls)
        result = self.execute(prompt)
        self.assertEqual(result.returncode, 0, result.stderr[-1500:])
        self.assertEqual(len(requests), len(calls) + 1, result.stdout[-1500:])
        return requests

    def test_catalog_and_argv(self):
        command = 'echo "two words"; printf $HOME'
        calls = [('ssh_exec', dict(endpoint='desk', command=command)),
                 ('scp', dict(endpoint='desk', direction='upload', local='/a b', remote='/c d')),
                 ('scp', dict(endpoint='store', direction='download', local='/a', remote='/b'))]
        for role in ('client', 'server'):
            calls.append(('ssh_irc', dict(endpoint='desk', role=role)))
            for action in ('up', 'status', 'down'):
                calls.append(('wireguard', dict(endpoint='link', role=role, action=action)))
        requests = self.run_calls(calls)
        tools = {t.get('name'): t for t in requests[0]['tools']}
        self.assertNotIn('remote', tools)
        for tool, names in [('vnc', ['desk']), ('ssh_irc', ['desk']), ('wireguard', ['link']),
                            ('ssh_exec', ['desk', 'store']), ('scp', ['desk', 'store'])]:
            schema = tools[tool]['parameters']
            self.assertEqual(schema['properties']['endpoint']['enum'], names)
            self.assertIn('endpoint', schema['required'])
            self.assertFalse(schema['additionalProperties'])
            self.assertNotIn('desk.invalid', str(schema))
            self.assertNotIn('/private/path', str(schema))
        self.assertIn('local 7100, remote 7200', str(tools['ssh_irc']))
        self.assertNotIn('irc-ui-secret', str(self.outputs(requests[-1])))
        # A profile failure may echo private material; even successful hooks
        # should stay out of provider output and the command journal.
        self.assertNotIn('called wg-quick', str(requests[-1]['input']))
        self.assertIn('called wg ', str(requests[-1]['input']))
        argv = [json.loads(line) for line in self.log.read_text().splitlines()]
        self.assertEqual(len(argv), len(calls))
        for args in [*argv[:4], argv[7]]:
            self.assertIn('-oStrictHostKeyChecking=yes', args)
            self.assertIn('-oUpdateHostKeys=no', args)
            self.assertIn('-oPreferredAuthentications=publickey', args)
            self.assertIn(f'UserKnownHostsFile="{self.dotdir}/known_hosts" '
                          '~/.ssh/known_hosts ~/.ssh/known_hosts2', args)
        self.assertIn('Port=2022', argv[0])
        self.assertIn('/private/path with spaces', argv[0])
        self.assertEqual(argv[0][-2:], ['desk.invalid', command])
        self.assertEqual(argv[1][-2:], ['/a b', 'desk.invalid:/c d'])
        self.assertEqual(argv[2][-2:], ['[2001:db8::1]:/b', '/a'])
        self.assertEqual(argv[3][-3:-1], ['-L', '127.0.0.1:7100:127.0.0.1:7200'])
        self.assertEqual(argv[7][-3:-1], ['-R', '127.0.0.1:7200:127.0.0.1:7100'])
        for start, device in [(4, 'outbound'), (8, 'inbound')]:
            self.assertEqual(argv[start:start + 3], [['wg-quick', 'up', device],
                ['wg', 'show', device, 'latest-handshakes'], ['wg-quick', 'down', device]])
        session = next((self.dotdir / 'sessions').iterdir()).name
        self.plan(self.provider, [])
        again = self.execute('Inspect the completed commands.', session)
        self.assertEqual(again.returncode, 0, again.stderr)
        self.assertEqual(len(self.log.read_text().splitlines()), len(calls))

    def test_fail_closed(self):
        calls = [('ssh_exec', dict(endpoint='missing', command='pwd')),
                 ('ssh_exec', dict(endpoint='desk', command='pwd', password='inline')),
                 ('ssh_irc', dict(endpoint='store', role='client')),
                 ('scp', dict(endpoint='desk', direction='download', local='/a', remote='/*')),
                 ('wireguard', dict(endpoint='desk', role='server', action='up')),
                 ('wireguard', dict(endpoint='link', role='server', action='dump')),
                 ('vnc', dict(endpoint='desk', action='click', x=0))]
        requests = self.run_calls(calls)
        self.assertFalse(self.log.exists())
        self.assertIn('Unknown endpoint', str(self.outputs(requests[-1])))
        self.assertIn('not configured', str(self.outputs(requests[-1])))
        denied = [('ssh_exec', dict(endpoint='desk', command='pwd')),
                  ('scp', dict(endpoint='desk', direction='upload', local='/a', remote='/b')),
                  ('ssh_irc', dict(endpoint='desk', role='client')),
                  ('wireguard', dict(endpoint='link', role='server', action='up')),
                  ('vnc', dict(endpoint='desk', action='screen'))]
        readonly = self.run_calls(denied, '/ro list capabilities')
        self.assertTrue({name for name, args in denied}.issubset(
            {t.get('name') for t in readonly[0]['tools']}))
        self.assertFalse(self.log.exists())
        for request in readonly[1:]:
            self.assertIn('read-only', str(self.outputs(request)[-1]))

    def test_desktop(self):
        python = self.dotdir / 'vnc/bin/python'
        python.parent.mkdir(parents=True)
        python.write_text(f'#!{sys.executable}\n' + '''import base64, json, struct, sys
args = sys.argv[1:]
assert args[:3] == ['-I', '-B', '-c']
assert args[5:8] == ['desk.invalid', '5901', '']
assert args[8].endswith('/desk.vnc')
assert '-oStrictHostKeyChecking=yes' in args[9:]
assert args[-3:] == ['-W', '127.0.0.1:5901', 'desk.invalid']
assert 'PRIVATE_MARKER' not in str(args)
out = sys.stdout.buffer
out.write(struct.pack('>HH', 1, 1))
if json.loads(args[4])['action'] == 'screen':
    out.write(base64.b64decode(
        'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUB'
        'AScY42YAAAAASUVORK5CYII='))
''')
        python.chmod(0o700)
        password = self.dotdir / 'desk.vnc'
        password.write_text('PRIVATE_MARKER')
        password.chmod(0o600)
        calls = [('vnc', dict(endpoint='desk', **args)) for args in (
            dict(action='connect', x=None, y=None, key=None, text=None),
            dict(action='click', x=-1, y=0), dict(action='screen', text='invalid'),
            dict(action='screen'))]
        req = self.run_calls(calls)
        self.assertIn('1x1 desktop', self.outputs(req[1])[-1])
        for r in req[2:4]:
            self.assertIn('Invalid VNC', self.outputs(r)[-1])
        self.assertIn('data:image/png;base64,iVBOR', json.dumps(req[-1]['input']))
        self.assertNotIn('PRIVATE_MARKER', str(req))

    def test_irc_job(self):
        calls = [('ssh_irc', dict(endpoint='desk', role='client')),
                 ('running_commands', dict(action='list'))]
        requests = self.run_calls(calls)
        job = json.loads(self.outputs(requests[1])[-1])
        self.assertFalse(job['resume'])
        self.assertEqual(job['name'], 'ssh_irc client')
        self.assertEqual(json.loads(self.outputs(requests[2])[-1])[0]['id'], job['id'])

    def test_private_configuration(self):
        for mode, value in [(0o644, self.profiles.read_text()), (0o600, '{"bad":{"host":"-o"}}'),
                            (0o600, '{"bad":{"wg_server":"all"}}'),
                            (0o600, '{"bad":{"wg_server":"/tmp/test.conf"}}'),
                            (0o600, '{"bad":{"host":"test","user":"u","password":"hidden"}}')]:
            self.profiles.write_text(value)
            self.profiles.chmod(mode)
            result = self.execute('Test configuration.')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('remotes.json', result.stderr)
            self.assertNotIn('hidden', result.stderr)
        self.profiles.unlink()
        req = self.run_calls([])
        self.assertNotIn('ssh_exec', {t.get('name') for t in req[0]['tools']})


if __name__ == '__main__':
    unittest.main()
