# SPDX-License-Identifier: GPL-2.0-only
"""One shared RFB connection. stdout carries dimensions and, on request, a PNG."""
import asyncio
import json
import os
import stat
import struct
import sys

os.environ['OPENBLAS_NUM_THREADS'] = '1'
try:
    import asyncvnc
    from PIL import Image
except ImportError:
    sys.exit('Install asyncvnc and Pillow in the dotdir vnc environment')


class DesktopError(Exception):
    """Local diagnostics safe for a tool result."""


def password(path):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        with os.fdopen(fd, 'rb') as f:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o077:
                raise PermissionError
            data = f.read(16385)
    except OSError:
        raise DesktopError('Provide a private, owned endpoint.vnc password file in the dotdir')
    if not data or len(data) > 16384 or b'\x00' in data:
        raise DesktopError('Invalid VNC password file')
    return data.rstrip(b'\r\n').decode()


async def desktop():
    args = json.loads(sys.argv[1])
    host, port, user, path = sys.argv[2:6]
    secret = password(path)
    if not secret or (user and max(len(user.encode()), len(secret.encode())) >= 64):
        raise DesktopError('Invalid VNC credential length')
    if not user and (len(secret) > 8 or not secret.isascii()):
        raise DesktopError('Use up to eight ASCII characters for classic VNC or set vnc_user')
    tunnel = None
    if sys.argv[6:]:
        tunnel = await asyncio.create_subprocess_exec(*sys.argv[6:], stdin=asyncio.subprocess.PIPE,
                                                      stdout=asyncio.subprocess.PIPE)
        reader, writer = tunnel.stdout, tunnel.stdin
    else:
        reader, writer = await asyncio.open_connection(host, int(port))
    try:
        client = await asyncvnc.Client.create(reader, writer, user or None, secret)
        width, height = client.video.width, client.video.height
        if not width or not height or width * height > 64 * 1024 * 1024:
            raise DesktopError('Invalid desktop dimensions or frame exceeds 256 MiB')
        out = sys.stdout.buffer
        action = args['action']
        if action == 'click':
            x, y = args['x'], args['y']
            if x >= width or y >= height:
                raise DesktopError('Click is outside the desktop')
            client.mouse.move(x, y)
            client.mouse.click()
        elif action == 'key':
            keys = args['key'].split('+')
            if not all(k in asyncvnc.key_codes for k in keys):
                raise DesktopError('Unknown VNC key name')
            client.keyboard.press(*keys)
        elif action == 'type':
            if not all(c in asyncvnc.key_codes for c in args['text']):
                raise DesktopError('Unsupported VNC text character')
            client.keyboard.write(args['text'])
        # A local pipe drain does not mean ssh has forwarded the input. Wait
        # for the server to process a subsequent non-incremental request.
        if action in ('key', 'click', 'type'):
            client.video.refresh(width=1, height=1)
            while await client.read() is not asyncvnc.UpdateType.VIDEO:
                pass
        await client.drain()
        out.write(struct.pack('>HH', width, height))
        if action == 'screen':
            frame = Image.fromarray(await client.screenshot())
            frame.thumbnail((1600, 1600))
            frame.save(out, format='PNG')
    finally:
        writer.close()
        if tunnel:
            if tunnel.returncode is None:
                try:
                    tunnel.terminate()
                except ProcessLookupError:
                    pass
            await tunnel.wait()
        else:
            await writer.wait_closed()


try:
    asyncio.run(asyncio.wait_for(desktop(), timeout=45))
except DesktopError as failure:
    sys.exit(str(failure))
except PermissionError:
    sys.exit('VNC authentication rejected; check the configured account and password file')
except asyncio.TimeoutError:
    sys.exit('VNC timed out; check the desktop before repeating input')
except Exception as failure:
    # Remote error text and data are untrusted and may contain private information.
    sys.exit('VNC operation failed: ' + type(failure).__name__)
