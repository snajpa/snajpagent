# SPDX-License-Identifier: GPL-2.0-only
"""Optional Playwright keyboard and viewport checks against the real web server."""

import os
import signal
import time
import unittest
from pathlib import Path

from playwright.sync_api import sync_playwright
from test_web import Terminal


class BrowserTests(Terminal):
    @classmethod
    def setUpClass(cls):
        driver = sync_playwright().start()
        cls.addClassCleanup(driver.stop)
        engine = os.environ.get('WEB_BROWSER', 'chromium')
        channel = os.environ.get('WEB_CHANNEL')
        cls.browser = getattr(driver, engine).launch(channel=channel)
        cls.addClassCleanup(cls.browser.close)

    def open(self, *args):
        self.start(*args)
        if hasattr(self, 'browser_context'):
            page = self.browser_context.new_page()
        else:
            page = self.browser.new_page(viewport={'width': 1220, 'height': 655})
        self.addCleanup(page.close)
        page.set_default_timeout(6500)
        page.goto(self.url)
        page.wait_for_selector('#status', state='hidden')
        self.assertNotIn('#', page.url)
        self.assertTrue(page.evaluate('''() => {
            const r = document.querySelector('#screen').getBoundingClientRect();
            return !r.left && !r.top && r.width === innerWidth && r.height === innerHeight &&
                document.activeElement.id === 'keys' && !document.fullscreenElement;
        }'''))
        return page

    def snapshot(self, page, name):
        if 'WEB_SHOTS' in os.environ:
            page.screenshot(path=str(Path(os.environ['WEB_SHOTS']) / (name + '.png')))

    def until(self, page, check, arg=None):
        # The terminal CSP deliberately disallows the eval used by wait_for_function.
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            if page.evaluate(check, arg):
                return
            page.wait_for_timeout(30)
        self.snapshot(page, "failure")
        self.fail(f'Missing: {check}; screen: {page.locator("#screen").inner_text()[-200:]!r}')

    def intercept(self):
        # Do not touch the operator's clipboard during integration tests.
        self.browser_context = self.browser.new_context(viewport={'width': 1180, 'height': 520})
        self.addCleanup(self.browser_context.close)
        self.browser_context.add_init_script("""Object.defineProperty(navigator, 'clipboard', {
            value: {writeText: async text => { window.copied = text; }}
        })""")

    def select(self, page, text):
        point = page.evaluate("""text => {
            const node = [...document.querySelectorAll('#screen span')].find(
                s => s.textContent.includes(text));
            const box = node.getBoundingClientRect();
            const width = box.width / node.textContent.length;
            return [box.x + (node.textContent.indexOf(text) + .25) * width,
                box.y + box.height / 2, width];
        }""", text)
        x, y, width = point
        page.mouse.move(x, y)
        page.mouse.down()
        page.mouse.move(x + (len(text) - .55) * width, y, steps=6)
        page.mouse.up()
        self.until(page, 'text => window.copied === text', text)

    def test_mouse_copy_focus_and_hover_scroll(self):
        self.intercept()
        self.long_reply()
        page = self.open('vm', '-w')
        keys = page.keyboard
        page.get_by_text('New session', exact=False).first.wait_for()
        keys.type(':new left')
        keys.press('Enter')
        self.until(page, "document.querySelector('#screen').innerText.includes('INSERT')")
        keys.type('leftdraft')
        keys.press('Escape')
        keys.type(':vsplit')
        keys.press('Enter')
        self.until(page, "document.querySelector('#screen').innerText.includes('│')")
        keys.type(':new right')
        keys.press('Enter')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('INSERT')")
        keys.type('rightdraft')
        self.until(page, "document.querySelector('#screen').innerText.includes('rightdraft')")
        self.until(page, "document.querySelector('#screen').innerText.includes('▶')")
        self.assertEqual(page.locator('#focus').count(), 0)
        self.select(page, 'leftdraft')
        self.until(page, "document.querySelector('#screen').innerText.includes('◀')")
        self.until(page, "document.querySelector('#cursor').hidden")
        self.snapshot(page, 'mouse')
        keys.press('Escape')
        keys.type('i-continued')
        self.until(page, "document.querySelector('#screen').innerText.includes('leftdraft-continued')")
        self.until(page, "document.querySelector('#screen').innerText.includes('rightdraft')")
        page.mouse.click(830, 130)
        self.until(page, "document.querySelector('#screen').innerText.includes('▶')")
        keys.press('Control+u')
        keys.type('lots of output')
        keys.press('Enter')
        self.scroll(page)
        keys.press('Escape')
        keys.type(':wqa!')
        keys.press('Enter')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def long_reply(self):
        answer = ''.join(f'line-{n:03} more text\n' for n in range(60)) + 'end-marker'
        self.provider.runtime_handler = lambda h, r, s: self.provider.reply(
            h, self.provider.response_body(s, answer).encode(), close_header=True)

    def scroll(self, page, split=True):
        self.until(page, "document.querySelector('#screen').innerText.includes('end-marker')")
        if split:
            page.mouse.click(100, 120)
            self.until(page, "document.querySelector('#screen').innerText.includes('◀')")
        page.mouse.move(900, 110)
        for _ in range(4):
            page.mouse.wheel(0, -100)
        self.until(page, "!document.querySelector('#screen').innerText.includes('end-marker')")
        if split:
            self.assertIn('◀', page.locator('#screen').inner_text())
        for _ in range(5):
            page.mouse.wheel(0, 100)
        self.until(page, "document.querySelector('#screen').innerText.includes('end-marker')")

        # A burst must not strand the next edit behind one POST per tick.
        # Down at the bottom, then up, has a visible effect despite net zero.
        page.evaluate("""() => {
            const send = window.fetch;
            window.wheelPosts = [];
            window.fetch = async (path, options) => {
                if (path === '/input' || path === '/scroll') {
                    window.wheelPosts.push(options.body);
                    await new Promise(resolve => setTimeout(resolve, 30));
                }
                return send(path, options);
            };
            const screen = document.querySelector('#screen');
            for (let i = 0; i < 120; i++) screen.dispatchEvent(new WheelEvent('wheel', {
                clientX: 900, clientY: 110, deltaY: i % 20 < 10 ? 100 : -100,
                bubbles: true, cancelable: true
            }));
        }""")
        self.until(page, "!document.querySelector('#screen').innerText.includes('end-marker')")
        page.keyboard.type('Z')
        self.until(page, "document.querySelector('#screen').innerText.includes('Z')")
        posts = page.evaluate('window.wheelPosts')
        self.assertEqual(len(posts), 2)
        self.assertEqual(posts[1], 'Z')
        if split:
            self.assertEqual(posts[0].count('\x1b[<'), 120)
            self.assertIn('◀', page.locator('#screen').inner_text())
        else:
            self.assertEqual(len(posts[0].split(',')), 120)
        page.keyboard.press('Backspace')

    def audio_fixture(self):
        import http.server
        import threading
        from test_vm_voice import Realtime, write_irc_config

        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Realtime)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        server.calls = []
        server.duplex = server.browser = True
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.env.pop('SNAJPAGENT_TEST_OPENAI_BASE', None)
        path = self.state / 'config.ini'
        write_irc_config(path, server.server_port, 'host-model')
        path.write_text(path.read_text() + '\n[audio]\nprovider=fake\nrealtime_model=gpt-realtime\n'
                        'capture_device=nonexistent-test-input\nplayback_device=nonexistent-test-output\n')
        self.intercept()
        # Synthetic endpoints: deliver identifiable PCM and inspect scheduled samples.
        self.browser_context.add_init_script('''
            window.requested = window.stopped = window.played = 0;
            const track = window.testTrack = {stop(){ ++window.stopped; }};
            Object.defineProperty(navigator, 'mediaDevices', {value:{getUserMedia: async () => {
                ++window.requested;
                if (window.deny) throw new Error('test denial');
                return {getTracks:()=>[track], getAudioTracks:()=>[track]};
            }}});
            window.AudioContext = class {
                sampleRate = 24000;
                currentTime = 1;
                resume() {}
                createMediaStreamSource() { return {connect(){}}; }
                createScriptProcessor(n) {
                    const data = new Float32Array(n).fill(0.25);
                    return {connect() {
                        this.timer = setInterval(() => this.onaudioprocess({
                            inputBuffer:{getChannelData:()=>data}}), 22);
                    }, disconnect(){clearInterval(this.timer);}};
                }
                createBuffer(c,n,r) {
                    const data = new Float32Array(n);
                    return {getChannelData:()=>data, duration:n/r};
                }
                createBufferSource() { return {connect(){}, start(){
                    if (this.buffer.getChannelData(0).includes(0.125)) ++window.played;
                }}; }
                async close() {}
            };
        ''')
        return server

    def enter(self, page, command):
        page.keyboard.type(command)
        page.keyboard.press('Enter')

    def begin_audio(self, page):
        self.enter(page, '/voice on')
        self.until(page, "!document.querySelector('#audio').hidden")
        page.locator('#audio').click()

    @unittest.skipUnless(os.getenv('WEB_AUDIO'), 'requires audio and WebSocket support')
    def test_browser_voice(self):
        server = self.audio_fixture()
        page = self.open('-w')
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        self.enter(page, '/voice on')
        self.until(page, "!document.querySelector('#audio').hidden")
        self.assertEqual(page.evaluate('window.requested'), 0)
        page.locator('#audio').click()
        self.until(page, 'window.played > 0')
        self.assertTrue(server.calls[0].is_set())
        self.enter(page, '/voice mute')
        self.until(page, 'window.testTrack.enabled === false')
        self.enter(page, '/voice unmute')
        self.until(page, 'window.testTrack.enabled === true')
        self.enter(page, '/voice off')
        self.until(page, 'window.stopped === 1')
        page.evaluate('window.deny = true')
        self.begin_audio(page)
        self.until(page, "document.querySelector('#status').innerText.includes('permissions')")
        self.assertFalse(server.calls[1].is_set())
        self.enter(page, '/exit')
        self.assertEqual(self.process.wait(timeout=8), 0)

    @unittest.skipUnless(os.getenv('WEB_AUDIO'), 'requires audio and WebSocket support')
    def test_workspace_voice(self):
        server = self.audio_fixture()
        page = self.open('vm', '-w', '-N', 'voices')
        self.until(page, "document.querySelector('#screen').innerText.includes('New session')")
        self.enter(page, ':new')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('INSERT')")
        self.begin_audio(page)
        self.until(page, 'window.played > 0')
        page.keyboard.press('Escape')
        self.enter(page, ':split')
        self.until(page, "document.querySelector('#screen').innerText.includes('▼')")
        self.enter(page, ':new')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('INSERT')")
        self.enter(page, '/voice on')
        self.until(page, "document.querySelector('#screen').innerText.includes('active in another')")
        self.assertEqual(len(server.calls), 1)
        second = self.browser_context.new_page()
        self.addCleanup(second.close)
        second.goto(self.url)
        self.until(page, 'window.stopped === 1')
        self.until(second, "document.querySelector('#screen').innerText.includes('active in another')")
        self.assertEqual(second.evaluate('window.requested'), 0)
        self.begin_audio(second)
        self.until(second, 'window.played > 0')
        self.assertEqual(len(server.calls), 2)
        self.enter(second, '/voice off')
        self.until(second, 'window.stopped === 1')
        second.keyboard.press('Escape')
        self.enter(second, ':qa')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_single_mouse_copy(self):
        self.intercept()
        self.long_reply()
        page = self.open('-w')
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        page.keyboard.type('selected text')
        self.until(page, "document.querySelector('#screen').innerText.includes('selected text')")
        self.select(page, 'selected text')
        page.keyboard.press('Enter')
        self.scroll(page, split=False)
        page.keyboard.type('/exit')
        page.keyboard.press('Enter')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_font_size_is_local_and_remeasures_the_grid(self):
        self.intercept()
        page = self.open('vm', '-w')
        self.enter(page, ':new')
        self.until(page, "display.innerText.includes('INSERT')")
        page.keyboard.type('draft-kept')
        self.until(page, "display.innerText.includes('draft-kept')")
        before = page.evaluate('gridColumns')
        page.keyboard.press('Escape')
        self.enter(page, ':set fontsize=11')
        self.until(page, '''cols => gridColumns > cols && document.activeElement === keys &&
            gridColumns === viewport.cols && painted.length === viewport.rows''', before)
        self.enter(page, ':set fontsize')
        size = page.get_by_role('spinbutton')
        size.wait_for()
        self.assertEqual(size.input_value(), '11')
        size.fill('0')
        size.press('Enter')
        self.assertTrue(size.is_visible())
        size.press('Escape')
        page.reload()
        self.until(page, "display.innerText.includes('draft-kept')")
        self.assertEqual(page.evaluate('getComputedStyle(display).fontSize'), '11px')
        self.select(page, 'draft-kept')
        self.assertFalse(self.provider.requests)
        page.keyboard.press('Escape')
        self.enter(page, ':wqa!')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_single_font_dialog_preserves_input(self):
        page = self.open('-w')
        self.until(page, "display.innerText.includes('›')")
        page.keyboard.type('draft')
        page.keyboard.press('Control+Shift+Space')
        size = page.get_by_role('spinbutton')
        size.fill('12')
        size.press('Enter')
        self.until(page, "getComputedStyle(display).fontSize === '12px' && "
                   "document.activeElement === keys")
        page.keyboard.type('-kept')
        self.until(page, "display.innerText.includes('draft-kept')")
        self.assertFalse(self.provider.requests)
        page.keyboard.press('Control+u')
        self.enter(page, '/exit')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_repaint_reuses_runs_and_keeps_copy_snapshot(self):
        page = self.open('vm', '-w')
        self.until(page, "display.innerText.includes('New session')")
        result = page.evaluate('''async () => {
            const tick = () => new Promise(resolve => requestAnimationFrame(resolve));
            const frame = (...runs) => draw([1, 80, -1, -1, 1, '1;0,0,80,1,1', [0, ...runs]]);
            const divider = [1, 2, 7, 0, '│'];
            frame(2, 1, 2, 0, '界', ...divider, 3, 65536, 0, 0, 'abc');
            await tick();
            const row = display.firstChild, first = row.firstChild.firstChild;
            const bar = row.children[1], last = row.lastChild;
            const snapshot = painted[0];
            frame(3, 0, 0, 0, 'new', ...divider, 3, 0, 0, 0, 'abc');
            await tick();
            const update = [row.textContent, first === row.firstChild.firstChild,
                bar === row.children[1], getComputedStyle(bar).opacity,
                row.firstChild.style.fontWeight, last.style.color !== 'transparent',
                copyCells(snapshot)];
            frame(1, 0, 0, 0, 'x');
            await tick();
            return [update, row.childElementCount, row.textContent];
        }''')
        self.assertEqual(result, [['new│abc', True, True, '1', '', True,
                                   ['界', '', '│', ' ', ' ', ' ']], 1, 'x'])

    def test_paint_coalesces_partial_updates(self):
        page = self.open('-w')
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        # Exercise the embedded renderer in a single JS task so the test is
        # independent of network packet boundaries and display refresh rate.
        result = page.evaluate('''async () => {
            const screen = document.querySelector('#screen');
            const tick = () => new Promise(resolve => requestAnimationFrame(resolve));
            const row = (n, text) => [n, text.length, 0, 0, 0, text];
            const line = n => screen.children[n].textContent;
            draw([3, 60, 2, 1, 0, '', row(0, 'old'), row(1, 'erase'), row(2, 'draft')]);
            await tick();
            const draft = screen.lastChild.firstChild;
            const changes = new MutationObserver(() => {});
            changes.observe(screen, {subtree:true, childList:true});
            // Prompt removal, streaming output and prompt repaint. The last
            // delta alone does not include the new first row or the clear.
            draw([3, 60, -1, -1, 0, '', [2], row(0, 'partial')]);
            draw([3, 60, -1, -1, 0, '', row(0, 'answer'), [1]]);
            draw([3, 60, 2, 5, 0, '', row(2, 'draft')]);
            const pending = [changes.takeRecords().length, line(0), line(1), line(2)];
            changes.disconnect();
            await tick();
            const after = [line(0), line(1), line(2), draft === screen.lastChild.firstChild,
                !document.querySelector('#cursor').hidden];
            draw([4, 50, 0, 1, 0, '', row(3, 'stale')]);
            draw([2, 32, -1, -1, 0, '', row(0, 'resized'), [1]]);
            await tick();
            return [pending, after, screen.childElementCount, screen.textContent];
        }''')
        self.assertEqual(result, [[0, 'old', 'erase', 'draft'],
                                  ['answer', '', 'draft', True, True], 2, 'resized'])

    def test_last_row_corner(self):
        self.start('vm', '-w')
        for platform, cells in [('MacIntel', 1), ('iPhone', 1), ('iPad', 1), ('Linux x86_64', 0)]:
            with self.subTest(platform=platform):
                page = self.browser.new_page(viewport={'width': 390, 'height': 655})
                self.addCleanup(page.close)
                page.add_init_script(f"Object.defineProperty(navigator, 'platform', "
                                     f"{{value: '{platform}', configurable:true}})")
                page.goto(self.url)
                self.until(page, "document.querySelector('#screen').innerText.includes('NORMAL')")
                self.snapshot(page, 'corner-' + platform)
                first, last, column, cursor, right, width = page.evaluate('''async () => {
                    const screen = document.querySelector('#screen');
                    const cols = Number(dimensions.split(' ')[1]);
                    draw([2, cols, 1, 2, 0, '', [0, 1, 0, 0, 0, 'a'],
                        [1, cols, 0, 0, 0, 'x'.repeat(cols)]]);
                    await new Promise(resolve => requestAnimationFrame(resolve));
                    const top = screen.firstChild.firstChild.getBoundingClientRect();
                    const bottom = screen.lastChild.firstChild.getBoundingClientRect();
                    const w = bottom.width / cols;
                    const [col] = position({clientX: bottom.x + 2.5 * w, clientY: bottom.y + 3});
                    return [top.x, bottom.x / w, col,
                        (document.querySelector('#cursor').getBoundingClientRect().x - bottom.x) / w,
                        bottom.right, innerWidth];
                }''')
                self.assertEqual(first, 0)
                self.assertAlmostEqual(last, cells, delta=.05)
                self.assertEqual(column, 2)
                self.assertAlmostEqual(cursor, 2, delta=.05)
                self.assertLessEqual(right, width + .1)

    def test_resume_open_tab(self):
        page = self.open('vm', '-w', '-N', 'lab')
        page.keyboard.type(':new')
        page.keyboard.press('Enter')
        self.until(page, "document.querySelector('#screen').innerText.includes('INSERT')")
        page.keyboard.type('Kept draft')
        self.until(page, "document.querySelector('#screen').innerText.includes('Kept draft')")
        for selector in (('--last',), ('-w', '--resume', 'lab')):
            self.process.send_signal(signal.SIGINT)
            self.assertEqual(self.process.wait(timeout=8), 0)
            self.until(page, "document.querySelector('#keys').disabled")
            host, old = self.host, self.headers
            self.start('vm', *selector)
            self.assertEqual(self.host, host)
            self.request('/open', b'24 100', 403, headers=old)
            self.until(page, "!document.querySelector('#keys').disabled")
            self.until(page, "document.querySelector('#screen').innerText.includes('Kept draft')")
            page.keyboard.press('Escape')
            page.keyboard.type(':web status')
            page.keyboard.press('Enter')
            self.until(page, "document.querySelector('#screen').innerText.includes('Web on')")
        page.reload()
        self.until(page, "document.querySelector('#screen').innerText.includes('Kept draft')")

    def test_single_open_tab(self):
        page = self.open('-w', '-N', 'one')
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        sid, = self.state.glob('sessions/*/view.sock')
        self.process.send_signal(signal.SIGINT)
        self.assertEqual(self.process.wait(timeout=8), 0)
        self.until(page, "document.querySelector('#keys').disabled")
        host = self.host
        self.start('--resume', sid.parent.name)
        self.assertEqual(self.host, host)
        self.until(page, "!document.querySelector('#keys').disabled")
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        page.keyboard.type('Recovered tab')
        self.until(page, "document.querySelector('#screen').innerText.includes('Recovered tab')")
        self.assertEqual(list(self.state.glob('sessions/*/view.sock')), [sid])

    def test_workspace_keyboard_and_resize(self):
        page = self.open('vm', '-w', '-N', 'example')
        keys = page.keyboard
        page.get_by_text('New session', exact=False).first.wait_for()
        keys.type(':new')
        keys.press('Enter')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('INSERT')")
        keys.type('Draft from browser')
        keys.press('Escape')
        keys.type(':vsplit')
        keys.press('Enter')
        self.until(page, "document.querySelector('#screen').innerText.includes('│')")
        self.until(page, "document.querySelector('#cursor').offsetLeft > innerWidth / 2")
        keys.press('F2')
        keys.press('h')
        self.until(page, "document.querySelector('#cursor').offsetLeft < innerWidth / 2")
        self.snapshot(page, 'split')
        keys.press('Control+w')
        keys.press('l')
        self.until(page, "document.querySelector('#cursor').offsetLeft > innerWidth / 2")
        keys.press('i')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('INSERT')")
        keys.press('Control+[')
        self.until(page, "document.querySelector('#screen').lastChild.innerText.startsWith('NORMAL')")
        before = page.locator('#screen > div').count()
        page.set_viewport_size({'width': 960, 'height': 484})
        self.until(page, "n => document.querySelector('#screen').childElementCount < n",
                   arg=before)
        page.reload()
        self.until(page, "document.querySelector('#screen').innerText.includes('Draft from')")
        self.snapshot(page, 'reload')
        keys.type(':wqa!')
        keys.press('Enter')
        self.assertEqual(self.process.wait(timeout=8), 0)

    def test_classic_input_and_tab_transfer(self):
        page = self.open('--web')
        self.until(page, "document.querySelector('#screen').innerText.includes('›')")
        page.keyboard.type('Hello ')
        page.evaluate("""() => {
            const data = new DataTransfer();
            data.setData('text/plain', 'svět!');
            document.querySelector('#keys').dispatchEvent(new ClipboardEvent('paste', {
                clipboardData: data, bubbles: true, cancelable: true
            }));
        }""")
        self.until(page, "document.querySelector('#screen').innerText.includes('Hello svět!')")
        page.keyboard.press('Enter')
        self.until(page, "document.querySelector('#screen').innerText.includes('Local test')")
        page.keyboard.type('Saved draft')
        self.until(page, "document.querySelector('#screen').innerText.includes('Saved draft')")
        other = self.browser.new_page()
        self.addCleanup(other.close)
        other.goto(self.url)
        self.until(other, "document.querySelector('#screen').innerText.includes('Saved draft')")
        self.until(page, "document.querySelector('#keys').disabled")
        self.snapshot(other, 'single')
        other.keyboard.press('Control+u')
        other.keyboard.type('/exit')
        other.keyboard.press('Enter')
        self.assertEqual(self.process.wait(timeout=8), 0)


if __name__ == '__main__':
    unittest.main()
