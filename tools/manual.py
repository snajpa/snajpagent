#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Render the installed reference for the documentation site on stdout."""

import re
import subprocess
import sys
import xml.etree.ElementTree as ET


def title_text(element):
    return " ".join("".join(element.itertext()).split())


def serialize(element):
    return ET.tostring(element, encoding="unicode", method="html")


fragment = subprocess.check_output(
    ["mandoc", "-Thtml", "-O", "fragment", "snajpagent.1"], encoding="utf-8")
manual = ET.fromstring("<div>" + fragment + "</div>").find("div[@class='manual-text']")
manual.tag = "main"
manual.set("id", "reference")
manual.set("tabindex", "-1")
# The man NAME line supplies the web introduction, not a second content source.
name = manual.find("section")
intro = serialize(name.find("p"))
manual.remove(name)
contents = ET.Element("div")
# Section headings supply the labels and links for each group.
groups = {"SYNOPSIS": "Start here", "Working_with_a_session": "Use a session",
          "Vim_workspace": "Workspaces and media",
          "Native_IRC": "Network and options", "Commands": "Reference",
          "Sessions_and_files": "Storage and recovery",
          "Building_and_installing": "Appendix"}
# Old published fragments whose headings were renamed during the reorganization.
legacy = {"Getting started": "USING SNAJPAGENT",
          "Editing keys": "INTERACTIVE INPUT", "Views and prompt": "DISPLAY",
          "Routing, identity and history": "IRC MODE"}
ids = {node.get("id") for node in manual.iter()}
for section in manual.findall("section"):
    heading = section.find("h1")
    if heading.get("id") in groups:
        ET.SubElement(contents, "h3").text = groups[heading.get("id")]
        entries = ET.SubElement(contents, "ul")
    label = title_text(heading)
    if label.isupper():
        label = label.capitalize()
    item = ET.SubElement(entries, "li")
    subheads = section.findall("section/h2")
    if subheads:
        details = ET.SubElement(item, "details")
        ET.SubElement(details, "summary").text = label
        children = ET.SubElement(details, "ul")
        for child in [heading] + subheads:
            link = ET.SubElement(ET.SubElement(children, "li"), "a", href="#" + child.get("id"))
            link.text = "Overview" if child is heading else title_text(child)
    else:
        ET.SubElement(item, "a", href="#" + heading.get("id")).text = label
    for title in [heading] + subheads:
        label = title_text(title)
        # Keep the former groff section URLs as well as mandoc's entry permalinks.
        for alias in sorted({label.upper(), legacy.get(label, label.upper())}):
            if alias not in ids:
                ids.add(alias)
                ET.SubElement(title, "a", name=alias, attrib={
                    "class": "anchor-alias", "aria-hidden": "true"})
        title.tag = "h2" if title is heading else "h3"
        if label.isupper():
            title.find("a").text = label.capitalize()
        title.set("tabindex", "-1")
        ET.SubElement(title, "a", href="#contents", attrib={
            "class": "toc-return", "aria-label": "Back to contents"}).text = "↑"

# mandoc links ordinary terms but skips leading-slash command names.
for term in manual.iter("dt"):
    text = title_text(term)
    if term.get("id") or not text.startswith("/"):
        continue
    name = text.split()[0].rstrip(",")
    anchor, suffix = name, 1
    while anchor in ids:
        suffix += 1
        anchor = name + "-" + str(suffix)
    ids.add(anchor)
    term.set("id", anchor)
    link = ET.Element("a", href="#" + anchor, **{"class": "permalink"})
    link.text, term.text = term.text, None
    link.extend(list(term))
    term[:] = [link]

# Index the first definition and its aliases. /cat has its own tutorial section.
commands = {"/cat": "Page_a_local_file"}
for section in manual.findall("section"):
    if section.find("h2").get("id") == "Troubleshooting":
        continue
    for term in section.iter("dt"):
        text = title_text(term)
        if text.startswith("/"):
            for command in re.findall(r"(?:^|, )(/(?:[a-zA-Z]+|\?))(?=[ ,]|$)", text):
                commands.setdefault(command, term.get("id"))
index = ET.Element("ul", {"class": "command-list"})
for command, anchor in sorted(commands.items(), key=lambda pair: pair[0].lower()):
    item = ET.SubElement(index, "li")
    ET.SubElement(item, "a", href="#" + anchor).text = command

sys.stdout.write("""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="description" content="snajpagent user manual: commands, configuration, native IRC, tools and troubleshooting.">
<title>snajpagent(1) — user manual</title>
<link rel="stylesheet" href="style.css">
<link rel="canonical" href="https://agent.snajpa.net/manual.html">
</head>
<body class="manual">
<a class="skip-link" href="#reference">Skip to reference</a>
<header class="manual-header" id="NAME">
<nav aria-label="Project"><a href="index.html">snajpagent</a> ·
<a href="guides.html">Guides</a> ·
<a href="downloads.html">Downloads</a> ·
<a href="https://github.com/snajpa/snajpagent#readme">README</a> ·
<a href="https://github.com/snajpa/snajpagent/blob/master/snajpagent.1">Manual source</a></nav>
<h1>snajpagent(1)</h1>
""" + intro + """
<nav aria-label="Quick lookup"><a href="#First_session">First session</a> ·
<a href="#command-index">Slash commands</a> · <a href="#Editing_keys">Keys</a> ·
<a href="#Configuration">Settings</a> · <a href="#Troubleshooting">Troubleshooting</a></nav>
</header>
<div class="manual-layout">
<nav class="manual-toc" aria-labelledby="contents">
<h2 id="contents" tabindex="-1">Contents</h2>
<a href="#command-index">Slash commands A–Z</a>
""" + serialize(contents) + "</nav>" + serialize(manual) + """
</div>
<nav aria-labelledby="command-index" class="command-index">
<h2 id="command-index" tabindex="-1">Slash commands</h2>
<p>Choose a command for syntax and examples. See the <a href="#Command_guide">task list</a>
for related commands or <a href="#Navigate_an_attached_pane">Vim controls</a> for pane keys.</p>
""" + serialize(index) + """
</nav>
<footer><a href="#contents">Contents</a> · <code>man snajpagent</code> ·
<a href="https://github.com/snajpa/snajpagent/blob/master/COPYING">GPL-2.0-only</a></footer>
</body>
</html>
""")
