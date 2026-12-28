#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the tool catalog, process journal and desktop image path without a network peer."""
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

WITH_VNC = os.environ.get("SNAJPAGENT_TEST_WITH_VNC", "1") == "1"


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
                     'irc_local': 7100, 'irc_remote': 7200,
                     'services': {'console': {'socket': '/private/console.sock'},
                                  'api': {'local': 7111, 'remote': 7222}}},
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
if '-L' in sys.argv and 'MODEL_SOCKET' in os.environ:
    path, host, port = sys.argv[sys.argv.index('-L') + 1].split(':')
    assert host == '127.0.0.1'
    os.symlink(os.environ[{'9001': 'MODEL_SOCKET', '9002': 'CATALOG_SOCKET'}[port]], path)
if '-qMNT' in sys.argv:
    import socket, time
    if os.getenv('FAIL_DIAL') or (os.getenv('FAIL_ONCE') and
            len(open(os.environ['LOG']).readlines()) == 1):
        sys.exit(1)
    sock = socket.socket(socket.AF_UNIX)
    sock.bind(next(a.split('=', 1)[1] for a in sys.argv if a.startswith('ControlPath=')))
    sock.listen()
    time.sleep(20)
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
            for action in ('up', 'status', 'down'):
                calls.append(('wireguard', dict(endpoint='link', role=role, action=action)))
        requests = self.run_calls(calls)
        tools = {t.get('name'): t for t in requests[0]['tools']}
        self.assertNotIn('remote', tools)
        expected = [('route', ['desk']), ('wireguard', ['link']), ('ssh_tunnel', ['desk', 'store']),
                    ('ssh_exec', ['desk', 'store']), ('scp', ['desk', 'store'])]
        if WITH_VNC:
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
        self.assertNotIn('ssh_irc', tools)
        self.assertIn('local 7100 -> remote 7200', str(tools['route']))
        self.assertIn('local 7100 <- remote 7200', str(tools['route']))
        self.assertIn('console (Unix socket)', str(tools['route']))
        self.assertNotIn('/private/console', str(tools['route']))
        self.assertNotIn('irc-ui-secret', str(self.outputs(requests[-1])))
        # A profile failure may echo private material; even successful hooks
        # should stay out of provider output and the command journal.
        self.assertNotIn('called wg-quick', str(requests[-1]['input']))
        self.assertIn('called wg ', str(requests[-1]['input']))
        argv = [json.loads(line) for line in self.log.read_text().splitlines()]
        self.assertEqual(len(argv), len(calls))
        for args in argv[:3]:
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
        for start, device in [(3, 'outbound'), (6, 'inbound')]:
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
                 ('route', dict(endpoint='store', service='api', action='add')),
                 ('scp', dict(endpoint='desk', direction='download', local='/a', remote='/*')),
                 ('wireguard', dict(endpoint='desk', role='server', action='up')),
                 ('wireguard', dict(endpoint='link', role='server', action='dump'))]
        if WITH_VNC:
            calls.append(('vnc', dict(endpoint='desk', action='click', x=0)))
        requests = self.run_calls(calls)
        self.assertFalse(self.log.exists())
        self.assertIn('Unknown endpoint', str(self.outputs(requests[-1])))
        self.assertIn('not configured', str(self.outputs(requests[-1])))
        denied = [('ssh_exec', dict(endpoint='desk', command='pwd')),
                  ('scp', dict(endpoint='desk', direction='upload', local='/a', remote='/b')),
                  ('ssh_tunnel', dict(endpoint='desk', action='open')),
                  ('route', dict(endpoint='desk', service='api', action='add')),
                  ('wireguard', dict(endpoint='link', role='server', action='up'))]
        if WITH_VNC:
            denied.append(('vnc', dict(endpoint='desk', action='screen')))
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

    def run_direct_desktop(self, cases, calls, apple=None):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen()
            listener.settimeout(8)
            profiles = json.loads(self.profiles.read_text())
            profiles['desk'].update(host='127.0.0.1', vnc_direct=True,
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
                results = self.run_calls([('vnc', dict(endpoint='desk', **args)) for args in calls])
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
        ssh = self.root / 'ssh'
        script = ssh.read_text()
        fixture = Path(vnc_fixture.__file__).resolve()
        script = script.replace("os.environ['LOG']", repr(str(self.log)))
        # SSH for VNC receives its own restricted environment without the fixture's LOG variable.
        script = script.replace("if '-L' in sys.argv", f"""if '-W' in sys.argv:
    assert 'LOG' not in os.environ
    print('PRIVATE_SSH_ERROR', file=sys.stderr)
    os.execv({sys.executable!r}, [{sys.executable!r}, {str(fixture)!r}, 'screen'])
if '-L' in sys.argv""")
        ssh.write_text(script)
        calls = [('vnc', dict(endpoint='desk', **args)) for args in (
            dict(action='click', x=-1, y=0), dict(action='screen', text='invalid'),
            dict(action='screen', x=None, y=None, key=None, text=None))]
        req = self.run_calls([('ssh_tunnel', dict(action='open', endpoint='desk')), *calls,
                              ('ssh_tunnel', dict(action='close', endpoint='desk'))])
        for r in req[2:4]:
            self.assertIn('Invalid VNC', self.outputs(r)[-1])
        self.assertEqual(vnc_fixture.first_pixel_png(req[4]), (2, 1, b'\x12\x34\x56\xff'))
        self.assertNotIn('PRIVATE_SSH_ERROR', str(req))
        master, stream = [json.loads(line) for line in self.log.read_text().splitlines()]
        control = next(a for a in master if a.startswith('ControlPath='))
        self.assertIn(control, stream)
        self.assertIn('-oProxyCommand=/usr/bin/false', stream)
        self.assertIn('-oStrictHostKeyChecking=yes', stream)
        self.assertEqual(stream[-3:], ['-W', '127.0.0.1:5901', 'desk.invalid'])

    def test_routes(self):
        calls = [('ssh_tunnel', dict(endpoint='desk', action='open')),
                 ('route', dict(endpoint='desk', service='bad', action='add')),
                 ('route', dict(endpoint='desk', service='api', action='add', port=9000)),
                 ('route', dict(endpoint='desk', service='irc-client', action='add')),
                 ('route', dict(endpoint='desk', service='irc-server', action='add')),
                 ('route', dict(endpoint='desk', service='console', action='add')),
                 ('route', dict(endpoint='desk', service='irc-client', action='remove')),
                 ('ssh_exec', dict(endpoint='desk', command='pwd')),
                 ('scp', dict(endpoint='desk', direction='upload', local='/a', remote='/b')),
                 ('ssh_tunnel', dict(endpoint='desk', action='status')),
                 ('ssh_tunnel', dict(endpoint='desk', action='close'))]
        req = self.run_calls(calls)
        active = json.loads(self.outputs(req[-2])[-1])
        self.assertEqual(set(active['listeners']), {'irc-server', 'console'})
        self.assertFalse(json.loads(self.outputs(req[-1])[-1])['open'])
        master, client, server, console, cancel, run, copy = [json.loads(line)
            for line in self.log.read_text().splitlines()]
        control = next(a for a in master if a.startswith('ControlPath='))
        for args in (client, server, console, cancel):
            self.assertEqual(args[args.index('-S') + 1], control.split('=', 1)[1])
        for args in (run, copy):
            self.assertIn(control, args)
            self.assertIn('-oProxyCommand=/usr/bin/false', args)
        self.assertEqual(client[-4:-2], ['-L', '127.0.0.1:7100:127.0.0.1:7200'])
        self.assertEqual(server[-4:-2], ['-R', '127.0.0.1:7200:127.0.0.1:7100'])
        self.assertEqual(console[-3], active['listeners']['console'] + ':/private/console.sock')
        self.assertIn('cancel', cancel)
        self.assertFalse(Path(active['listeners']['console']).parent.exists())

    def test_startup(self):
        with (self.dotdir / 'config.ini').open('a') as f:
            print('[tool]\nconnect=desk/api\nconnect=desk/irc-client', file=f)
        self.environment['FAIL_ONCE'] = 'yes'
        req = self.run_calls([('ssh_tunnel', dict(endpoint='desk', action='status'))])
        self.assertEqual(set(json.loads(self.outputs(req[1])[-1])['listeners']),
                         {'api', 'irc-client'})
        self.assertEqual(self.log.read_text().count('-qMNT'), 2)
        self.run_calls([])
        self.assertEqual(self.log.read_text().count('-qMNT'), 3)
        with (self.dotdir / 'config.ini').open('a') as f:
            print('connect=desk/missing', file=f)
        result = self.execute('Invalid service')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Unknown startup', result.stderr)
        self.assertEqual(self.log.read_text().count('-qMNT'), 3)

    def test_interrupt_dial(self):
        with (self.dotdir / 'config.ini').open('a') as f:
            print('[tool]\nconnect=desk/api', file=f)
        self.environment['FAIL_DIAL'] = 'yes'
        req = self.plan(self.provider, [])
        with subprocess.Popen([skills.BINARY, '--dotdir', str(self.dotdir), '-e', '--', 'Hi'],
                env=self.environment, cwd=self.workspace, stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
            try:
                for _ in range(100):
                    if self.log.exists() and self.log.read_text().count('-qMNT') >= 2:
                        break
                    time.sleep(.05)
                process.send_signal(signal.SIGINT)
                _, error = process.communicate(timeout=4)
                self.assertEqual(process.returncode, 130, error)
                self.assertIn('Retrying', error)
                self.assertGreaterEqual(self.log.read_text().count('-qMNT'), 2)
                self.assertFalse(req)
            finally:
                if process.poll() is None:
                    process.kill()

    def test_private_provider_and_mcp_routes(self):
        import socketserver
        import tempfile
        import threading
        from test_mcp import MCPServer

        # No TCP server listens on the URL ports in this test. The ssh stand-in
        # links the requested private listeners to these two real HTTP handlers.
        fixture = MCPServer()
        self.addCleanup(fixture.close)
        short = tempfile.TemporaryDirectory(dir='/tmp')
        self.addCleanup(short.cleanup)
        for name, http in [('model', self.provider.server), ('catalog', fixture.server)]:
            target = str(Path(short.name) / name)
            server = socketserver.ThreadingUnixStreamServer(target, http.RequestHandlerClass)
            server.daemon_threads = True
            self.addCleanup(server.server_close)
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            self.addCleanup(thread.join)
            self.addCleanup(server.shutdown)
            self.environment[name.upper() + '_SOCKET'] = target
        profiles = json.loads(self.profiles.read_text())
        profiles['desk']['services'].update(model={'remote': 9001}, catalog={'remote': 9002})
        self.profiles.write_text(json.dumps(profiles))
        config = self.dotdir / 'config.ini'
        config.write_text(config.read_text().replace(
            f'base_url=http://127.0.0.1:{self.provider.port}',
            'base_url=http://127.0.0.1:39101\nroute=desk/model') +
            '[mcp fixture]\nurl=http://127.0.0.1:39102/mcp\nroute=desk/catalog\n')
        for _ in range(2):
            req = self.run_calls([('mcp_details', {'server': 'fixture'}),
                                  ('route', dict(endpoint='desk', service='model', action='remove')),
                                  ('ssh_tunnel', dict(endpoint='desk', action='close'))])
            self.assertTrue(any(t.get('name', '').startswith('mcp_w_') for t in req[1]['tools']))
            self.assertIn('startup configuration', self.outputs(req[-1])[-1])
            self.assertIn('startup configuration', self.outputs(req[-2])[-1])
        argv = [json.loads(line) for line in self.log.read_text().splitlines()]
        self.assertEqual(len([a for a in argv if '-qMNT' in a]), 2)
        listeners = [a[a.index('-L') + 1].split(':')[0] for a in argv if '-L' in a]
        self.assertEqual(len(set(listeners)), 4)
        self.assertFalse(any(Path(p).parent.exists() for p in listeners))
        self.assertTrue(any(r['method'] == 'tools/list' for r, _ in fixture.requests))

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
