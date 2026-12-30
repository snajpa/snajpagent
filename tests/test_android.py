#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in end-to-end check on a disposable Android ARM64 AVD, without host audio."""

import argparse
import contextlib
import http.server
import json
import re
import subprocess
import tempfile
import threading
import time
import uuid
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

import test_vm_voice as voice
from mobile_stream import stream
from test_pdf import contains_image, pdf_bytes
from tmux_terminal import FakeResponses, write_irc_config

PACKAGE = 'org.snajpagent.terminal'


def wait(predicate, message, seconds=10):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        result = predicate()
        if result:
            return result
        time.sleep(.2)
    raise AssertionError(message)


class Emulator:
    def __init__(self, serial, output):
        self.serial = serial
        self.output = output
        self.work = '/data/local/tmp/snajpagent-' + uuid.uuid4().hex[:12]
        if not re.fullmatch(r'emulator-\d+', serial) or self.shell('getprop ro.kernel.qemu') != '1':
            raise ValueError('requires an emulator')
        if self.shell('getprop ro.product.cpu.abi') != 'arm64-v8a':
            raise ValueError('requires arm64-v8a')
        if self.shell('getenforce') != 'Enforcing':
            raise ValueError('requires enforcing SELinux')
        if self.shell('pm list packages ' + PACKAGE) or self.shell('ls -A /sdcard/Download'):
            raise ValueError('use a fresh test AVD without snajpagent or downloads')
        self.api = int(self.shell('getprop ro.build.version.sdk'))
        pages = self.shell('grep -m1 KernelPageSize /proc/self/smaps')
        print('API', self.api, pages, flush=True)
        geometry = self.shell('wm size; wm density')
        if '1080x2400' not in geometry or '420' not in geometry or 'Override' in geometry:
            raise ValueError('use the documented phone resolution and density')

    def adb(self, *args):
        return subprocess.check_output(['adb', '-s', self.serial, *args], timeout=60)

    def shell(self, command):
        return self.adb('shell', '-n', command).decode().strip()

    def shot(self, name):
        self.output.mkdir(exist_ok=True, parents=True)
        (self.output / (name + '.png')).write_bytes(self.adb('exec-out', 'screencap', '-p'))

    def ui(self):
        # A picker or keyboard transition can leave no accessibility root.
        # Never reuse a previous dump and tap an unrelated control.
        path = self.work + '/view.xml'
        data = wait(lambda: self.shell(f'rm -f {path}; uiautomator dump --compressed {path} '
                                       f'>/dev/null; if test -s {path}; then cat {path}; fi'),
                    'no accessibility tree')
        result = {}
        for item in ET.fromstring(data).iter('node'):
            bounds = [int(x) for x in re.findall(r'\d+', item.get('bounds'))]
            for key in ('text', 'content-desc'):
                if item.get(key):
                    result[item.get(key)] = bounds
        return result

    def tap(self, label):
        def find():
            return next((b for k, b in self.ui().items() if k.lower() == label.lower()), None)
        x, y, right, bottom = wait(find, 'missing ' + label)
        self.shell(f'input tap {(x + right) // 2} {(y + bottom) // 2}; sleep .35')

    def enter(self, text):
        self.shell('input text ' + text.replace(' ', '%s') +
                   '; sleep .25; input keyevent ENTER; sleep .5')

    def pids(self):
        return set(self.shell('pidof libsnajpagent.so || true').split())

    def foreground(self):
        return 'isForeground=true' in self.shell('dumpsys activity services ' + PACKAGE)

    def hide_keyboard(self):
        if 'inputshown=true' in self.shell('dumpsys input_method').lower():
            self.shell('input keyevent BACK; sleep .5')

    def vim_keys(self, layout):
        self.hide_keyboard()
        assert 'Esc' in self.ui(), 'Esc hidden with software keyboard'
        self.tap('Esc')
        self.tap('Command')
        self.shell('input text xhel; sleep .4')
        ui = self.ui()
        assert any(':xhel' in k for k in ui), 'did not enter Vim command mode'
        _, top, left, bottom = ui['Ctrl']
        right = ui['Workspace terminal'][2]
        # Stay inside the row: starting at the screen edge invokes Android Back.
        y = (top + bottom) // 2
        inset = (right - left) // 5
        swipe = f'input swipe {right - inset} {y} {left + inset} {y} 500; sleep .6'
        while 'Delete' not in ui:
            self.shell(swipe)
            moved = self.ui()
            assert moved.get('Home') != ui.get('Home') or moved.get('Edit') != ui.get('Edit')
            ui = moved
        self.tap('Home')
        self.tap('Delete')
        self.tap('End')
        self.shell('input text p; sleep .4')
        ui = self.ui()
        assert any(':help' in k for k in ui), 'command editing failed'
        if 'Shift Tab' not in ui:
            self.shell(swipe)
            ui = self.ui()
        assert 'Page up' in ui and 'Page down' in ui and 'Shift Tab' in ui
        self.shot('vim-' + layout)
        self.tap('Ctrl')
        self.shell('input text u; sleep .4; input text test; sleep .4')
        assert any(':test' in k for k in self.ui()), 'Ctrl-U did not clear the command'
        self.tap('Esc')
        assert not any(':test' in k for k in self.ui()), 'Esc did not cancel the command'
        self.hide_keyboard()
        print('PASS: Vim command editing, pinned Esc and Ctrl-U on ' + layout, flush=True)

    def document(self, name):
        # Recent files can omit a newly pushed file until MediaStore indexes it.
        if name not in self.ui():
            self.tap('Show roots')
            self.tap('Downloads')
        self.tap(name)
        # The API 30 DocumentsUI image can leave the row focused after a tap.
        if self.api == 30 and name in self.ui():
            self.shell('input keyevent DPAD_DOWN; input keyevent ENTER; sleep .6')
        wait(lambda: 'Workspace menu' in self.ui(), 'picker did not return')

    def launch(self):
        self.shell('am start -W -n ' + PACKAGE + '/.TerminalActivity; sleep .5')

    def cli(self, binary, config):
        self.adb('push', binary, self.work + '/snajpagent')
        self.adb('push', config, self.work + '/config.ini')
        env = f'cd {self.work} && export HOME=$PWD TMPDIR=$PWD TERM=xterm-256color; '
        self.shell(env + 'chmod 700 snajpagent; chmod 600 config.ini')
        print(self.shell(env + './snajpagent -V'), flush=True)
        answer = self.shell(env + './snajpagent -e --dotdir "$PWD" -- cli')
        assert 'shell verified' in answer, answer
        document = config.with_name('page.pdf')
        document.write_bytes(pdf_bytes())
        self.adb('push', document, self.work + '/page.pdf')
        answer = self.shell(env + './snajpagent -e --dotdir "$PWD" -- pdf 2>&1')
        assert 'page verified' in answer and 'Fontconfig error:' not in answer, answer
        print('PASS: CLI PDF text, page image and system font fallback', flush=True)
        # --internal-app uses pipes. Exercise a real controlling terminal too.
        command = env + 'stty rows 30 cols 80; exec ./snajpagent vm'
        with subprocess.Popen(['adb', '-s', self.serial, 'shell', '-tt', command],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as tty:
            time.sleep(1)
            tty.stdin.write(b':qa\r')
            tty.stdin.flush()
            try:
                screen, _ = tty.communicate(timeout=6)
            finally:
                if tty.poll() is None:
                    tty.kill()
        assert b'New session' in screen
        web = self.shell(env + 'timeout -s INT 2 ./snajpagent vm -w0 2>&1 || :')
        assert 'http://127.0.0.1:' in web, 'loopback browser terminal unavailable'
        print('PASS: CLI shell command, PTY and web listener', flush=True)

    def providers(self, port):
        def fill(label, value):
            self.tap(label)
            self.shell('input text ' + value + '; sleep .3')
        self.tap('Set up a provider')
        self.tap('Custom')
        fill('Provider name', 'loop')
        fill('Base URL', f'http://127.0.0.1:{port}/v1')
        fill('Model ID', 'host-model')
        fill('API key', 'irc-ui-secret')
        self.shell('input keyevent BACK; sleep .4')
        assert 'irc-ui-secret' not in str(self.ui())
        self.tap('Log in')
        wait(lambda: any('host-model' in k and 'stored' in k for k in self.ui()),
             'first login did not save model and key')
        self.tap('loop')
        self.tap('Default model')
        self.tap('Model ID')
        self.shell('input keyevent MOVE_END; input text 2; input keyevent BACK; sleep .4')
        self.tap('Save')
        wait(lambda: any('host-model2' in k for k in self.ui()), 'model did not change')
        self.tap('loop')
        self.tap('Log out')
        self.tap('Log out')
        wait(lambda: any('not logged in' in k for k in self.ui()), 'logout failed')
        self.tap('loop')
        self.tap('Log in')
        fill('API key', 'irc-ui-secret')
        self.shell('input keyevent BACK; sleep .4')
        self.tap('Log in')
        wait(lambda: any('stored' in k for k in self.ui()), 'login failed')
        self.tap('Done')
        print('PASS: first login, masked API key, default model, logout, login', flush=True)

    def settings(self):
        self.tap('Workspace menu')
        self.tap('Settings')

    def audio(self):
        self.settings()
        self.tap('Providers')
        self.tap('vocal')
        labels = self.ui()
        assert 'Key from config.ini' in labels and 'Log out' not in labels
        self.tap('Done')
        self.settings()
        self.tap('Voice settings')
        self.tap('Session provider')
        self.tap('vocal')
        self.tap('Realtime model ID')
        self.shell('input text gpt-realtime; input keyevent BACK; sleep .4')
        self.tap('Save')
        self.settings()
        self.tap('Voice settings')
        wait(lambda: {'vocal', 'gpt-realtime'} <= self.ui().keys(), 'voice settings lost')
        assert 'Loading…' not in self.ui()
        self.shot('audio')
        self.tap('Done')
        print('PASS: config-owned key, voice provider and realtime model', flush=True)

    def restart(self):
        previous = self.pids()
        self.shell('input keyevent HOME; input keyevent SLEEP')
        try:
            self.shell('dumpsys battery unplug; dumpsys deviceidle force-idle; sleep 2')
            assert 'IDLE' == self.shell('dumpsys deviceidle get deep')
            assert self.foreground() and previous == self.pids()
        finally:
            self.shell('dumpsys deviceidle unforce; dumpsys battery reset; '
                       'input keyevent WAKEUP; wm dismiss-keyguard; sleep .6')
        self.launch()
        assert previous == self.pids()
        self.shell('am force-stop ' + PACKAGE)
        wait(lambda: not self.foreground() and not self.pids(), 'force-stop left a child behind')
        self.launch()
        wait(lambda: '2  orbit' in self.ui() and len(self.pids()) >= 3, 'recovery failed')
        assert self.foreground() and 'Voice off' not in self.ui()
        print('PASS: screen off, forced Doze, wake, force-stop, explicit reopen', flush=True)

    def new(self, tab, name):
        self.tap('New session')
        self.tap('Session name')
        self.shell('input text ' + name + '; sleep .4')
        self.tap('Create')
        self.hide_keyboard()
        title = f'{tab}  {name}'
        ui = wait(lambda: tree if title in (tree := self.ui()) else None, 'named session missing')
        assert ui['Switch session'][2] <= ui[title][0] < ui[title][2] <= ui['New session'][0]

    def swarm(self):
        self.new(4, 'lead')
        self.shell('wm size 1800x1280; wm density 240; sleep 2')
        self.tap('Hide sidebar')
        for index in range(1, 8):
            self.new(index + 4, 'agent' + str(index))
            if index == 3:
                # The seventh session used to get a sliver only a few columns wide.
                before = self.pids()
                assert 'Show splits' in self.ui(), 'new session squeezed into a narrow split'
                self.shot('many-expanded')
                self.tap('Show splits')
                assert 'Expand pane' in self.ui() and before == self.pids()
                self.shell('wm size reset; wm density reset; sleep 2')
        before = self.pids()
        self.shell('wm density 510; sleep 1')
        self.tap('Switch session')
        self.shot('sessions')
        self.tap('Find session')
        self.shell('input text nomatch; sleep .4')
        assert 'No matching sessions' in self.ui()
        self.tap('Clear query')
        self.shell('input text agent; sleep .4; input keyevent ENTER; sleep .4')
        assert '5    agent1' in self.ui(), 'ambiguous search switched sessions'
        self.tap('Clear query')
        self.tap('Find session')
        self.shell('input text RBi; sleep .4')
        assert '2    orbit' in self.ui()
        self.shell('input keyevent ENTER; sleep .4')
        self.hide_keyboard()
        assert '2  orbit' in self.ui() and before == self.pids()
        self.shot('narrow')
        self.shell('wm density reset; sleep 1')
        print('PASS: ten open sessions, search, switch without restarting owners', flush=True)
        # Close only the tab. Save & stop must still reach the hidden owner.
        self.tap('Workspace menu')
        self.tap('Close tab')
        self.tap('Switch session')
        assert not any('orbit' in k for k in self.ui())
        self.tap('All sessions')
        wait(lambda: '3  sessions' in self.ui(), 'picker not restored')

    def window(self, config, provider, realtime):
        self.adb('push', config, '/sdcard/Download/config.ini')
        self.launch()
        if 'Allow' in self.ui():
            self.tap('Allow')
        assert 'Esc' not in self.ui(), 'keyboard covered setup on first launch'
        self.shot('welcome')
        self.providers(provider.port)
        self.settings()
        self.shot('settings')
        self.tap('Import config.ini…')
        self.tap('Choose')
        if 'List view' in self.ui():
            self.tap('List view')
        self.document('config.ini')
        self.audio()
        sample = config.parent / 'note.txt'
        sample.write_text('from-android-picker')
        self.adb('push', sample, '/sdcard/Download/note.txt')
        self.tap('Workspace menu')
        self.tap('Import file…')
        self.document('note.txt')
        self.new(1, 'review')
        self.vim_keys('phone')
        self.tap('Edit')
        self.tap('Esc')
        self.tap('Edit')
        self.tap('Edit')
        controls = self.ui()
        for name in ['Esc', 'Ctrl', 'Edit', 'Enter']:
            x, y, right, bottom = controls[name]
            assert right - x >= 126 and bottom - y >= 126, name  # 48 dp at 420 dpi
        self.enter('mobile draft')
        wait(lambda: any('Stream complete.' in k for k in self.ui()), 'stream or prompt lost', 15)
        screen = self.ui()
        assert screen['1  review'] == controls['1  review']
        for i in range(40, 45):
            assert any(f'Row {i}. Stable response.' in k for k in screen)
        self.shot('stream')
        self.hide_keyboard()
        print('PASS: Edit, keyboard targets, accessible streamed rows and stable tab', flush=True)
        self.tap('Workspace menu')
        self.tap('New tab')
        assert '2  sessions' in self.ui()
        # Exercise the soft keyboard on the English Pixel 6 AVD, including IME space.
        self.tap('Workspace terminal')
        self.tap(':')
        # Android 17 adds a number row above the letters.
        self.shell('input tap 747 2029; input tap 273 1717; input tap 161 1715; '
                   'input tap 497 2188; input tap 910 1720; input tap 381 1720; '
                   'input tap 649 2029; input tap 807 1720; input tap 478 1737; sleep .4')
        self.shot('new')
        self.tap('Enter')
        wait(lambda: '2  orbit' in self.ui(), 'session launch failed')
        pids = self.pids()
        assert len(pids) >= 3 and self.foreground()
        self.enter('background')
        wait(lambda: provider.started.is_set(), 'provider request missing')
        self.shell('input keyevent HOME')
        assert provider.finished.wait(8), 'no command result in background'
        assert self.foreground() and pids == self.pids()
        self.launch()
        self.hide_keyboard()
        self.shot('phone')
        self.tap('Workspace menu')
        self.tap('Export file…')
        self.tap('answer.txt')
        self.tap('Save')
        wait(lambda: self.shell('test -f /sdcard/Download/answer.txt && '
                                'cat /sdcard/Download/answer.txt || true') == 'android-shell-ok',
             'wrong exported file')
        print('PASS: APK config, IME, tabs, file round trip and background PTY', flush=True)
        self.hide_keyboard()
        self.shell('input text /voice%sdevices')
        wait(lambda: any('/voicedevices' in ''.join(k.split()) for k in self.ui()),
             'virtual keyboard reordered /voice devices')
        self.shell('input keyevent ENTER; sleep .5')
        self.shell('input text aftervoice; sleep .4')
        self.tap('Voice on')
        if self.api >= 36:
            deny = next(k for k in self.ui() if k.lower().replace('’', "'") == "don't allow")
            self.tap(deny)
            assert not realtime.calls and 'Voice off' not in self.ui()
            self.tap('Voice on')
        self.tap('While using the app' if self.api >= 30 else 'Allow')
        capture = wait(lambda: realtime.calls and realtime.calls[0], 'no voice connection')
        assert capture.wait(6), 'no AAudio input'
        self.hide_keyboard()
        self.tap('1  review')
        self.hide_keyboard()
        assert 'Live  ·  orbit' in self.ui()
        self.shot('voice')
        self.tap('Live  ·  orbit')
        self.hide_keyboard()
        self.shot('owner')
        self.tap('1  review')
        self.shell('input keyevent HOME; sleep .5')
        capture.clear()
        assert capture.wait(4), 'audio stopped in background'
        self.launch()
        self.tap('Mute')
        wait(lambda: 'Unmute' in self.ui(), 'mute not acknowledged')
        capture.clear()
        assert not capture.wait(1), 'audio while muted'
        self.tap('Unmute')
        assert capture.wait(4), 'audio did not resume'
        self.tap('Voice off')
        wait(lambda: 'Voice off' not in self.ui(), 'voice still active')
        self.hide_keyboard()
        assert 'Voice on' in self.ui()
        capture.clear()
        assert not capture.wait(1), 'audio sent after voice off'
        # Android Binder may outlive the last AAudio context by ~13 seconds.
        time.sleep(18)
        assert pids == self.pids(), 'lost owner after audio teardown'
        self.tap('2  orbit')
        self.shell('input keyevent I; sleep .3; input keyevent ENTER')
        wait(lambda: provider.after.is_set(), 'draft lost after switching or voice teardown')
        print('PASS: AAudio capture, Home, mute, unmute, teardown and reuse', flush=True)
        self.shell('input keyevent ESCAPE; sleep .5')
        self.enter(':sp')
        self.enter(':sessions')
        before = self.pids()
        self.shell('wm size 1800x1280; wm density 240; sleep 2')
        self.hide_keyboard()
        ui = self.ui()
        assert 'Hide sidebar' in ui and 'All sessions' in ui
        left = ui['Workspace terminal'][0]
        for name in ['1  review', '2  orbit', '3  sessions']:
            x, y, right, bottom = ui[name]
            assert right <= left and bottom - y >= 72, (name, ui[name])
        self.shot('tablet')
        self.tap('1  review')
        self.tap('Expand pane')
        ui = self.ui()
        assert 'Show splits' in ui and any('Stream complete.' in k for k in ui)
        assert not any('Ready for another prompt.' in k for k in ui)
        self.shot('expanded')
        self.vim_keys('tablet')
        self.tap('Hide sidebar')
        ui = self.ui()
        assert 'Show sidebar' in ui and ui['Workspace terminal'][0] < left
        self.tap('2  orbit')
        assert any('Ready for another prompt.' in k for k in self.ui())
        self.shot('wide-tabs')
        self.tap('Show sidebar')
        self.tap('Show splits')
        assert any('Ready for another prompt.' in k and 'Stream complete.' in k for k in self.ui())
        self.shot('restored-split')
        self.shell('wm size 1280x1800; sleep 2')
        self.tap('Edit')
        ui = self.ui()
        assert 'Hide sidebar' in ui and 'Esc' in ui and 'Enter' in ui
        self.shot('portrait')
        self.shell('wm size reset; wm density reset; sleep 2')
        ui = self.ui()
        assert 'Hide sidebar' not in ui and 'Expand pane' not in ui and '2  orbit' in ui
        assert self.pids() == before, 'resize restarted a live session'
        print('PASS: tablet sidebar, expand, switch, restore splits, portrait keyboard and compact tabs', flush=True)
        self.tap('2  orbit')
        self.hide_keyboard()
        self.shell('input keyevent ESCAPE; sleep .4')
        self.shell('input text :wqa')
        wait(lambda: any(':wqa' in k for k in self.ui()), 'virtual keyboard reordered :wqa')
        self.shell('input keyevent ENTER; sleep .5')
        wait(lambda: not self.foreground() and not self.pids(), 'owners after save and stop')
        self.shell('wm density 400; sleep 1')
        assert not self.foreground(), 'resize restarted a stopped workspace'
        self.shell('wm density reset; sleep 1')
        self.tap('Workspace menu')
        self.tap('Start terminal')
        wait(lambda: '2  orbit' in self.ui() and len(self.pids()) >= 3, 'restore failed')
        self.restart()
        self.swarm()
        self.tap('Workspace menu')
        self.tap('Save & stop…')
        self.tap('Stop')
        wait(lambda: not self.foreground() and not self.pids(), 'service still running')
        print('PASS: split, resize, stop, restore, stop from menu', flush=True)


def respond(provider, handler, request, sequence):
    prompt = provider.latest_user(request)
    outputs = [item.get('output', '') for item in request['input']
               if item.get('type') == 'function_call_output']
    if prompt == 'mobile draft':
        return stream(provider, handler, sequence)
    if prompt == 'pdf':
        if not outputs:
            body = provider.function_body(sequence, 'page', 'read_document', {'path': 'page.pdf'})
        else:
            assert 'Native PDF font fixture' in json.dumps(outputs[-1]) and contains_image(outputs[-1])
            body = provider.response_body(sequence, 'PDF page verified.')
    elif prompt == 'aftervoice':
        body = provider.response_body(sequence, 'Ready for another prompt.')
        provider.after.set()
    elif not outputs:
        cmd = 'printf android-shell-ok'
        if prompt == 'background':
            provider.started.set()
            cmd = ('sleep 2; grep -q from-android-picker work/*-note.txt && '
                   'printf android-shell-ok | tee work/answer.txt')
        body = provider.function_body(sequence, f'cmd{sequence}', 'exec_command', {
            'command': cmd, 'pty': prompt == 'background', 'yield_ms': 5000, 'timeout_ms': 9000})
    else:
        assert 'android-shell-ok' in outputs[-1], outputs[-1]
        body = provider.response_body(sequence, 'Android shell verified.')
        if prompt == 'background':
            provider.finished.set()
    provider.reply(handler, body.encode(), close_header=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--disposable-avd-no-audio', required=True, metavar='SERIAL')
    parser.add_argument('--screens', type=Path, default=Path('build/android/screens'))
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--apk', type=Path, required=True)
    args = parser.parse_args()
    with zipfile.ZipFile(args.apk) as archive:
        assert archive.read('lib/arm64-v8a/libsnajpagent.so') == args.cli.read_bytes()
    device = Emulator(args.disposable_avd_no_audio, args.screens)
    with contextlib.ExitStack() as cleanup:
        tmp = cleanup.enter_context(tempfile.TemporaryDirectory())
        provider = FakeResponses()
        cleanup.callback(provider.close)
        provider.started = threading.Event()
        provider.finished = threading.Event()
        provider.after = threading.Event()
        provider.runtime_compact_handler = lambda h, r: provider.reply(
            h, b'{}', 'application/json', status=404)
        provider.runtime_handler = lambda *a: respond(provider, *a)
        realtime = cleanup.enter_context(http.server.ThreadingHTTPServer(
            ('127.0.0.1', 0), voice.Realtime))
        realtime.calls = []
        realtime.duplex = True
        threading.Thread(target=realtime.serve_forever, daemon=True).start()
        cleanup.callback(realtime.shutdown)
        for port in (provider.port, realtime.server_port):
            device.adb('reverse', '--no-rebind', f'tcp:{port}', f'tcp:{port}')
            cleanup.callback(device.adb, 'reverse', '--remove', f'tcp:{port}')
        config = Path(tmp) / 'config.ini'
        write_irc_config(config, provider.port, 'host-model')
        text = config.read_text().replace('${SNAJPAGENT_IRC_UI_KEY}', '"irc-ui-secret"')
        text = text.replace('color = never', 'color = always')
        text = text.replace('request_timeout_ms = 5000', 'request_timeout_ms = 20000')
        config.write_text(text + f'\n[provider vocal]\nbase_url = http://127.0.0.1:'
                          f'{realtime.server_port}/v1\napi_key = "voice-fixture"\n')
        device.shell('mkdir -m 700 ' + device.work)
        cleanup.callback(device.shell, 'rm -rf ' + device.work)
        device.cli(args.cli, config)
        device.adb('install', args.apk)
        cleanup.callback(device.adb, 'uninstall', PACKAGE)
        cleanup.callback(device.shell, 'wm size reset; wm density reset; '
                         'cd /sdcard/Download && rm -f config.ini note.txt answer.txt')
        try:
            device.window(config, provider, realtime)
        except Exception:
            device.shot('failure')
            labels = list(device.ui())[:23]
            print('UI:', ['[masked]' if 'secret' in k or '\n' in k else k for k in labels], flush=True)
            raise


if __name__ == '__main__':
    main()
