# SPDX-License-Identifier: GPL-2.0-only
"""Optional Playwright keyboard and viewport checks against the real web server."""

import os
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
        self.until(page, "document.querySelector('#focus')?.offsetLeft > innerWidth / 2 - 20")
        self.select(page, 'leftdraft')
        self.until(page, "document.querySelector('#focus').offsetLeft < 5")
        self.snapshot(page, 'mouse')
        self.until(page, "document.querySelector('#screen').innerText.includes('rightdraft')")
        page.mouse.click(830, 130)
        self.until(page, "document.querySelector('#focus').offsetLeft > innerWidth / 2 - 20")
        keys.press('Control+u')
        keys.type('lots of output')
        keys.press('Enter')
        self.scroll(page)
        keys.press('Escape')
        keys.type(':qa!')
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
            self.until(page, "document.querySelector('#focus').offsetLeft < 5")
        page.mouse.move(900, 110)
        for _ in range(4):
            page.mouse.wheel(0, -100)
        self.until(page, "!document.querySelector('#screen').innerText.includes('end-marker')")
        if split:
            self.assertLess(page.locator('#focus').bounding_box()['x'], 5)
        for _ in range(5):
            page.mouse.wheel(0, 100)
        self.until(page, "document.querySelector('#screen').innerText.includes('end-marker')")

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
        keys.type(':qa!')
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
