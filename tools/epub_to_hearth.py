#!/usr/bin/env python3
"""Convert Project Gutenberg Ebookmaker EPUBs to Hearth TXT books + covers.

Usage: tools/epub_to_hearth.py [-o OUTDIR] book.epub [book.epub ...]

Output format (read by src/books.c):
  - "## Heading" lines are indexed chapters (chapter menu / instant jump)
  - "### Subheading" lines are non-indexed bold subheadings (e.g. play scenes)
  - hard line breaks inside a block (verse, drama) are kept as single newlines
  - blank lines separate paragraphs / stanzas
Project Gutenberg boilerplate (header, license, title/TOC page, tables) is
removed. Cover art is extracted and optimized to match the reader's covers.
"""
import argparse
import io
import os
import posixpath
import re
import sys
import zipfile
import xml.etree.ElementTree as ET

BREAK = "\x01"
SKIP_TAGS = {"script", "style", "head", "title", "table", "hr", "img", "svg",
             "audio", "video", "object", "nav"}
BLOCK_TAGS = {"p", "div", "section", "article", "blockquote", "pre", "ul",
              "ol", "li", "h1", "h2", "h3", "h4", "h5", "h6", "figure",
              "figcaption", "header", "footer", "main", "aside"}
HEADING_TAGS = {"h1": 2, "h2": 2, "h3": 3, "h4": 3, "h5": 3, "h6": 3}
CONTENTS_WORDS = {"contents", "table of contents", "the contents"}
WS_RE = re.compile(r"[ \t\r\n\f\v]+")


def local(tag):
    return tag.split("}")[-1]


def elem_text(el):
    return WS_RE.sub(" ", "".join(el.itertext())).strip()


def norm_title(s):
    return s.replace("\u2019", "'").replace("\u2018", "'").strip().lower()


def is_boilerplate(el):
    cls = (el.attrib.get("class") or "").split()
    return "pg-boilerplate" in cls


def is_transcriber_note(el):
    if local(el.tag) != "div":
        return False
    t = elem_text(el)
    return t.startswith("Transcriber’s Notes") or t.startswith("Transcriber's Notes")


def skip_element(el):
    tag = local(el.tag)
    if tag in SKIP_TAGS:
        return True
    if is_boilerplate(el) or is_transcriber_note(el):
        return True
    return False


def collect_text(el, out, pre=False):
    """Flatten inline content into a string; <br/> becomes BREAK (or \\n in pre)."""
    if el.text:
        out.append(el.text)
    for ch in el:
        if skip_element(ch):
            pass
        else:
            tag = local(ch.tag)
            if tag == "br":
                out.append("\n" if pre else BREAK)
            elif tag in BLOCK_TAGS:
                out.append("\n" if pre else BREAK)
                collect_text(ch, out, pre)
                out.append("\n" if pre else BREAK)
            else:
                collect_text(ch, out, pre)
        if ch.tail:
            out.append(ch.tail)


def clean_line(s):
    return WS_RE.sub(" ", s.replace("\u00a0", " ").replace("\u200b", "")).strip()


def extract_lines(el, pre=False):
    buf = []
    collect_text(el, buf, pre)
    raw = "".join(buf).replace("\r\n", "\n").replace("\r", "\n")
    if pre:
        lines = []
        for ln in raw.split("\n"):
            ln = ln.replace("\u00a0", " ").replace("\u200b", "")
            ln = re.sub(r"[ \t]+$", "", ln)
            lines.append(ln)
        while lines and not lines[0].strip():
            lines.pop(0)
        while lines and not lines[-1].strip():
            lines.pop()
        out = []
        for ln in lines:
            if not ln.strip():
                if out and out[-1] != "":
                    out.append("")
            else:
                out.append(ln.rstrip())
        return out
    lines = [clean_line(seg) for seg in raw.split(BREAK)]
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    out = []
    for ln in lines:
        if not ln and (not out or out[-1] == ""):
            continue
        out.append(ln)
    return out


