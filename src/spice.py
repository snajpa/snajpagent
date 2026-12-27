# SPDX-License-Identifier: GPL-2.0-only
"""One SPICE session for a standalone host. See spice_host.c for the pipe protocol."""
import ctypes as ct
import os
import struct
import sys
import threading


def load():
    if sys.platform == 'darwin':
        name = 'libspice-client-glib-2.0.8.dylib'
        names = ['/opt/homebrew/lib/' + name, '/usr/local/lib/' + name]
    elif os.name == 'nt':
        names = ['libspice-client-glib-2.0-8.dll']
    else:
        names = ['libspice-client-glib-2.0.so.8', 'libspice-client-glib-2.0.so']
    for path in names:
        try:
            return ct.CDLL(path)
        except OSError:
            pass
    sys.exit(1)


lib = load()
Ptr, Int, Str = ct.c_void_p, ct.c_int, ct.c_char_p


# Declare the fixed arguments (including for varargs on Apple Silicon). The
# SPICE client links GLib and GObject, so resolve all three from this handle.
def bind(name, result, *args):
    fn = getattr(lib, name)
    fn.argtypes, fn.restype = args, result
    return fn


get = bind('g_object_get', None, Ptr, Str)
setprop = bind('g_object_set', None, Ptr, Str)
signal = bind('g_signal_connect_data', ct.c_ulong, Ptr, Str, Ptr, Ptr, Ptr, Int)
iterate = bind('g_main_context_iteration', Int, Ptr, Int)
idle = bind('g_idle_add', ct.c_uint, Ptr, Ptr)
connect = bind('spice_channel_connect', Int, Ptr)
primary = bind('spice_display_channel_get_primary', Int, Ptr, Int, Ptr)
manager = bind('spice_usb_device_manager_get', Ptr, Ptr, Ptr)
is_cd = bind('spice_usb_device_manager_is_device_shared_cd', Int, Ptr, Ptr)
create_cd = bind('spice_usb_device_manager_create_shared_cd_device', Int, Ptr, Str, Ptr)
redirect = bind('spice_usb_device_manager_connect_device_async', None, Ptr, Ptr, Ptr, Ptr, Ptr)
eject = bind('spice_usb_device_manager_disconnect_device_async', None, Ptr, Ptr, Ptr, Ptr, Ptr)
flush = bind('spice_channel_flush_async', None, Ptr, Ptr, Ptr, Ptr)
finish = [bind(name + '_finish', Int, Ptr, Ptr, Ptr) for name in (
    'spice_channel_flush', 'spice_usb_device_manager_connect_device',
    'spice_usb_device_manager_disconnect_device')]
press = bind('spice_inputs_channel_key_press', None, Ptr, Int)
release = bind('spice_inputs_channel_key_release', None, Ptr, Int)
tap = bind('spice_inputs_channel_key_press_and_release', None, Ptr, Int)
position = bind('spice_inputs_channel_position', None, Ptr, Int, Int, Int, Int)
button_down = bind('spice_inputs_channel_button_press', None, Ptr, Int, Int)
button_up = bind('spice_inputs_channel_button_release', None, Ptr, Int, Int)


class Primary(ct.Structure):
    # SpiceDisplayPrimary from the public spice-client-glib-2.0 ABI.
    _fields_ = [('format', Int), ('width', Int), ('height', Int), ('stride', Int),
                ('shmid', Int), ('data', Ptr), ('marked', Int)]


def prop(obj, name, kind=Int):
    if not obj:
        return 0
    value = kind()
    get(obj, name, ct.byref(value), None)
    return value.value


session = bind('spice_session_new', Ptr)()
main = display = inputs = dav = cd = None
ready = dirty = painted = reset = shared = False
completed = None


def unshare():
    global shared
    setprop(session, b'share-dir-ro', 1, b'shared-dir', None, None)
    shared = False


@ct.CFUNCTYPE(None, Ptr, Int, Ptr)
def event(channel, code, _):
    global ready
    if code == 10:  # SPICE_CHANNEL_OPENED
        if channel == inputs:
            ready = True
    elif code and channel == dav:
        unshare()
    elif code:
        os._exit(1)


@ct.CFUNCTYPE(None, Ptr, Int, Int, Int, Int, Ptr)
def invalidate(channel, x, y, width, height, _):
    global dirty, painted
    dirty = painted = True


@ct.CFUNCTYPE(None, Ptr, Ptr)
def destroy_primary(channel, _):
    global painted, reset
    painted, reset = False, True


