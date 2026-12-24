#!/usr/bin/env python3
"""Build Hearth's compressed offline dictionary from WordNet 3.0.

Usage:
    python3 tools/make_dictionary.py /path/to/wordnet dictionary.dat

Get the data (NLTK mirror of Princeton WordNet 3.0):
    curl -LO https://raw.githubusercontent.com/nltk/nltk_data/gh-pages/packages/corpora/wordnet.zip
    unzip wordnet.zip

Output format (little-endian):
    Header (32 bytes):
        char magic[8]   = "HRTHDICT"
        u32  version    = 1
        u32  n_entries
        u32  words_off  absolute offset of null-terminated sorted word list
        u32  words_bytes
        u32  idx_off    absolute offset of n_entries {u32 word_off, u32 def_off}
        u32  defs_off   absolute offset of definitions blob
    Each definition record at def_off: u16 len + len bytes of text.
        Text is UTF-8/ASCII lines separated by '\n':
            "n. a score in baseball ..."
            "v. move fast ..."
    Inflected exception forms (went, children, ...) are added as alias
    entries pointing at the base word's definition record.

WordNet 3.0 Copyright 2006 by Princeton University. All rights reserved.
WordNet is distributed under the WordNet 3.0 license (see LICENSE-WORDNET.txt).
"""
import os
import re
import struct
import sys
from collections import defaultdict

MAGIC = b"HRTHDICT"
VERSION = 1
POS_FILES = [("noun", "n"), ("verb", "v"), ("adj", "a"), ("adv", "r")]
POS_ORDER = {"n": 0, "v": 1, "a": 2, "r": 3}
POS_LABEL = {"n": "n.", "v": "v.", "a": "adj.", "r": "adv."}
MAX_SENSES = 4
MAX_GLOSS = 150
MAX_WORD_LEN = 48
MAX_DEF_LEN = 512

VALID_LEMMA = re.compile(r"^[a-z][a-z'-]*$")


def clean_gloss(raw):
    """Keep the meaning, drop the quoted usage examples."""
    g = raw.strip()
    # WordNet examples follow the definition as: ; "example" ; "example"
    cut = g.find('; "')
    if cut >= 0:
        g = g[:cut]
    # A few entries put an example directly in quotes after a space.
    cut = g.find(' "')
    if cut >= 0:
        g = g[:cut]
    g = re.sub(r"\s+", " ", g).strip()
    if len(g) > MAX_GLOSS:
        g = g[:MAX_GLOSS].rsplit(" ", 1)[0].rstrip(",;:.") + "..."
    if g[:1].islower():
        g = g[0].upper() + g[1:]
    return g


def parse_data(path, poskey, synsets):
    with open(path, encoding="latin-1") as f:
        for line in f:
            if "|" not in line or line.startswith(" "):
                continue
            head, gloss = line.split("|", 1)
            toks = head.split()
            if len(toks) < 4:
                continue
            offset = int(toks[0])
            synsets[(poskey, offset)] = clean_gloss(gloss)


def parse_tags(path, tags):
    """Map (poskey, offset) -> SemCor tag count for cross-POS ranking."""
    posmap = {"1": "n", "2": "v", "3": "a", "4": "r", "5": "a"}
    with open(path, encoding="latin-1") as f:
        for line in f:
            t = line.split()
            if len(t) < 4:
                continue
            key = t[0]
            pct = key.find("%")
            if pct <= 0 or pct + 1 >= len(key):
                continue
            pos = posmap.get(key[pct + 1])
            if not pos:
                continue
            try:
                tags[(pos, int(t[1]))] = int(t[3])
            except ValueError:
                continue


def parse_index(path, poskey, synsets, tags, senses):
    with open(path, encoding="latin-1") as f:
        for line in f:
            if line.startswith("  ") or line.startswith(" "):
                continue
            t = line.split()
            if len(t) < 6:
                continue
            lemma = t[0]
            if "_" in lemma or not VALID_LEMMA.match(lemma):
                continue
            if len(lemma) > MAX_WORD_LEN:
                continue
            try:
                p_cnt = int(t[3])
                offs = t[4 + p_cnt + 2:]
            except ValueError:
                continue
            for sense_no, off in enumerate(offs, 1):
                try:
                    offi = int(off)
                except ValueError:
                    continue
                gloss = synsets.get((poskey, offi))
                if not gloss:
                    continue
                senses[lemma].append((tags.get((poskey, offi), 0), sense_no, poskey, gloss))