def extract_heading_text(el):
    buf = []
    collect_text(el, buf)
    txt = "".join(buf).replace(BREAK, " ")
    return WS_RE.sub(" ", txt.replace("\u00a0", " ")).strip()


def parse_opf(z):
    cont = ET.fromstring(z.read("META-INF/container.xml"))
    opf_path = next(e.attrib["full-path"] for e in cont.iter()
                    if local(e.tag) == "rootfile")
    opf = ET.fromstring(z.read(opf_path))
    base = posixpath.dirname(opf_path)
    titles = [elem_text(e) for e in opf.iter() if local(e.tag) == "title"]
    title = next((t for t in titles if t), "Untitled")
    manifest = {}
    for e in opf.iter():
        if local(e.tag) != "item":
            continue
        href = posixpath.normpath(posixpath.join(base, e.attrib["href"]))
        manifest[e.attrib["id"]] = {
            "href": href,
            "media": e.attrib.get("media-type", ""),
            "props": (e.attrib.get("properties") or "").split(),
        }
    spine = [e.attrib["idref"] for e in opf.iter() if local(e.tag) == "itemref"]
    cover = None
    for it in manifest.values():
        if "cover-image" in it["props"]:
            cover = it["href"]
            break
    if cover is None:
        for e in opf.iter():
            if local(e.tag) == "meta" and e.attrib.get("name") == "cover":
                ref = e.attrib.get("content", "")
                if ref in manifest:
                    cover = manifest[ref]["href"]
                    break
    return title, manifest, spine, cover


class Converter:
    def __init__(self, book_title):
        self.book_title = norm_title(book_title)
        self.blocks = []

    def emit_para(self, lines):
        while lines and lines[0] == "":
            lines.pop(0)
        while lines and lines[-1] == "":
            lines.pop()
        if not lines:
            return
        text = "\n".join(lines)
        if text.strip():
            self.blocks.append(("p", text))

    def emit_heading(self, level, text):
        text = WS_RE.sub(" ", text).strip()
        if not text:
            return
        key = re.sub(r"[:\s]+$", "", text).lower()
        if key in CONTENTS_WORDS:
            return
        if level == 2 and norm_title(text) == self.book_title:
            return
        text = text.replace("\n", " ")
        self.blocks.append(("h%d" % level, text))

    def walk(self, el):
        for ch in el:
            if skip_element(ch):
                continue
            tag = local(ch.tag)
            if tag in HEADING_TAGS:
                self.emit_heading(HEADING_TAGS[tag], extract_heading_text(ch))
            elif tag in ("p", "li"):
                lines = extract_lines(ch, pre=False)
                # A block that consists only of whitespace / empty breaks is ignored.
                self.emit_para(lines)
            elif tag == "pre":
                self.emit_para(extract_lines(ch, pre=True))
            elif tag in ("div", "section", "article", "blockquote", "body",
                         "main", "figure", "header", "footer", "aside"):
                # Containers: if the element holds direct loose text and no
                # block children with content, render it as a paragraph.
                has_block_child = any(
                    local(c.tag) in BLOCK_TAGS or local(c.tag) in ("table", "hr")
                    for c in ch)
                if not has_block_child:
                    lines = extract_lines(ch, pre=False)
                    self.emit_para(lines)
                else:
                    if ch.text and ch.text.strip():
                        lines = extract_lines(ch, pre=False)
                        # only direct text, not descendants
                        direct = clean_line(ch.text)
                        if direct:
                            self.emit_para([direct])
                    self.walk(ch)
            elif tag in ("ul", "ol"):
                self.walk(ch)
            elif tag in SKIP_TAGS:
                continue
            else:
                # Inline or unknown element at block level: treat as a paragraph.
                lines = extract_lines(ch, pre=False)
                self.emit_para(lines)

    def serialize(self):
        parts = []
        for kind, text in self.blocks:
            if kind == "h2":
                parts.append("## " + text)
            elif kind == "h3":
                parts.append("### " + text)
            else:
                parts.append(text)
        return "\n\n".join(parts) + "\n"


