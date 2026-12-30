#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Optional independent LAN+ peer: python3 tests/ipmi_interop.py ./snajpagent.

Uses pyghmi 1.6.20. The only hardware state is in this process. No real
configuration, BMC, credentials, command line utilities or provider required.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest

from pyghmi.ipmi.bmc import Bmc
from pyghmi.ipmi.private import session

# Select both the terminal and the fixture provider's binary before imports.
os.environ['SNAJPAGENT_TEST_BIN'] = str(Path(sys.argv[1]).resolve())
import test_vm_frontend as vm
import test_remote_tools as remote


class Lab(Bmc):
    power = 'off'
    boot = 'hd'
    received = b''
    ready = threading.Event()

    def get_system_guid(self):
        return self.uuid

    def get_power_state(self):
        return self.power

    def power_on(self):
        self.power = 'on'

    def power_off(self):
        self.power = 'off'

    def get_boot_device(self):
        return self.boot

    def set_boot_device(self, value):
        self.boot = value

    def is_active(self):
        return True

    def iohandler(self, data):
        if isinstance(data, (bytes, bytearray)):
            self.received += bytes(data)
            if self.received.endswith(b'ping\r'):
                self.ready.set()


PASSWORD = 'TestLabPasswordOnly!'


def setUpModule():
    global lab, profile
    session.myself = '127.0.0.1'  # IPv4 wakeup for the fixture's I/O thread.
    lab = Lab({'test': PASSWORD}, address='127.0.0.1', port=0)
    lab.port = lab.serversocket.getsockname()[1]
    threading.Thread(target=lab.listen, daemon=True).start()
    profile = (f'[ipmi lab]\nhost=127.0.0.1\nport={lab.port}\nuser=test\n'
               'password=${LAB_FIXTURE_PASSWORD}\n')


class Interop(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.state = self.root / 'state'
        self.state.mkdir(mode=0o700)
        self.env = dict(HOME=str(self.root), PATH='/absent', LAB_FIXTURE_PASSWORD=PASSWORD)

    def configure(self, opts):
        path = self.state / 'config.ini'
        path.write_text(profile + opts)
        path.chmod(0o600)

    def query(self, *args):
        result = subprocess.run([vm.BINARY, 'ipmi', '--dotdir', self.state, 'lab', *args],
                                env=self.env, capture_output=True, timeout=15, text=True)
        self.assertNotIn(PASSWORD, result.stdout + result.stderr)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def test_control(self):
        self.configure('privilege=admin\ncontrol=true\n')
        self.assertIn('is off', self.query('power', 'status'))
        self.query('power', 'on')
        self.assertIn('is on', self.query('power', 'status'))
        self.query('chassis', 'bootdev', 'pxe', 'options=efiboot')
        self.assertEqual(lab.boot, 'network')
        self.assertIn('Boot parameter', self.query('chassis', 'bootparam', 'get', '5'))
        self.query('power', 'off')
        self.configure('cipher=3\n')
        self.assertIn('is off', self.query('power', 'status'))

    def test_serial(self):
        self.configure('privilege=admin\nsol=true\n')
        child = vm.Terminal(self.root, ['--no-web'], extra_env=self.env)
        self.addCleanup(child.close)
        child.until(b'sessions')
        child.command('sol lab')
        child.until(b'SOL Session operational')
        child.write(b'ping\r')
        self.assertTrue(lab.ready.wait(5))
        lab.sol.send_data(b'console reply\r\n')
        child.until(b'console reply')
        child.write(b'~.')
        child.until(b'Serial-over-LAN closed')
        child.finish()
        self.assertNotIn(PASSWORD.encode(), child.output)

    def test_managed(self):
        case = remote.RemoteTools('test_ipmi')
        self.addCleanup(case.doCleanups)
        case.setUp()
        self.addCleanup(case.tearDown)
        case.profiles.unlink()
        case.environment['LAB_FIXTURE_PASSWORD'] = PASSWORD
        case.fragment('lab.ini', profile)
        args = dict(endpoint='lab', command=['power', 'status'], yield_ms=5000)
        requests = case.run_calls([('ipmi', args)])
        self.assertIn('Chassis Power is', case.outputs(requests[-1])[-1])
        self.assertNotIn(PASSWORD, str(requests))
        self.assertNotIn('LAB_FIXTURE_PASSWORD', str(requests))


if __name__ == '__main__':
    unittest.main()
