# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in Linux interop test. Never change the invoking network namespace."""

import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time


def run(*args, data=None):
    return sp.run(args, input=data, capture_output=True, check=True, timeout=8).stdout.strip()


def test(binary, root, peer, role):
    server = role == 'server'
    local = 'snagtest'
    private = run('wg', 'genkey')
    public = run('wg', 'pubkey', data=private)
    other = run('wg', 'genkey')
    peer_key = run('wg', 'pubkey', data=other)
    psk = run('wg', 'genpsk')
    settings = root / 'wireguard' / (local + '.conf')
    settings.write_bytes(b'[Interface]\nPrivateKey = ' + private + b'\nAddress = 10.77.0.1/24\n' +
                         (b'ListenPort = 12255\n' if server else b'') +
                         b'[Peer]\nPublicKey = ' + peer_key + b'\nPresharedKey = ' + psk +
                         b'\nAllowedIPs = 10.77.0.2/32, 10.77.1.0/24\n' +
                         (b'' if server else b'Endpoint = 127.0.0.1:12256\nPersistentKeepalive = 5\n'))
    settings.chmod(0o600)

    def native(action, expected=0, selected=role):
        proc = sp.run([binary, '--internal-wireguard', root, local, selected, action],
                      env={'PATH': '/no-host-executables'}, stdin=sp.DEVNULL,
                      capture_output=True, timeout=6)
        assert proc.returncode == expected, (role, action, proc.returncode)
        assert not proc.stderr and private not in proc.stdout and psk not in proc.stdout
        if action != 'status':
            assert not proc.stdout
        return proc.stdout

    # The reference device's UDP socket stays in the test namespace. Its IP
    # side runs independently, so packets must cross the tunnel both ways.
    run('ip', 'link', 'add', 'ref', 'type', 'wireguard')
    run('ip', 'link', 'set', 'ref', 'netns', str(peer.pid))
    inside = ['nsenter', '-t', str(peer.pid), '-n', '--']
    run(*inside, 'wg', 'setconf', 'ref', '/dev/stdin', data=(b'[Interface]\nPrivateKey=' + other +
        b'\nListenPort=12256\n[Peer]\nPublicKey=' + public + b'\nPresharedKey=' + psk +
        b'\nAllowedIPs=10.77.0.1/32\n' + (b'Endpoint=127.0.0.1:12255\n' if server else b'')))
    run(*inside, 'ip', 'addr', 'add', '10.77.0.2/24', 'dev', 'ref')
    run(*inside, 'ip', 'link', 'set', 'ref', 'up')
    native('check')
    native('status', 1)
    native('up')
    try:
        native('up')
        native('down', 1, 'client' if server else 'server')
        assert b'dev snagtest' in run('ip', 'route', 'get', '10.77.1.7')
        if server:
            assert native('status').strip() == peer_key + b'\t0'
            run(*inside, 'ping', '-c1', '-W3', '10.77.0.1')
        deadline = time.monotonic() + 6
        while True:
            key, stamp = native('status').split()
            assert key == peer_key
            if int(stamp) > 0:
                break
            if time.monotonic() >= deadline:
                raise AssertionError('no handshake: ' + role)
            time.sleep(.1)
        run('ping', '-c2', '-i.1', '-W2', '-s', '1350', '10.77.0.2')
        run(*inside, 'ping', '-c2', '-i.1', '-W2', '10.77.0.1')
        print(role + ': independent handshake, bidirectional packets, private status', flush=True)
    finally:
        native('down')
    native('status', 1)
    assert local.encode() not in run('ip', '-br', 'link')
    assert local.encode() not in run('ip', 'route', 'list')
    run(*inside, 'ip', 'link', 'del', 'ref')
    print(role + ': interface and routes removed', flush=True)


def main():
    binary = Path(sys.argv[1]).resolve()
    if len(sys.argv) == 2:
        # Re-exec only the fixture, with its own network, mount and PID namespace.
        original = os.readlink('/proc/self/ns/net')
        os.execvp('unshare', ['unshare', '-mpfn', '--mount-proc', sys.executable,
                              __file__, binary, original])
    if (os.getpid() != 1 or os.readlink('/proc/self/ns/net') == sys.argv[2] or
            run('ip', '-br', 'link').split()[:1] != [b'lo'] or
            len(run('ip', '-br', 'link').splitlines()) != 1):
        raise SystemExit('requires an isolated network and PID namespace')
    run('ip', 'link', 'set', 'lo', 'up')
    with sp.Popen(['unshare', '-n', 'sleep', '90']) as peer, tempfile.TemporaryDirectory() as tmp:
        try:
            root = Path(tmp)
            (root / 'wireguard').mkdir(mode=0o700)
            for i in range(100):
                if os.readlink(f'/proc/{peer.pid}/ns/net') != os.readlink('/proc/self/ns/net'):
                    break
                time.sleep(.01)
            else:
                raise AssertionError('peer namespace not ready')
            for role in ('client', 'server'):
                test(binary, root, peer, role)
        finally:
            peer.terminate()


if __name__ == '__main__':
    main()
