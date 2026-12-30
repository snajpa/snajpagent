#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise IPMI dispatch, named inventory and wire selection on loopback only."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import unittest

BINARY = os.path.abspath(sys.argv.pop(1))
ENABLED = ' ipmi ' in subprocess.check_output([BINARY, '-h'], text=True, stderr=subprocess.STDOUT)


@unittest.skipUnless(ENABLED, 'IPMI not linked')
class IPMI(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        conf = self.root / 'config.d'
        conf.mkdir(mode=0o700)
        self.conf = conf / '15-bmc.ini'
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(self.udp.close)
        self.udp.bind(('127.0.0.1', 0))
        self.base = ('[ipmi rack]\nhost=127.0.0.1\nuser=demo\n'
                     f'port={self.udp.getsockname()[1]}\n')
        self.reference = 'password=${LAB_IPMI}\n'
        self.secret = 'FixtureOnly-NoLog'
        self.env = dict(PATH='/absent', HOME=str(self.root), LAB_IPMI=self.secret)
        self.write(self.base + self.reference)
        self.cli = [BINARY, 'ipmi', '--dotdir', str(self.root)]

    def write(self, text):
        self.conf.write_text(text)
        self.conf.chmod(0o600)

    def reject(self, command, reason=''):
        result = subprocess.run(self.cli + command.split(), env=self.env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=4)
        self.assertIn(result.returncode, (1, 2), result.stdout)
        self.assertIn(reason, result.stdout)
        self.assertNotIn(self.secret, result.stdout)
        self.udp.setblocking(False)
        with self.assertRaises(BlockingIOError):
            self.udp.recv(1024)

    def test_controller_permissions(self):
        self.reject('other power status', 'unknown controller')
        for command in ('power cycle', 'power on', 'power off', 'power reset', 'power soft',
                        'chassis bootdev pxe options=efiboot', 'chassis identify 5'):
            self.reject('rack ' + command, 'control disabled')
        self.reject('rack sol deactivate', 'SOL disabled')
        for switch in ('enabled', 'ipmi'):
            self.write(self.base + self.reference + f'[remote]\n{switch}=false\n')
            self.reject('rack power status', 'disabled')

    def test_strict_commands(self):
        self.write(self.base + self.reference + 'control=true\nsol=true\n')
        for command in ('power', 'power off extra', 'power status -H machine', 'raw 1',
                        'sol set enabled true', 'sensor thresh', 'sdr dump file', 'sel clear',
                        'sel time set now', 'sel save file', 'fru read 0 file', 'user list',
                        'chassis bootdev disk options=persistent', 'mc reset cold'):
            self.reject('rack ' + command, 'usage:')

    def test_strict_configuration(self):
        self.conf.chmod(0o644)
        self.reject('rack mc info')
        for option in ('port=2', 'control=yes', 'sol=maybe', 'user=bad', 'privilege=all',
                       'interface=bogus', 'interface=open', 'cipher=0', 'cipher=16', 'device=0',
                       'interface=lan\ncipher=3', 'interface=lan\nsol=true', '[ipmi rack]'):
            self.write(self.base + self.reference + option + '\n')
            self.reject('rack mc info')
        for password in (self.secret, f'"{self.secret}"', './file', '${BAD VAR}'):
            self.write(self.base + 'password=' + password)
            self.reject('rack mc info')
        self.write('[ipmi rack]\ninterface=open\ndevice=10000\n')
        self.reject('rack mc info', 'invalid')

    def test_password_constraints(self):
        self.write(self.base + self.reference + 'interface=lan\n')
        self.reject('rack sensor list', 'lan: 16')
        self.write(self.base + self.reference)
        self.env['LAB_IPMI'] = 'Z' * 21
        self.reject('rack sdr list', '20 bytes')
        del self.env['LAB_IPMI']
        self.reject('rack fru print', 'password unavailable')
        path = self.root / 'private key'
        path.write_text(self.secret + '\n')
        path.chmod(0o644)
        self.write(self.base + f'password={path}\n')
        self.reject('rack sel list', 'password unavailable')

    def test_loopback(self):
        # Stop after the first packet. No external service, route or hardware.
        for options, command in (('', 'sensor get'), ('cipher=3', 'power status'),
                                 ('interface=lan', 'chassis status'),
                                 ('control=true', 'chassis bootdev pxe options=efiboot')):
            with self.subTest(options=options, command=command):
                path = self.root / 'password'
                path.write_text('fixture\n')
                path.chmod(0o600)
                self.write(self.base + f'password={path}\n' + options + '\n')
                args = self.cli + ['rack'] + command.split()
                if command == 'sensor get':
                    args.append('CPU Temp')
                self.udp.settimeout(4)
                with subprocess.Popen(args, env=self.env, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT) as proc:
                    try:
                        packet = self.udp.recv(1024)
                        self.assertEqual(packet[:2], b'\x06\x00')  # RMCP
                        self.assertNotIn(b'fixture', packet)
                    finally:
                        proc.terminate()
                        output = proc.communicate(timeout=4)[0]
                        self.assertNotIn(b'fixture', output)
                        if proc.returncode > 0:
                            self.fail(output)


if __name__ == '__main__':
    unittest.main()
