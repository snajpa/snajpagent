#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check a rendered copy of www, including the manual and lesson sequence."""

from html.parser import HTMLParser
from pathlib import Path
import re
import sys
from urllib.parse import unquote, urlsplit


class Page(HTMLParser):
    def __init__(self, path):
        super().__init__()
        self.path = path
        self.ids = set()
        self.links = []
        self.steps = {}
        self.feed(path.read_text(encoding="utf-8"))
        self.close()

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        anchor = attrs.get("id") or (tag == "a" and attrs.get("name"))
        if anchor:
            assert anchor not in self.ids, (self.path, "duplicate", anchor)
            self.ids.add(anchor)
        for key in ("href", "src"):
            if key in attrs:
                self.links.append(attrs[key])
        if attrs.get("rel") in ("next", "prev"):
            self.steps[attrs["rel"]] = attrs["href"]


site = Path(sys.argv[1])
pages = {path.name: Page(path) for path in site.glob("*.html")}
visited = set()
pending = ["index.html"]
while pending:
    source = pending.pop()
    if source in visited:
        continue
    visited.add(source)
    for link in pages[source].links:
        url = urlsplit(link)
        if url.scheme or url.netloc:
            continue
        target = unquote(url.path) or source
        assert (site / target).is_file(), (source, link)
        if target in pages:
            if url.fragment:
                assert unquote(url.fragment) in pages[target].ids, (source, link)
            pending.append(target)
assert visited == set(pages), ("unreachable", set(pages) - visited)

lessons = []
step = pages["guides.html"].steps["next"]
while step:
    assert step not in lessons, ("lesson cycle", step)
    assert step in pages["guides.html"].links and "guides.html" in pages[step].links, step
    if lessons:
        assert pages[step].steps.get("prev") == lessons[-1], step
    lessons.append(step)
    step = pages[step].steps.get("next")
assert set(lessons) == {name for name, page in pages.items() if "lesson" in page.ids} - {"guides.html"}

# Each command offered in /help must lead to a manual entry, including aliases.
syntax = Path("src/commands.c").read_text(encoding="utf-8")
commands = set(re.findall(r'\{"(/[^" ]+)', syntax))
commands.update(re.findall(r'\(alias (/[^)]+)\)', syntax))
manual = (site / "manual.html").read_text(encoding="utf-8")
index = manual.split('class="command-list"', 1)[1].split("</ul>", 1)[0]
indexed = set(re.findall(r'>(/[^<]+)</a>', index))
assert commands and commands == indexed, commands ^ indexed
print(f"{len(pages)} pages, {len(lessons)} lessons, {len(indexed)} commands; "
      f"{sum(len(p.links) for p in pages.values())} references checked for local links")