def convert(epub_path, outdir):
    z = zipfile.ZipFile(epub_path)
    title, manifest, spine, cover_href = parse_opf(z)
    conv = Converter(title)
    used_spine = []
    for sid in spine:
        it = manifest.get(sid)
        if not it or "html" not in it["media"]:
            continue
        try:
            doc = ET.fromstring(z.read(it["href"]))
        except Exception as e:
            print("  WARN: parse failed %s: %s" % (it["href"], e), file=sys.stderr)
            continue
        body = next((e for e in doc.iter() if local(e.tag) == "body"), None)
        if body is None:
            continue
        # Gutenberg title/TOC page and license page carry pg-boilerplate header/footer.
        if any(is_boilerplate(e) for e in body.iter()):
            continue
        # Empty/cover-only spine items
        if not elem_text(body):
            continue
        used_spine.append(it["href"])
        conv.walk(body)
    txt = conv.serialize()
    # Keep the character set inside what the PSP fonts reliably cover.
    txt = (txt.replace("\u2010", "-").replace("\u2011", "-")
              .replace("\u2026", "...").replace("\u00ad", ""))

    safe = re.sub(r"[\\/:*?\"<>|\x00-\x1f]", "", title)
    safe = safe.replace("\u2019", "'").replace("\u2018", "'")
    safe = safe.replace("\u201c", '"').replace("\u201d", '"')
    safe = re.sub(r"\s+", " ", safe).strip().rstrip(".")
    os.makedirs(outdir, exist_ok=True)
    txt_path = os.path.join(outdir, safe + ".txt")
    with open(txt_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(txt)

    cover_info = ""
    if cover_href and cover_href in z.namelist():
        data = z.read(cover_href)
        cover_path = os.path.join(outdir, safe + ".jpg")
        try:
            from PIL import Image
            im = Image.open(io.BytesIO(data))
            im.load()
            ow, oh = im.size
            im = im.convert("RGB")
            if im.height > 360:
                nw = max(1, round(im.width * 360 / im.height))
                im = im.resize((nw, 360), Image.LANCZOS)
            buf = io.BytesIO()
            im.save(buf, "JPEG", quality=82, optimize=True, progressive=False)
            out = buf.getvalue()
            cover_info = "%dx%d->%dx%d %s->%dB" % (ow, oh, im.width, im.height,
                                                 len(data), len(out))
        except Exception as e:
            out = data
            cover_info = "raw %dB (PIL: %s)" % (len(out), e)
        with open(cover_path, "wb") as f:
            f.write(out)

    h2 = [t for k, t in conv.blocks if k == "h2"]
    h3 = [t for k, t in conv.blocks if k == "h3"]
    npara = sum(1 for k, _ in conv.blocks if k == "p")
    nonascii = sorted({c for c in txt if ord(c) > 0x7F and c not in
                       "’‘“”…—–éèêëáàâäíìîïóòôöúùûüçñÉÈÊËÀÂÄÔÖÛÜÇÑœŒæÆ£°§¶•·«»¡¿"})
    print("\n== %s" % os.path.basename(epub_path))
    print("  title: %s" % title)
    print("  spine used: %d/%d | blocks: %d paragraphs, %d chapters (##), %d sub (###)"
          % (len(used_spine), len(spine), npara, len(h2), len(h3)))
    print("  bytes: %d | UTF-8 chars: %d" % (len(txt.encode("utf-8")), len(txt)))
    if cover_info:
        print("  cover: %s" % cover_info)
    print("  h2 first: %s" % " | ".join(h2[:8]))
    print("  h2 last:  %s" % " | ".join(h2[-3:]))
    if nonascii:
        print("  non-ASCII extra: %r" % "".join(nonascii))
    return txt_path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--outdir", default=".")
    ap.add_argument("epubs", nargs="+")
    args = ap.parse_args()
    for p in args.epubs:
        convert(p, args.outdir)


if __name__ == "__main__":
    main()