@ct.CFUNCTYPE(None, Ptr, Ptr, Ptr)
def new_channel(owner, channel, _):
    global main, display, inputs, dav
    kind = prop(channel, b'channel-type')
    if kind == 11:  # SPICE_CHANNEL_WEBDAV
        if dav:
            return
        server = prop(owner, b'webdav-server', Ptr)
        if not server:
            return
        bind('g_object_unref', None, Ptr)(server)
        dav = channel
    elif prop(channel, b'channel-id'):
        return
    elif kind == 1:
        main = channel
    elif kind == 2:
        display = channel
        signal(channel, b'display-invalidate', invalidate, None, None, 0)
        signal(channel, b'display-primary-destroy', destroy_primary, None, None, 0)
    elif kind == 3:
        inputs = channel
    else:
        return
    signal(channel, b'channel-event', event, None, None, 0)
    if channel in (display, inputs) and not connect(channel):
        os._exit(1)


@ct.CFUNCTYPE(None, Ptr, Ptr, Ptr)
def remove_channel(owner, channel, _):
    global dav
    if channel in (main, display, inputs):
        os._exit(1)
    if channel == dav:
        dav = None
        unshare()


@ct.CFUNCTYPE(None, Ptr, Ptr, Ptr)
def added(owner, device, _):
    global cd
    if is_cd(owner, device):
        cd = device


@ct.CFUNCTYPE(None, Ptr, Ptr, Ptr)
def removed(owner, device, _):
    global cd
    if cd == device:
        cd = None


@ct.CFUNCTYPE(None, Ptr, Ptr, Ptr)
def finished(owner, result, operation):
    global completed
    completed = bool(finish[operation or 0](owner, result, None))


def start(path):
    global usb
    setprop(session, b'unix-path', path, b'proxy', b'', b'enable-audio', 0,
            b'shared-dir', None, b'share-dir-ro', 1, b'enable-smartcard', 0,
            b'gl-scanout', 0, b'enable-usbredir', 1, None)
    usb = manager(session, None)
    if usb:
        setprop(usb, b'auto-connect', 0, None)
        signal(usb, b'device-added', added, None, None, 0)
        signal(usb, b'device-removed', removed, None, None, 0)
    signal(session, b'channel-new', new_channel, None, None, 0)
    signal(session, b'channel-destroy', remove_channel, None, None, 0)
    return bind('spice_session_connect', Int, Ptr)(session)


def command(op, a, b, c, path):
    global shared, completed
    if op == 'C':
        return start(path)
    if op == 'K':
        keys = [code for i, code in enumerate((29, 42, 56, 0x15b)) if b & (1 << i)]
        for code in keys:
            press(inputs, code)
        tap(inputs, a)
        for code in reversed(keys):
            release(inputs, code)
    if op == 'P':
        position(inputs, a, b, 0, 0)
        if c:
            button_down(inputs, c, 0)
            button_up(inputs, c, 0)
    if op == 'W':
        unshare()
        if path:
            setprop(session, b'shared-dir', path, b'share-dir-ro', a == 0, None)
            if not dav or not connect(dav):
                unshare()
                return False
            shared = True
    if op in ('U', 'F'):
        completed = None
        if op == 'F':
            flush(inputs, None, finished, None)
        elif path:
            if not usb or not create_cd(usb, path, None):
                return False
            while not cd:
                iterate(None, 1)
            redirect(usb, cd, None, finished, 1)
        elif usb and cd:
            eject(usb, cd, None, finished, 2)
        else:
            return False
        while completed is None or (completed and op == 'U' and bool(cd) != bool(path)):
            iterate(None, 1)
        return completed
    return True


# One outstanding request. Reader wakes the GLib main context, which also
# services USB, WebDAV and the display while the model is between calls.
header = struct.Struct('=5I')
pending = None


@ct.CFUNCTYPE(Int, Ptr)
def wake(_):
    return 0


def read_requests():
    global pending
    try:
        while True:
            data = sys.stdin.buffer.read(header.size)
            if len(data) != header.size:
                break
            op, a, b, c, n = header.unpack(data)
            path = sys.stdin.buffer.read(n)
            if len(path) != n:
                break
            pending = chr(op), a, b, c, path
            idle(wake, None)
    finally:
        os._exit(0)


threading.Thread(target=read_requests, daemon=True).start()
while True:
    while pending is None:
        iterate(None, 1)
    op, a, b, c, path = pending
    pending = None
    ok = command(op, a, b, c, path)
    p = Primary()
    if op == 'D' and display and painted and (dirty or a) and primary(display, 0, ct.byref(p)):
        if not p.data or p.format not in (32, 96) or p.width <= 0 or p.stride < 4 * p.width:
            sys.exit(1)
        dirty = False
    absolute = prop(main, b'mouse-mode') == 2
    flags = (bool(ok) | ready << 1 | absolute << 2 | bool(dav) << 3 |
             bool(prop(dav, b'port-opened')) << 4 | bool(cd) << 5 | shared << 6 | reset << 7)
    reset = False
    sys.stdout.buffer.write(header.pack(flags, prop(usb, b'free-channels'),
                                        p.width, p.height, p.stride))
    if p.data:
        sys.stdout.buffer.write((ct.c_ubyte * (p.stride * p.height)).from_address(p.data))
    sys.stdout.buffer.flush()
