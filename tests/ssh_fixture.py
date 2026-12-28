# SPDX-License-Identifier: GPL-2.0-only
"""Disposable localhost server. No identities, config or hosts from the user's account."""
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time
import unittest


def port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def stop(child):
    if child.poll() is None:
        child.terminate()
    try:
        child.wait(4)
    except subprocess.TimeoutExpired:
        child.kill()
        child.wait()


class Server:
    def __init__(self, case, dotdir, terminal=False):
        import pwd
        daemon = shutil.which('sshd') or '/usr/sbin/sshd'
        if not Path(daemon).is_file() or not shutil.which('ssh-keygen'):
            raise unittest.SkipTest('OpenSSH fixture unavailable')
        tmp = tempfile.TemporaryDirectory(dir='/tmp', prefix='snag-sshd-')
        case.addCleanup(tmp.cleanup)
        self.root = p = Path(tmp.name).resolve()
        self.user = pwd.getpwuid(os.getuid()).pw_name
        self.port = port()
        for name in ('host', 'id', 'other'):
            subprocess.run(['ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-f', p / name],
                           check=True, timeout=8)
        self.identity = dotdir / 'test identity'
        self.identity.write_bytes((p / 'id').read_bytes())
        self.identity.chmod(0o600)
        self.hosts = dotdir / 'known_hosts'
        self.pin('host')
        (p / 'sshd.conf').write_text(f'''ListenAddress 127.0.0.1
Port {self.port}
PidFile {p}/sshd.pid
HostKey {p}/host
AuthorizedKeysFile {p}/id.pub
AllowUsers {self.user}
StrictModes no
UsePAM no
PasswordAuthentication no
KbdInteractiveAuthentication no
AuthenticationMethods publickey
PermitRootLogin prohibit-password
AllowTcpForwarding yes
AllowStreamLocalForwarding yes
Subsystem sftp internal-sftp
LogLevel VERBOSE
''')
        if terminal:
            with (p / 'sshd.conf').open('a') as cfg:
                cfg.write(f'ForceCommand /bin/sh {p}/terminal\n')
            (p / 'terminal').write_text('''test -t 0 || exit 2
printf '%s' "$SSH_ORIGINAL_COMMAND" >"${0%/*}/received"
stty size
read -r line
stty size
printf 'reply:%s\\n' "$line"
exit 17
''')
        self.log = p / 'log'
        with self.log.open('wb') as log:
            server = subprocess.Popen([daemon, '-e', '-D', '-f', p / 'sshd.conf'],
                                      stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=log)
        case.addCleanup(stop, server)
        for _ in range(120):
            if server.poll() is not None:
                raise unittest.SkipTest('sshd fixture unavailable: ' + self.log.read_text()[-150:])
            if (p / 'sshd.pid').exists():
                break
            time.sleep(.025)
        else:
            case.fail('loopback sshd did not start')

    def pin(self, name):
        key = (self.root / (name + '.pub')).read_text()
        self.hosts.write_text(f'[127.0.0.1]:{self.port} {key}')
        self.hosts.chmod(0o600)

    def logins(self):
        return self.log.read_text().count('Accepted publickey for ')