def parse_exceptions(wn_dir, entries):
    """Add inflected forms from WordNet's exception lists as aliases."""
    aliases = {}
    for fname, poskey in [("noun.exc", "n"), ("verb.exc", "v"), ("adj.exc", "a"), ("adv.exc", "r")]:
        path = os.path.join(wn_dir, fname)
        if not os.path.exists(path):
            continue
        with open(path, encoding="latin-1") as f:
            for line in f:
                t = line.split()
                if len(t) < 2:
                    continue
                inflected, bases = t[0], t[1:]
                if inflected in entries or inflected in aliases:
                    continue
                if not VALID_LEMMA.match(inflected) or len(inflected) > MAX_WORD_LEN:
                    continue
                for base in bases:
                    if base in entries:
                        aliases[inflected] = base
                        break
    return aliases


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: make_dictionary.py /path/to/wordnet output.dat")
    wn_dir, out_path = sys.argv[1], sys.argv[2]

    synsets = {}
    for fname, poskey in POS_FILES:
        parse_data(os.path.join(wn_dir, "data." + fname), poskey, synsets)
    print(f"synsets: {len(synsets)}")

    tags = {}
    parse_tags(os.path.join(wn_dir, "index.sense"), tags)

    senses = defaultdict(list)
    for fname, poskey in POS_FILES:
        parse_index(os.path.join(wn_dir, "index." + fname), poskey, synsets, tags, senses)
    print(f"headwords: {len(senses)}")

    # Rank: tagged-in-SemCor senses first (most common meaning), then by POS, then sense number.
    entries = {}
    for lemma, sl in senses.items():
        sl.sort(key=lambda s: (-s[0], POS_ORDER[s[2]], s[1]))
        lines = []
        seen = set()
        for _tag, _no, poskey, gloss in sl:
            if gloss in seen:
                continue
            seen.add(gloss)
            lines.append(f"{POS_LABEL[poskey]} {gloss}")
            if len(lines) >= MAX_SENSES:
                break
        text = "\n".join(lines)
        while len(text.encode("utf-8")) > MAX_DEF_LEN and len(lines) > 1:
            lines.pop()
            text = "\n".join(lines)
        if not text:
            continue
        entries[lemma] = text

    aliases = parse_exceptions(wn_dir, entries)
    for alias, base in aliases.items():
        entries[alias] = entries[base]
    print(f"entries incl. {len(aliases)} inflections: {len(entries)}")

    # Assign one definition record per unique definition text.
    words = sorted(entries)
    def_blob = bytearray()
    def_offsets = {}
    for w in words:
        text = entries[w]
        if text not in def_offsets:
            data = text.encode("utf-8")
            def_offsets[text] = len(def_blob)
            def_blob += struct.pack("<H", len(data))
            def_blob += data

    words_blob = bytearray()
    word_pos = []
    for w in words:
        word_pos.append(len(words_blob))
        words_blob += w.encode("ascii") + b"\0"

    idx_records = []
    for w, wpos in zip(words, word_pos):
        idx_records.append((wpos, def_offsets[entries[w]]))

    header_size = 32
    words_off = header_size
    idx_off = words_off + len(words_blob)
    defs_off = idx_off + len(idx_records) * 8
    if len(def_blob) > 0xFFFFFFFF:
        sys.exit("definitions too large for 32-bit offsets")
    if words_off + len(words_blob) > 0xFFFFFFFF or defs_off > 0xFFFFFFFF:
        sys.exit("dictionary too large for 32-bit offsets")

    out_dir = os.path.dirname(os.path.abspath(out_path))
    os.makedirs(out_dir, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(struct.pack("<8sIIIIII", MAGIC, VERSION, len(words), words_off,
                            len(words_blob), idx_off, defs_off))
        f.write(words_blob)
        for wpos, dpos in idx_records:
            f.write(struct.pack("<II", words_off + wpos, defs_off + dpos))
        f.write(def_blob)

    total = os.path.getsize(out_path)
    print(f"entries: {len(words)}  words: {len(words_blob)/1024:.0f} KB  "
          f"defs: {len(def_blob)/1024:.0f} KB  file: {total/1024/1024:.1f} MB")


if __name__ == "__main__":
    main()
