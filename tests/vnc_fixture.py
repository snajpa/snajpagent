# SPDX-License-Identifier: GPL-2.0-only
"""Deterministic RFB peer for the configured-path tests, over TCP or SSH stdio."""
import base64
import struct
import subprocess
import sys
import zlib


class Peer:
    def __init__(self, reader, writer):
        self.reader = reader
        self.writer = writer

    def send(self, data):
        self.writer.write(data)
        self.writer.flush()

    def receive(self, expected):
        actual = self.reader.read(len(expected))
        assert actual == expected, (actual, expected)

    def auth(self, action, minor=8, apple=None):
        name = b'fixture desktop'
        self.send(b'RFB 003.889\n' if apple else f'RFB 003.{minor:03}\n'.encode())
        self.receive(f'RFB 003.{minor:03}\n'.encode())
        if action == 'missing-auth':
            self.send(b'\x01\x01')
            return False
        if minor == 3:
            self.send(b'\x00\x00\x00\x02')
        else:
            self.send(b'\x02\x02\x21')
            self.receive(b'\x21' if apple else b'\x02')
        if apple:
            self.apple_auth(*apple)
        else:
            self.send(bytes(range(16)))
            # Known DES-ECB response for VncAuth with the test password 'fixture'.
            self.receive(bytes.fromhex('b6 cd fe ac 10 a6 a4 56 b5 d5 3a 16 44 a7 a4 75'))
        if action == 'rejected':
            reason = b'PRIVATE_REASON'
            self.send(struct.pack('>II', 1, len(reason)) + reason)
            return False
        self.send(b'\x00\x00\x00\x00')
        self.receive(b'\x01')
        width, height = (1601, 2) if action == 'screen-scaled' else (2, 1)
        # Big-endian, native xRGB. Pixel part is deliberately not in wire RGBA order.
        fmt = struct.pack('>BBBBHHHBBBxxx', 32, 24, 1, 1, 255, 255, 255, 16, 8, 0)
        self.send(struct.pack('>HH', width, height) + fmt + struct.pack('>I', len(name)) + name)
        self.receive(struct.pack('>BBHi', 2, 0, 1, 6))
        return True

    def apple_auth(self, openssl, key_file, public_der):
        self.receive(bytes.fromhex('00 00 00 0a 01 00 52 53 41 31 00 00 00 00'))
        self.send(b'\x01\x00RSA1' + struct.pack('>I', len(public_der)) + public_der + b'\x00')
        self.receive(bytes.fromhex('00 00 01 8a 01 00 52 53 41 31 00 01'))
        encrypted = self.reader.read(128)
        self.receive(b'\x00\x01')
        wrapped_key = self.reader.read(256)
        key = subprocess.run([openssl, 'pkeyutl', '-decrypt', '-inkey', str(key_file)],
                             input=wrapped_key, capture_output=True, check=True, timeout=5).stdout
        assert len(key) == 16
        credentials = subprocess.run([openssl, 'enc', '-aes-128-ecb', '-d', '-nopad',
                                      '-K', key.hex()], input=encrypted, capture_output=True,
                                     check=True, timeout=5).stdout
        assert credentials[:64].split(b'\0')[0] == b'fixture-user'
        assert credentials[64:].split(b'\0')[0] == 'fixture-é'.encode()
        self.send(b'\x00\x00\x00\x00')

    def rect(self, x, y, width, height, rgb, compress=None):
        pixels = bytes([0, *rgb]) * (width * height)
        if compress:
            pixels = compress.compress(pixels) + compress.flush(zlib.Z_SYNC_FLUSH)
            pixels = struct.pack('>I', len(pixels)) + pixels
        self.send(struct.pack('>BBHHHHHi', 0, 0, 1, x, y, width, height,
                              6 if compress else 0) + pixels)

    def frame_request(self, width, height):
        self.receive(struct.pack('>BBHHHH', 3, 0, 0, 0, width, height))

    def run(self, action, minor=8, apple=None):
        if not self.auth(action, minor, apple):
            return
        if action == 'screen':
            self.frame_request(2, 1)
            # The screen spans two updates in one persistent zlib stream.
            compressor = zlib.compressobj()
            self.rect(0, 0, 1, 1, [0x12, 0x34, 0x56], compressor)
            self.rect(1, 0, 1, 1, [0x12, 0x34, 0x56], compressor)
        elif action == 'screen-scaled':
            self.frame_request(1601, 2)
            self.rect(0, 0, 1601, 2, [0x12, 0x34, 0x56])
        elif action == 'screen-bad':
            self.frame_request(2, 1)
            self.send(struct.pack('>BBHHHHHi', 0, 0, 1, 2, 0, 1, 1, 0))
        elif action in ('click', 'unconfirmed', 'key', 'type'):
            if action in ('click', 'unconfirmed'):
                for mask in (0, 1, 0):
                    self.receive(struct.pack('>BBHH', 5, mask, 1, 0))
            else:
                events = [(1, 0xffeb), (1, 99), (0, 99), (0, 0xffeb)] if action == 'key' else [
                    (1, 101), (0, 101), (1, 0xe9), (0, 0xe9)]
                for down, code in events:
                    self.receive(struct.pack('>BBxxI', 4, down, code))
            self.frame_request(1, 1)
            if action == 'unconfirmed':
                return
            self.send(b'\x02\x03\x00\x00\x00\x00\x00\x00\x03abc')  # bell and clipboard
            self.rect(0, 0, 1, 1, [0, 0, 0])
        assert self.reader.read(1) == b'', action


def first_pixel_png(request):
    """Extract dimensions and the first RGBA pixel from a fixture provider request."""
    def image(node):
        if isinstance(node, dict):
            for value in reversed(node.values()):
                found = image(value)
                if found is not None:
                    return found
        elif isinstance(node, list):
            for value in reversed(node):
                found = image(value)
                if found is not None:
                    return found
        elif isinstance(node, str) and node.startswith('data:image/png;base64,'):
            return base64.b64decode(node.split(',', 1)[1])
        return None

    png = image(request['input'])
    assert png and png[:8] == b'\x89PNG\r\n\x1a\n'
    width, height, depth, mode = struct.unpack('>IIBB', png[16:26])
    assert (depth, mode) == (8, 6)
    off, data = 8, []
    while off < len(png):
        size, chunk = struct.unpack('>I4s', png[off:off + 8])
        if chunk == b'IDAT':
            data.append(png[off + 8:off + 8 + size])
        off += size + 12
    # The first pixel has no preceding samples under any PNG row filter.
    return width, height, zlib.decompress(b''.join(data))[1:5]


if __name__ == '__main__':
    # The client closes its per-operation OpenSSH process instead of waiting for a worker.
    Peer(sys.stdin.buffer, sys.stdout.buffer).run(sys.argv[1])
