# SPDX-License-Identifier: GPL-2.0-only
"""Independent TLS peers, real IRC owners and the two loopback web frontends."""

import os
import shutil
import socket
import ssl
import subprocess
import time
import unittest
from urllib.parse import urlsplit

from test_web import Terminal, owners


def identity(root, name, san='DNS:localhost,IP:127.0.0.1'):
    cert, key = root / (name + '.pem'), root / (name + '.key')
    conf = root / (name + '.cnf')
    conf.write_text('[req]\nprompt=no\ndistinguished_name=dn\nx509_extensions=ext\n'
                    f'[dn]\nCN={name}\n[ext]\nsubjectAltName={san}\n'
                    'basicConstraints=critical,CA:TRUE\n'
                    'keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign\n'
                    'extendedKeyUsage=serverAuth\n')
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                    '-keyout', str(key), '-out', str(cert), '-config', str(conf)],
                   capture_output=True, check=True, timeout=12)
    key.chmod(0o600)
    return cert, key


@unittest.skipUnless(shutil.which('openssl'), 'openssl for ephemeral test certificates')
class Secure(Terminal):
    def setUp(self):
        super().setUp()
        self.cert, self.key = identity(self.home, 'local')
        self.config = self.state / 'config.ini'
        self.base = self.config.read_text()
        self.configure(self.cert)
        self.tls = ssl.create_default_context(cafile=str(self.cert))

    def configure(self, ca):
        self.config.write_text(self.base + f'\n[tls]\ncertificate = {self.cert}\n'
                               f'private_key = {self.key}\nirc_ca = {ca}\n')

    def irc(self, role, port):
        args = [owners.BINARY, '--dotdir', self.state, role, f'ircs://127.0.0.1:{port}',
                '-n', 'model', '-o', 'person', '-r', 'lab']
        process = owners.RemoteProcess(self.home, args, wrapped=None, extra_env=self.env)
        self.addCleanup(process.close)
        return process

    def accept(self, listener):
        raw, _ = listener.accept()
        self.addCleanup(raw.close)
        raw.settimeout(4)
        return raw

    def test_client_verifies_both_identities_and_reconnects(self):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.settimeout(6)
            listener.listen()
            self.irc('-c', listener.getsockname()[1])
            server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            server.load_cert_chain(self.cert, self.key)
            peers, nicks = [], set()
            for i in range(3):
                peer = server.wrap_socket(self.accept(listener), server_side=True)
                self.addCleanup(peer.close)
                peers.append(peer)
                wire = b''
                while b'USER ' not in wire:
                    data = peer.recv(4096)
                    self.assertTrue(data)
                    wire += data
                self.assertIn(b'CAP LS 302\r\n', wire)
                nick = wire.split(b'NICK ')[1].split(b'\r\n')[0]
                nicks.add(nick)
                if i == 1:
                    self.assertEqual(nicks, {b'model', b'person'})
                    peers[0].close()

    def test_wrong_name(self):
        cert, key = identity(self.home, 'wrong', 'DNS:other.invalid')
        self.configure(cert)
        self.reject(cert, key)

    def test_unknown_ca(self):
        self.reject(*identity(self.home, 'foreign'))

    def reject(self, cert, key):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.settimeout(6)
            listener.listen()
            self.irc('-c', listener.getsockname()[1])
            server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            server.load_cert_chain(cert, key)
            for _ in range(3):
                raw = self.accept(listener)
                self.assertEqual(raw.recv(1, socket.MSG_PEEK), b'\x16')
                with self.assertRaises((ssl.SSLError, ConnectionResetError)):
                    with server.wrap_socket(raw, server_side=True):
                        self.fail('accepted invalid certificate')

    def test_tls_only_server(self):
        port = owners.harness.free_loopback_port()
        process = self.irc('-s', port)
        end = time.monotonic() + 5
        while True:
            try:
                stalled = socket.create_connection(('127.0.0.1', port), timeout=3)
                self.addCleanup(stalled.close)
                break
            except ConnectionRefusedError:
                if time.monotonic() > end or process.process.poll() is not None:
                    self.fail('no IRC listener')
                time.sleep(.025)
        with socket.create_connection(('127.0.0.1', port), timeout=3) as raw:
            raw.sendall(b'NICK bad\r\nUSER bad 0 * :bad\r\n')
            try:
                self.assertNotIn(b' 001 ', raw.recv(4096))
            except ConnectionResetError:
                pass
        versions = [ssl.TLSVersion.TLSv1_2]
        if ssl.HAS_TLSv1_3:
            versions.append(ssl.TLSVersion.TLSv1_3)
        for version in versions:
            self.tls.maximum_version = self.tls.minimum_version = version
            with socket.create_connection(('127.0.0.1', port), timeout=4) as raw:
                with self.tls.wrap_socket(raw, server_hostname='127.0.0.1') as peer:
                    peer.sendall(b'NICK tester\r\nUSER tester 0 * :test\r\n')
                    wire = b''
                    while b' 001 tester ' not in wire:
                        data = peer.recv(4096)
                        self.assertTrue(data)
                        wire += data
                    peer.sendall(b'PING :alive\r\n' * 340)
                    while wire.count(b'PONG ') < 340:
                        data = peer.recv(16384)
                        self.assertTrue(data)
                        wire += data


@unittest.skipUnless(os.getenv('SNAJPAGENT_TEST_WITH_VM', '1') == '1', 'requires VM')
class WebTLS(Terminal):
    def setUp(self):
        super().setUp()
        if not shutil.which('openssl'):
            self.skipTest('openssl for ephemeral test certificates')
        self.cert, self.key = identity(self.home, 'web')
        self.config = self.state / 'config.ini'
        self.base = self.config.read_text()
        self.config.write_text(self.base + f'\n[tls]\ncertificate = {self.cert}\n'
                               f'private_key = {self.key}\n')
        self.tls = ssl.create_default_context(cafile=str(self.cert))

    def refused(self, *args):
        process = subprocess.run([owners.BINARY, *args, '--dotdir', self.state],
                                 capture_output=True, cwd=self.home, env=self.env, timeout=5)
        self.assertNotEqual(process.returncode, 0)
        self.assertNotIn(b'://127.', process.stdout)

    def test_private_matching_key_required(self):
        self.key.chmod(0o644)
        self.refused('-w')
        _, other = identity(self.home, 'wrong')
        other.replace(self.key)
        self.refused('vm', '-w')
        self.key.unlink()
        self.refused('-w')

    def test_workspace_origin_and_no_downgrade(self):
        self.start('vm', '-N', 'lab', '-w')
        with socket.create_connection(('127.0.0.1', urlsplit(self.url).port), timeout=4):
            self.request('/open', b'24 100', 403, dict(self.headers, Origin='http://' + self.host))
            self.request('/open', b'24 100', 403, {})
            self.assertGreater(len(self.request('/terminal.js', method='GET').read()), 16384)
            self.connect(True)
            self.wait('New session')
            self.request('/input', b':qa\r')
            self.assertEqual(self.process.wait(timeout=8), 0)
        self.config.write_text(self.base)
        self.refused('vm', '--resume', 'lab')

    def test_session_prompt(self):
        self.start('-w', '-N', 'secure')
        self.connect(False)
        self.wait('›')
        self.request('/input', b'hello\r')
        self.wait('Local test answer.')
        self.request('/input', b'/exit\r')
        self.assertEqual(self.process.wait(timeout=8), 0)


if __name__ == '__main__':
    unittest.main()
