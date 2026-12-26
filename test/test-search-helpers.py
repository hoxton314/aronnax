#!/usr/bin/python3
"""Usage: test-search-helpers.py ODF_HELPER [MSO_HELPER]"""

import subprocess
import sys
import tempfile
import zipfile

ODF = '''<?xml version="1.0"?>
<office:document-content xmlns:office="o" xmlns:text="t" xmlns:table="b"><office:body><office:text>
<text:p>Hello <text:span>bold</text:span> trailing<text:s/>R&amp;D ł</text:p>
<table:table-cell><text:p>first</text:p></table:table-cell><table:table-cell><text:p>second</text:p></table:table-cell>
</office:text></office:body></office:document-content>'''

DOCX = '''<w:document xmlns:w="w"><w:body>
<w:p><w:r><w:t>Hel</w:t></w:r><w:r><w:t>lo R&amp;D &amp;lt; &#x142;</w:t></w:r></w:p><w:p><w:r><w:t>next</w:t></w:r></w:p>
</w:body></w:document>'''


def text_of(helper, parts):
    with tempfile.NamedTemporaryFile(suffix=".zip") as f:
        with zipfile.ZipFile(f, "w") as z:
            for name, contents in parts.items():
                z.writestr(name, contents)
        f.flush()
        return subprocess.run([helper, f.name], stdout=subprocess.PIPE, check=True, text=True, encoding="utf-8").stdout


text = text_of(sys.argv[1], {"content.xml": ODF, "meta.xml": "<m><dc>The title</dc></m>"})
assert "The title" in text, text
assert "Hello bold trailing R&D ł\nfirst\nsecond\n" in text, text

if len(sys.argv) > 2:
    text = text_of(sys.argv[2], {
        "word/document.xml": DOCX,
        "word/settings.xml": "<s>settings</s>",
        "xl/drawings/drawing1.xml": "<a:t>shape</a:t>",
    })
    assert "Hello R&D &lt; ł next" in text, text
    assert "shape" in text and "settings" not in text, text
