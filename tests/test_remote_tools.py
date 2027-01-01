#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the tool catalog, process journal and desktop image path against loopback fixtures."""
import concurrent.futures
import json
import os
import shutil
import socket
import sys
import subprocess
import time
import signal
from pathlib import Path
import unittest

import skills
import test_running
import vnc_fixture
import ssh_fixture

WITH_SSH = os.environ.get("SNAJPAGENT_TEST_WITH_SSH", "1") == "1"
WITH_WG = os.environ.get("SNAJPAGENT_TEST_WITH_WIREGUARD", "1") == "1"

WITH_VNC = os.environ.get("SNAJPAGENT_TEST_WITH_VNC", "1") == "1"


@unittest.skipIf(os.name != 'posix', 'POSIX remote tools')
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
                     'irc_local': 7100, 'irc_remote': 7200,
                     'services': {'console': {'socket': '/private/console.sock'},
                                  'api': {'local': 7111, 'remote': 7222}}},
            'link': {'wg_client': 'outbound', 'wg_server': 'inbound'},
            'store': {'host': '2001:db8::1', 'user': 'files'},
        }))
        self.profiles.chmod(0o600)
        self.log = self.root / 'calls'
        self.environment['PATH'] = str(self.root)
        self.environment.pop('SSH_AUTH_SOCK', None)
        for name in ('ssh', 'scp', 'wg', 'wg-quick', 'ip', 'ifconfig', 'route'):
            path = self.root / name
            path.write_text(f'#!/bin/sh\necho called >>"{self.log}"\nexit 1\n')
            path.chmod(0o700)

    def server(self, terminal=False):
        if not WITH_SSH:
            self.skipTest('linked SSH not built')
        server = ssh_fixture.Server(self, self.dotdir, terminal)
        profiles = json.loads(self.profiles.read_text())
        profiles['desk'].update(host='127.0.0.1', user=server.user, port=server.port,
                                identity=str(server.identity))
        self.profiles.write_text(json.dumps(profiles))
        return server

    def run_calls(self, calls, prompt='Use the configured endpoints.'):
        requests = self.plan(self.provider, calls)
        result = self.execute(prompt)
        self.assertEqual(result.returncode, 0, result.stderr[-1500:])
        self.assertEqual(len(requests), len(calls) + 1, result.stdout[-1500:])
        self.assertFalse(self.log.exists(), 'ran a host utility')
        return requests

    def test_ipmi(self):
        if ' ipmi ' not in subprocess.check_output([skills.BINARY, '-h'], text=True):
            self.skipTest('IPMI not linked')
        self.profiles.unlink()
        self.environment['BMC_TEST_SECRET'] = 'BmcTestSecret'
        self.fragment('ipmi.ini', '[ipmi bmc]\nhost=127.0.0.1\nuser=demo\n'
                      'password=${BMC_TEST_SECRET}\n')
        calls = [('ipmi', dict(endpoint='bmc', command=['power', 'cycle'])),
                 ('ipmi', dict(endpoint='bmc', command=['sol', 'activate'])),
                 ('ipmi', dict(endpoint='desk', command=['mc', 'info'])),
                 ('ipmi', dict(endpoint='bmc', command=['power', 'on'], host='other')),
                 ('exec_command', dict(command='echo "env=${BMC_TEST_SECRET-unset}"'))]
        req = self.run_calls(calls)
        schema = next(t for t in req[0]['tools'] if t.get('name') == 'ipmi')
        self.assertEqual(schema['parameters']['properties']['endpoint']['enum'], ['bmc'])
        self.assertNotIn('127.0.0.1', str(schema))
        self.assertNotIn('BMC_TEST_SECRET', str(schema))
        for request, want in zip(req[1:], ['control disabled', 'operator terminal',
                                           'Unknown IPMI', 'host', 'env=unset']):
            self.assertIn(want, self.outputs(request)[-1])
        self.assertNotIn('BmcTestSecret', str(req))
        self.fragment('policy.ini', '[remote]\nipmi=false\n')
        self.assertNotIn('ipmi', {t.get('name') for t in self.run_calls([])[0]['tools']})

    def test_catalog(self):
        usage = subprocess.check_output([skills.BINARY, '-h'], env=self.environment, text=True)
        self.assertEqual('--ssh NAME [AGENT_ARG...]' in usage, WITH_SSH)
        requests = self.run_calls([])
        tools = {t.get('name'): t for t in requests[0]['tools']}
        self.assertNotIn('remote', tools)
        expected = []
        if WITH_SSH:
            expected += [('route', ['desk']), ('ssh_tunnel', ['desk', 'store']),
                         ('ssh_exec', ['desk', 'store']), ('scp', ['desk', 'store'])]
        else:
            self.assertTrue({'route', 'ssh_tunnel', 'ssh_exec', 'scp'}.isdisjoint(tools))
        if WITH_WG:
            expected.append(('wireguard', ['link']))
        else:
            self.assertNotIn('wireguard', tools)
        if WITH_VNC and WITH_SSH:
            expected.append(('vnc', ['desk']))
        else:
            self.assertNotIn('vnc', tools)
        for tool, names in expected:
            schema = tools[tool]['parameters']
            self.assertEqual(schema['properties']['endpoint']['enum'], names)
            self.assertIn('endpoint', schema['required'])
            self.assertFalse(schema['additionalProperties'])
            self.assertNotIn('desk.invalid', str(schema))
            self.assertNotIn('/private/path', str(schema))
        if not WITH_SSH:
            return
        self.assertNotIn('ssh_irc', tools)
        self.assertIn('local 7100 -> remote 7200', str(tools['route']))
        self.assertIn('local 7100 <- remote 7200', str(tools['route']))
        self.assertIn('console (Unix socket)', str(tools['route']))
        self.assertNotIn('/private/console', str(tools['route']))
        self.assertNotIn('irc-ui-secret', str(self.outputs(requests[-1])))

    def fragment(self, name, text):
        directory = self.dotdir / 'config.d'
        directory.mkdir(mode=0o700, exist_ok=True)
        path = directory / name
        path.write_text(text)
        path.chmod(0o600)
        return path

    @unittest.skipUnless(WITH_SSH, 'linked SSH not built')
    def test_inventory_and_policy(self):
        self.profiles.unlink()
        self.fragment('20-other.ini', '[endpoint other]\nhost=localhost\nuser=operator\n')
        self.fragment('10-lab.ini', '[endpoint lab]\nhost=localhost\nuser=operator\n'
                      '[service lab/chat]\nlocal=9000\nremote=9001\n')
        self.fragment('ignore.ini.bak', 'not ini')
        self.fragment('.incomplete.ini', 'not ini')
        tools = {t.get('name'): t for t in self.run_calls([])[0]['tools']}
        self.assertIn('endpoints', tools)
        self.assertEqual(tools['ssh_exec']['parameters']['properties']['endpoint']['enum'],
                         ['lab', 'other'])
        self.assertIn('chat', str(tools['route']))
        self.fragment('30-policy.ini', '[remote]\nenabled=false\n')
        req = self.run_calls([])
        names = {t.get('name') for t in req[0]['tools']}
        self.assertTrue({'endpoints', 'ssh_exec', 'scp', 'route', 'ssh_tunnel', 'spice',
                         'wireguard', 'vnc'}.isdisjoint(names))

    def ini_desk(self, extra=''):
        profile = json.loads(self.profiles.read_text())['desk']
        data = '[endpoint desk]\n' + ''.join(f'{key}={profile[key]}\n'
                for key in ('host', 'user', 'port', 'identity', 'vnc_port'))
        path = self.fragment('20-desk.ini', data + extra)
        self.profiles.unlink()
        return path

    def resume_calls(self, session, calls, before=None):
        requests = self.plan(self.provider, calls, before)
        result = self.execute('Inspect session endpoints.', session)
        self.assertEqual(result.returncode, 0, result.stderr[-1500:])
        self.assertEqual(len(requests), len(calls) + 1, result.stdout[-1500:])
        return requests

    def test_session_names(self):
        server = self.server()
        files = [self.dotdir / 'config.ini', self.profiles]
        before = [f.read_bytes() for f in files]
        calls = [('endpoints', dict(action='set', endpoint='work', source='store')),
                 ('endpoints', dict(action='set', endpoint='work', source='desk')),
                 ('endpoints', dict(action='delete', endpoint='store')),
                 ('ssh_tunnel', dict(action='open', endpoint='work')),
                 ('endpoints', dict(action='delete', endpoint='work')),
                 ('route', dict(action='add', endpoint='work', service='console')),
                 ('endpoints', dict(action='list'))]
        req = self.run_calls(calls)
        self.assertIn('Close the SSH', self.outputs(req[5])[-1])
        def ssh_names(request):
            schema = next(t for t in request['tools'] if t.get('name') == 'ssh_tunnel')
            return schema['parameters']['properties']['endpoint']['enum']
        self.assertEqual(ssh_names(req[3]), ['desk', 'work'])
        status = json.loads(self.outputs(req[-1])[-1])
        self.assertEqual(status['saved'], ['work', 'work/console'])
        self.assertEqual(status['endpoints']['work']['source'], 'desk')
        self.assertTrue(status['endpoints']['work']['open'])
        self.assertNotIn('store', status['endpoints'])
        self.assertIn('store', status['sources'])
        self.assertNotIn('/private/', str(status))
        self.assertNotIn(str(server.identity), str(status))
        session = next((self.dotdir / 'sessions').iterdir()).name
        clean = self.run_calls([('endpoints', dict(action='list'))])
        status = json.loads(self.outputs(clean[1])[-1])
        self.assertNotIn('work', status['endpoints'])
        self.assertIn('store', status['endpoints'])
        self.assertEqual(server.logins(), 1)
        logins = []
        req = self.resume_calls(session, [
            ('endpoints', dict(action='show', endpoint='work')),
            ('route', dict(action='remove', endpoint='work', service='console')),
            ('endpoints', dict(action='forget', endpoint='work')),
            ('ssh_tunnel', dict(action='close', endpoint='work')),
            ('endpoints', dict(action='reset', endpoint='store')),
            ('endpoints', dict(action='delete', endpoint='work')),
        ], lambda i: logins.append(server.logins()))
        self.assertEqual(logins[0], 2, 'resume must precede the first provider request')
        self.assertEqual(ssh_names(req[0]), ['desk', 'work'])
        self.assertTrue(json.loads(self.outputs(req[1])[-1])['endpoints']['work']['open'])
        status = json.loads(self.outputs(req[3])[-1])
        self.assertEqual(status['saved'], [])
        self.assertTrue(status['endpoints']['work']['open'])
        req = self.resume_calls(session, [('endpoints', dict(action='list'))])
        status = json.loads(self.outputs(req[1])[-1])
        self.assertNotIn('work', status['endpoints'])
        self.assertIn('store', status['endpoints'])
        self.assertEqual(server.logins(), 2)
        self.assertEqual(before, [f.read_bytes() for f in files])

    def test_inventory_permissions(self):
        req = self.run_calls([
            ('endpoints', dict(action='set', endpoint='a', source='not-in-inventory')),
            ('endpoints', dict(action='set', endpoint='a', source='desk', host='other')),
            ('endpoints', dict(action='set', endpoint='a/b', source='desk')),
            ('endpoints', dict(action='list'))])
        self.assertIn('Unknown configured source', self.outputs(req[1])[-1])
        status = json.loads(self.outputs(req[-1])[-1])
        self.assertEqual(set(status['endpoints']), {'desk', 'link', 'store'})
        req = self.run_calls([('endpoints', dict(action='delete', endpoint='desk')),
                              ('endpoints', dict(action='list'))], '/ro inspect names')
        self.assertIn('read-only', self.outputs(req[1])[-1])
        self.assertIn('desk', json.loads(self.outputs(req[-1])[-1])['endpoints'])
        self.fragment('30-policy.ini', '[remote]\nenabled=false\n')
        calls = [('endpoints', dict(action='list')), ('spice', dict(action='list')),
                 ('vnc', dict(action='connect', endpoint='desk')),
                 ('ssh_exec', dict(endpoint='desk', command='pwd')),
                 ('scp', dict(endpoint='desk', direction='upload', local='/a', remote='/b')),
                 ('wireguard', dict(endpoint='link', role='client', action='status')),
                 ('ssh_tunnel', dict(action='open', endpoint='desk')),
                 ('route', dict(action='add', endpoint='desk', service='api'))]
        req = self.run_calls(calls)
        for request in req[1:]:
            self.assertIn('disabled by [remote]', self.outputs(request)[-1])

    def test_recheck_on_resume(self):
        server = self.server()
        self.run_calls([('endpoints', dict(action='set', endpoint='copy', source='desk')),
                        ('ssh_tunnel', dict(action='open', endpoint='copy'))])
        session = next((self.dotdir / 'sessions').iterdir()).name
        self.assertEqual(server.logins(), 1)
        for policy in ('resume=false', 'endpoints=false', 'ssh=false', 'ssh_tunnel=false'):
            path = self.fragment('30-policy.ini', f'[remote]\n{policy}\n')
            req = self.resume_calls(session, [])
            tools = {t.get('name') for t in req[0]['tools']}
            if policy == 'ssh=false':
                self.assertTrue({'vnc', 'ssh_exec', 'scp', 'ssh_tunnel', 'route'}.isdisjoint(tools))
            if policy == 'ssh_tunnel=false':
                self.assertTrue({'ssh_tunnel', 'route'}.isdisjoint(tools))
                self.assertIn('ssh_exec', tools)
            self.assertEqual(server.logins(), 1)
            path.unlink()
        profiles = json.loads(self.profiles.read_text())
        profiles['copy'] = profiles.pop('desk')
        self.profiles.write_text(json.dumps(profiles))
        req = self.resume_calls(session, [('endpoints', dict(action='list'))])
        self.assertNotIn('copy', json.loads(self.outputs(req[-1])[-1])['endpoints'])
        self.assertEqual(server.logins(), 1)

    def test_ini_startup(self):
        server = self.server()
        self.ini_desk('[service desk/console]\nsocket=/private/console.sock\nconnect=true\n')
        req = self.run_calls([('endpoints', dict(action='delete', endpoint='desk')),
                              ('ssh_tunnel', dict(action='status', endpoint='desk'))])
        self.assertIn('startup configuration', self.outputs(req[1])[-1])
        self.assertIn('console', json.loads(self.outputs(req[-1])[-1])['listeners'])
        self.assertEqual(server.logins(), 1)
        self.fragment('30-policy.ini', '[remote]\nroute=false\n')
        req = self.plan(self.provider, [])
        result = self.execute('Invalid global service')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('disabled in [remote]', result.stderr)
        self.assertFalse(req)
        self.assertEqual(server.logins(), 1)

    def test_required_ssh_with_optional_service(self):
        server = self.server()
        self.ini_desk('connect=true\n[service desk/console]\nsocket=/private/console.sock\n')
        status = ('ssh_tunnel', dict(action='status', endpoint='desk'))
        req = self.run_calls([('route', dict(action='add', endpoint='desk', service='console')),
                              ('endpoints', dict(action='list'))])
        self.assertEqual(json.loads(self.outputs(req[-1])[-1])['saved'], ['desk/console'])
        session = next((self.dotdir / 'sessions').iterdir()).name
        req = self.resume_calls(session, [status,
            ('route', dict(action='remove', endpoint='desk', service='console')),
            ('ssh_tunnel', dict(action='close', endpoint='desk'))])
        self.assertIn('console', json.loads(self.outputs(req[1])[-1])['listeners'])
        self.assertIn('startup configuration', self.outputs(req[-1])[-1])
        req = self.resume_calls(session, [status])
        last = json.loads(self.outputs(req[1])[-1])
        self.assertTrue(last['open'])
        self.assertEqual(last['listeners'], {})
        self.assertEqual(server.logins(), 3)

    def test_temporary_names(self):
        server = self.server()
        path = self.fragment('30-policy.ini', '[remote]\nresume=false\n')
        req = self.run_calls([('endpoints', dict(action='set', endpoint='work', source='desk')),
                              ('ssh_tunnel', dict(action='open', endpoint='work')),
                              ('endpoints', dict(action='list'))])
        live = json.loads(self.outputs(req[-1])[-1])
        self.assertTrue(live['endpoints']['work']['open'])
        self.assertFalse(live['resume'])
        path.unlink()
        session = next((self.dotdir / 'sessions').iterdir()).name
        req = self.resume_calls(session, [('endpoints', dict(action='list'))])
        self.assertNotIn('work', json.loads(self.outputs(req[1])[-1])['endpoints'])
        self.assertEqual(server.logins(), 1)

    def test_resume_connections(self):
        server = self.server()
        config = self.dotdir / 'config.ini'
        before = (config.read_bytes(), self.profiles.read_bytes())
        self.run_calls([('ssh_tunnel', dict(action='open', endpoint='desk')),
                        ('route', dict(action='add', endpoint='desk', service='console'))])
        session = next((self.dotdir / 'sessions').iterdir()).name
        req = self.plan(self.provider, [('ssh_tunnel', dict(action='status', endpoint='desk')),
                                      ('ssh_tunnel', dict(action='close', endpoint='desk'))])
        result = self.execute('Inspect the connections.', session)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(server.logins(), 2)
        status = json.loads(self.outputs(req[1])[-1])
        self.assertTrue(status['open'])
        self.assertIn('console', status['listeners'])
        self.plan(self.provider, [])
        result = self.execute('Check after close.', session)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(server.logins(), 2)
        self.assertEqual(before, (config.read_bytes(), self.profiles.read_bytes()))

    def test_native_terminal(self):
        import fcntl
        import shlex
        import struct
        import termios
        from test_remote_terminal import RemoteProcess
        server = self.server(terminal=True)
        self.ini_desk()
        args = ['--attach', "session's name $1; echo"]
        child = RemoteProcess(self.home, [skills.BINARY, 'remote', '--dotdir', str(self.dotdir),
            '--ssh', 'desk', *args], wrapped=None, extra_env={'PATH': str(self.root)},
            winsize=(32, 90))
        try:
            child.until(b'32 90')
            fcntl.ioctl(child.master, termios.TIOCSWINSZ, struct.pack('HHHH', 37, 101, 0, 0))
            time.sleep(.2)
            os.write(child.master, b'hello terminal\r')
            child.until(b'37 101')
            child.until(b'reply:hello terminal')
            child.wait(17)
        finally:
            child.close()
        self.assertEqual(shlex.split((server.root / 'received').read_text()), ['snajpagent', *args])
        self.assertFalse(self.log.exists())
        self.assertEqual(server.logins(), 1)

    def test_commands_and_files(self):
        server = self.server()
        original = self.root / 'a b'
        original.write_bytes(os.urandom(110003))
        copy = self.root / 'c d'
        remote = str(server.root / 'file with spaces')
        command = 'printf "two words"; printf failed >&2; exit 7'
        requests = self.run_calls([
            ('ssh_exec', dict(endpoint='desk', command=command, yield_ms=5000)),
            ('scp', dict(endpoint='desk', direction='upload', local=str(original), remote=remote,
                         yield_ms=5000)),
            ('scp', dict(endpoint='desk', direction='download', local=str(copy), remote=remote,
                         yield_ms=5000))])
        result = self.outputs(requests[1])[-1]
        for marker in ('two words', 'failed', '7'):
            self.assertIn(marker, result)
        self.assertEqual(copy.read_bytes(), original.read_bytes())
        self.assertEqual(server.logins(), 3)
        session = next((self.dotdir / 'sessions').iterdir()).name
        self.plan(self.provider, [])
        again = self.execute('Inspect the completed commands.', session)
        self.assertEqual(again.returncode, 0, again.stderr)
        self.assertEqual(server.logins(), 3)

    def test_pins_and_identity(self):
        server = self.server()
        for name in ('other', None, 'host'):
            if name:
                server.pin(name)
            else:
                server.hosts.write_text('')
            if name == 'host':
                server.identity.chmod(0o644)
            before = server.hosts.read_bytes()
            requests = self.run_calls([('ssh_exec', dict(endpoint='desk',
                command='echo unexpectedly-ran', yield_ms=4000))])
            self.assertNotIn('unexpectedly-ran', self.outputs(requests[-1])[-1])
            self.assertEqual(server.hosts.read_bytes(), before)
            self.assertEqual(server.logins(), 0)

    @unittest.skipUnless(WITH_WG, 'linked WireGuard not built')
    def test_wireguard_resume(self):
        # A local control fixture stands in for an already running device. No
        # interface, configuration key or change to the host routing table.
        root = self.dotdir / 'wireguard'
        root.mkdir(mode=0o700)
        seen = []
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(str(root / 'outbound.sock'))
            listener.listen()
            listener.settimeout(7)

            def answer():
                for _ in range(3):
                    with listener.accept()[0] as child:
                        child.settimeout(3)
                        seen.append(child.recv(1))
                        child.sendall(b'\0')

            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                fixture = pool.submit(answer)
                self.run_calls([('wireguard', dict(action='up', endpoint='link', role='client'))])
                session = next((self.dotdir / 'sessions').iterdir()).name
                req = self.resume_calls(session, [
                    ('endpoints', dict(action='list')),
                    ('endpoints', dict(action='set', endpoint='lab', source='link')),
                    ('wireguard', dict(action='down', endpoint='lab', role='client')),
                    ('endpoints', dict(action='list'))])
                self.assertEqual(json.loads(self.outputs(req[1])[-1])['saved'],
                                 ['wireguard:link/client'])
                self.assertEqual(json.loads(self.outputs(req[-1])[-1])['saved'], [])
                fixture.result(timeout=3)
        self.assertEqual(seen, [b'U', b'U', b'D'])

    @unittest.skipUnless(WITH_WG, 'linked WireGuard not built')
    def test_wireguard(self):
        import base64
        secret = base64.b64encode(os.urandom(32)).decode()
        public = base64.b64encode(os.urandom(32)).decode()
        root = self.dotdir / 'wireguard'
        root.mkdir(mode=0o700)
        base = f'[Interface]\nAddress=10.72.0.1/24\nListenPort=51876\nPrivateKey={secret}\n'
        user = f'[Peer]\nPublicKey={public}\nAllowedIPs=10.72.0.2/32\n'
        client = user + 'Endpoint=127.0.0.1:51877\n'
        def check(file, role, text, valid=False, mode=0o600):
            cfg = root / (file + '.conf')
            cfg.write_text(text)
            cfg.chmod(mode)
            proc = subprocess.run([skills.BINARY, '--internal-wireguard', self.dotdir,
                                   file, role, 'check'], env=self.environment,
                                  capture_output=True, timeout=5)
            self.assertEqual(proc.stdout + proc.stderr, b'')
            self.assertEqual(proc.returncode, 0 if valid else 1)
        check('outbound', 'client', base + user)
        check('outbound', 'client', base + client, True)
        check('outbound', 'client', base + client, mode=0o644)
        check('inbound', 'server', base + user, True)
        check('inbound', 'server', base + user.rstrip(), True)
        check('inbound', 'server', base + user.rstrip() + '\0Bogus=off')
        check('inbound', 'server', base + user.replace('/32', '/0'))
        check('inbound', 'server', base + user + user)
        check('inbound', 'server', base + user + 'AllowedIPs=10.72.0.0/24\n')
        check('inbound', 'server', base + user + 'Bogus=off\n')
        peers = ''.join(f'[Peer]\nPublicKey={base64.b64encode(os.urandom(32)).decode()}'
                        f'\nAllowedIPs=10.73.{i//256}.{i%256}/32\n' for i in range(1024))
        check('inbound', 'server', base + peers, True)
        for role, name in [('client', 'outbound'), ('server', 'inbound')]:
            check(name, role, base + f'PostUp=touch {self.log}\n' + client)
        # Never pass a valid profile to up outside the opt-in namespace test.
        requests = self.run_calls([('wireguard', dict(endpoint='link', role=role, action=action))
            for role in ('client', 'server') for action in ('up', 'status', 'down')])
        self.assertNotIn(secret, str(requests))
        self.assertNotIn(secret.encode(), b''.join(p.read_bytes() for p in
            (self.dotdir / 'sessions').rglob('journal.bin')))

    @unittest.skipUnless(WITH_SSH, 'linked SSH not built')
    def test_fail_closed(self):
        calls = [('ssh_exec', dict(endpoint='missing', command='pwd')),
                 ('ssh_exec', dict(endpoint='desk', command='pwd', password='inline')),
                 ('route', dict(endpoint='store', service='api', action='add')),
                 ('scp', dict(endpoint='desk', direction='download', local='/a', remote='/*')),
                 ('wireguard', dict(endpoint='desk', role='server', action='up')),
                 ('wireguard', dict(endpoint='link', role='server', action='dump'))]
        if WITH_VNC:
            calls.append(('vnc', dict(endpoint='desk', action='click', x=0)))
        if not WITH_WG:
            calls = [c for c in calls if c[0] != 'wireguard']
        requests = self.run_calls(calls)
        self.assertFalse(self.log.exists())
        self.assertIn('Unknown endpoint', str(self.outputs(requests[-1])))
        if WITH_WG:
            self.assertIn('not configured', str(self.outputs(requests[-1])))
        denied = [('ssh_exec', dict(endpoint='desk', command='pwd')),
                  ('scp', dict(endpoint='desk', direction='upload', local='/a', remote='/b')),
                  ('ssh_tunnel', dict(endpoint='desk', action='open')),
                  ('route', dict(endpoint='desk', service='api', action='add')),
                  ('wireguard', dict(endpoint='link', role='server', action='up'))]
        if WITH_VNC:
            denied.append(('vnc', dict(endpoint='desk', action='screen')))
        if not WITH_WG:
            denied = [c for c in denied if c[0] != 'wireguard']
        readonly = self.run_calls(denied, '/ro list capabilities')
        self.assertTrue({name for name, args in denied}.issubset(
            {t.get('name') for t in readonly[0]['tools']}))
        self.assertFalse(self.log.exists())
        for request in readonly[1:]:
            self.assertIn('read-only', str(self.outputs(request)[-1]))

    def desktop_password(self, value='fixture\r\n'):
        password = self.dotdir / 'desk.vnc'
        password.write_bytes(value.encode())
        password.chmod(0o600)
        return password

    def run_direct_desktop(self, cases, calls, apple=None, tunnel=False):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen()
            listener.settimeout(8)
            profiles = json.loads(self.profiles.read_text())
            profiles['desk'].update(host='127.0.0.1', vnc_direct=not tunnel,
                                    vnc_port=listener.getsockname()[1])
            if apple:
                profiles['desk']['vnc_user'] = 'fixture-user'
            self.profiles.write_text(json.dumps(profiles))

            def serve():
                try:
                    for case, minor in cases:
                        with listener.accept()[0] as peer:
                            peer.settimeout(8)
                            with peer.makefile('rb') as reader, peer.makefile('wb') as writer:
                                vnc_fixture.Peer(reader, writer).run(case, minor, apple)
                finally:
                    listener.close()

            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                fixture = pool.submit(serve)
                operations = [('vnc', dict(endpoint='desk', **args)) for args in calls]
                if tunnel:
                    operations.insert(0, ('ssh_tunnel', dict(action='open', endpoint='desk')))
                    operations.append(('ssh_tunnel', dict(action='close', endpoint='desk')))
                results = self.run_calls(operations)
                fixture.result(timeout=10)
        self.assertFalse(self.log.exists(), 'direct VNC launched a host utility')
        return results

    @unittest.skipUnless(WITH_VNC, 'linked VNC not built')
    def test_desktop_direct(self):
        self.desktop_password()
        cases = [('connect', 3), ('screen', 8), ('screen-scaled', 8), ('click', 8), ('key', 8),
                 ('type', 8), ('bad-click', 8), ('bad-key', 8), ('bad-type', 8), ('screen-bad', 8),
                 ('rejected', 8), ('missing-auth', 8), ('unconfirmed', 8)]
        req = self.run_direct_desktop(cases, [
            dict(action='connect'), dict(action='screen'), dict(action='screen'),
            dict(action='click', x=1, y=0), dict(action='key', key='Cmd+c'),
            dict(action='type', text='eé'), dict(action='click', x=2, y=0),
            dict(action='key', key='Cmd+NotAKeysym'), dict(action='type', text='e🚀'),
            dict(action='screen'), dict(action='connect'), dict(action='connect'),
            dict(action='click', x=1, y=0),
        ])
        for index in (1, 4, 5, 6):
            self.assertIn('2x1 desktop. Connection closed.', self.outputs(req[index])[-1])
        self.assertEqual(vnc_fixture.first_pixel_png(req[2]), (2, 1, b'\x12\x34\x56\xff'))
        self.assertEqual(vnc_fixture.first_pixel_png(req[3]), (1600, 2, b'\x12\x34\x56\xff'))
        for index, message in enumerate(('Click is outside', 'Unknown VNC key',
                                         'Unsupported VNC text', 'Invalid VNC rectangle',
                                         'authentication rejected', 'does not offer classic',
                                         'desktop connection closed'), 7):
            self.assertIn(message, self.outputs(req[index])[-1])
        self.assertNotIn('PRIVATE_REASON', str(req))

    @unittest.skipUnless(WITH_VNC and shutil.which('openssl'), 'requires VNC and fixture OpenSSL')
    def test_desktop_apple(self):
        openssl = shutil.which('openssl')
        key = self.root / 'fixture.pem'
        subprocess.run([openssl, 'genrsa', '-out', str(key), '2048'], capture_output=True,
                       check=True, timeout=10)
        der = subprocess.run([openssl, 'rsa', '-in', str(key), '-RSAPublicKey_out', '-outform',
                              'DER'], capture_output=True, check=True, timeout=5).stdout
        self.desktop_password('fixture-é')
        req = self.run_direct_desktop([('connect', 8)], [dict(action='connect')],
                                      apple=(openssl, key, der))
        self.assertIn('2x1 desktop. Connection closed.', self.outputs(req[-1])[-1])
        self.assertNotIn('fixture-é', str(req))
        self.assertNotIn('fixture-user', str(req))

    @unittest.skipUnless(WITH_VNC, 'linked VNC not built')
    def test_desktop_private_file(self):
        profiles = json.loads(self.profiles.read_text())
        profiles['desk']['vnc_direct'] = True
        self.profiles.write_text(json.dumps(profiles))
        password = self.desktop_password()
        password.chmod(0o644)
        private = password.with_suffix('.private')
        private.write_text('fixture')
        private.chmod(0o600)

        def connect():
            req = self.run_calls([('vnc', dict(endpoint='desk', action='connect'))])
            self.assertFalse(self.log.exists(), 'started SSH before validating password')
            return self.outputs(req[-1])[-1]

        self.assertIn('private, owned', connect())
        password.unlink()
        password.symlink_to(private)
        self.assertIn('private, owned', connect())
        password.unlink()
        self.desktop_password('too-long-password')
        self.assertIn('up to eight ASCII', connect())
        self.desktop_password('nul\0password')
        self.assertIn('Invalid VNC password file', connect())

    @unittest.skipUnless(WITH_VNC, 'linked VNC not built')
    def test_desktop_ssh_mux_and_validation(self):
        self.desktop_password()
        server = self.server()
        req = self.run_direct_desktop([('screen', 8)], [dict(action='click', x=-1, y=0),
            dict(action='screen', text='invalid'),
            dict(action='screen', x=None, y=None, key=None, text=None)], tunnel=True)
        for r in req[2:4]:
            self.assertIn('Invalid VNC', self.outputs(r)[-1])
        self.assertEqual(vnc_fixture.first_pixel_png(req[4]), (2, 1, b'\x12\x34\x56\xff'))
        self.assertEqual(server.logins(), 1)

    def test_routes(self):
        server = self.server()
        original = self.root / 'original'
        original.write_text('contents')
        remote = server.root / 'uploaded'
        self.randomize_ports()
        calls = [('ssh_tunnel', dict(endpoint='desk', action='open')),
                 ('route', dict(endpoint='desk', service='bad', action='add')),
                 ('route', dict(endpoint='desk', service='api', action='add', port=9000)),
                 ('route', dict(endpoint='desk', service='irc-client', action='add')),
                 ('route', dict(endpoint='desk', service='irc-server', action='add')),
                 ('route', dict(endpoint='desk', service='console', action='add')),
                 ('route', dict(endpoint='desk', service='irc-client', action='remove')),
                 ('ssh_exec', dict(endpoint='desk', command='pwd')),
                 ('scp', dict(endpoint='desk', direction='upload', local=str(original),
                              remote=str(remote), yield_ms=5000)),
                 ('ssh_tunnel', dict(endpoint='desk', action='status')),
                 ('ssh_tunnel', dict(endpoint='desk', action='close'))]
        req = self.run_calls(calls)
        active = json.loads(self.outputs(req[-2])[-1])
        self.assertEqual(set(active['listeners']), {'irc-server', 'console'})
        self.assertFalse(json.loads(self.outputs(req[-1])[-1])['open'])
        self.assertEqual(server.logins(), 1)
        self.assertEqual(remote.read_text(), 'contents')
        self.assertFalse(Path(active['listeners']['console']).parent.exists())

    def test_explicit_route_listener(self):
        address = os.environ.get('SNAJPAGENT_TEST_IPV4', '127.0.0.2')
        with socket.socket() as probe:
            try:
                probe.bind((address, 0))
            except OSError:
                if 'SNAJPAGENT_TEST_IPV4' in os.environ:
                    raise
                self.skipTest(f'{address} is not assigned on this host')
            port = probe.getsockname()[1]
        self.server()
        profiles = json.loads(self.profiles.read_text())
        profiles['desk']['services']['api'].update(bind=address, local=port)
        self.profiles.write_text(json.dumps(profiles))
        req = self.run_calls([('ssh_tunnel', dict(endpoint='desk', action='open')),
                              ('route', dict(endpoint='desk', service='api', action='add')),
                              ('ssh_tunnel', dict(endpoint='desk', action='status')),
                              ('route', dict(endpoint='desk', service='api', action='remove')),
                              ('ssh_tunnel', dict(endpoint='desk', action='status'))])
        self.assertEqual(json.loads(self.outputs(req[-3])[-1])['listeners']['api'], f'{address}:{port}')
        self.assertNotIn('api', json.loads(self.outputs(req[-1])[-1])['listeners'])

    def randomize_ports(self):
        profiles = json.loads(self.profiles.read_text())
        desk = profiles['desk']
        desk.update(irc_local=ssh_fixture.port(), irc_remote=ssh_fixture.port())
        desk['services']['api']['local'] = ssh_fixture.port()
        self.profiles.write_text(json.dumps(profiles))

    def test_startup(self):
        with (self.dotdir / 'config.ini').open('a') as f:
            print('[tool]\nconnect=desk/api\nconnect=desk/irc-client', file=f)
        server = self.server()
        self.randomize_ports()
        req = self.run_calls([('ssh_tunnel', dict(endpoint='desk', action='status'))])
        self.assertEqual(set(json.loads(self.outputs(req[1])[-1])['listeners']),
                         {'api', 'irc-client'})
        self.assertEqual(server.logins(), 1)
        self.run_calls([])
        self.assertEqual(server.logins(), 2)
        with (self.dotdir / 'config.ini').open('a') as f:
            print('connect=desk/missing', file=f)
        result = self.execute('Invalid service')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Unknown startup', result.stderr)
        self.assertEqual(server.logins(), 2)

    @unittest.skipUnless(WITH_SSH, 'linked SSH not built')
    def test_interrupt_dial(self):
        with (self.dotdir / 'config.ini').open('a') as f:
            print('[tool]\nconnect=desk/api', file=f)
        listener = socket.socket()
        self.addCleanup(listener.close)
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        listener.settimeout(6)
        profiles = json.loads(self.profiles.read_text())
        profiles['desk'].update(host='127.0.0.1', port=listener.getsockname()[1])
        self.profiles.write_text(json.dumps(profiles))
        req = self.plan(self.provider, [])
        with subprocess.Popen([skills.BINARY, '--dotdir', str(self.dotdir), '-e', '--', 'Hi'],
                env=self.environment, cwd=self.workspace, stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
            try:
                listener.accept()[0].close()
                with listener.accept()[0]:
                    process.send_signal(signal.SIGINT)
                    _, error = process.communicate(timeout=4)
                self.assertEqual(process.returncode, 130, error)
                self.assertIn('Retrying', error)
                self.assertFalse(req)
            finally:
                if process.poll() is None:
                    process.kill()

    def test_private_provider_and_mcp_routes(self):
        from test_mcp import MCPServer
        server = self.server()
        fixture = MCPServer()
        self.addCleanup(fixture.close)
        self.ini_desk(f'[service desk/model]\nremote={self.provider.port}\n'
                      f'[service desk/catalog]\nremote={fixture.server.server_address[1]}\n')
        config = self.dotdir / 'config.ini'
        config.write_text(config.read_text().replace(
            f'base_url=http://127.0.0.1:{self.provider.port}',
            'base_url=http://127.0.0.1:39101\nroute=desk/model') +
            '[mcp fixture]\nurl=http://127.0.0.1:39102/mcp\nroute=desk/catalog\n')
        calls = [('mcp_details', {'server': 'fixture'}),
                 ('route', dict(endpoint='desk', service='model', action='remove')),
                 ('ssh_tunnel', dict(endpoint='desk', action='close'))]
        fresh = self.run_calls(calls)
        session = next((self.dotdir / 'sessions').iterdir()).name
        for req in (fresh, self.resume_calls(session, calls)):
            self.assertTrue(any(t.get('name', '').startswith('mcp_w_') for t in req[1]['tools']))
            self.assertIn('startup configuration', self.outputs(req[-1])[-1])
            self.assertIn('startup configuration', self.outputs(req[-2])[-1])
        self.assertEqual(server.logins(), 2)
        self.assertTrue(any(r['method'] == 'tools/list' for r, _ in fixture.requests))
        before = len(fixture.requests)
        self.fragment('30-policy.ini', '[remote]\nssh=false\n')
        pending = self.plan(self.provider, [])
        failed = self.execute('Inspect without SSH.', session)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn('disabled in [remote]', failed.stderr)
        self.assertFalse(pending)
        self.assertEqual(len(fixture.requests), before)
        terminal = subprocess.run([skills.BINARY, 'remote', '--dotdir', str(self.dotdir),
            '--ssh', 'desk'], env=self.environment, capture_output=True, timeout=5)
        self.assertNotEqual(terminal.returncode, 0)
        self.assertIn(b'SSH disabled', terminal.stderr)
        self.assertEqual(server.logins(), 2)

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
