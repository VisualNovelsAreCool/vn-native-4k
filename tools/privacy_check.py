"""Looks for personal traces in this folder and in the packed zips. Prints every hit; exit code 1 if there are any.
Usage: python tools/privacy_check.py ZIP_FOLDER [extra words to look for ...]     (needs: pip install pefile)"""
import datetime, getpass, glob, os, re, socket, sys, zipfile
import pefile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORDS = {w.lower() for w in [getpass.getuser(), socket.gethostname(), *sys.argv[2:]] if len(w) > 2}
PATTERN = re.compile(r"[A-Za-z]:[\\/](?!/)[\w .\\/+-]{4,90}|/(?:home|Users|c|a|mnt)/[\w./+-]{4,90}|[\w.+-]{2,}@[\w-]+\.[a-z]{2,}", re.I)
ALLOWED = re.compile(r"/home/runner/work/llvm-mingw|/c/llvm-mingw/bin", re.I)   # the compiler project's own build paths
hits = 0


def scan(name, data, license_text=False):
    global hits
    found = set()
    for enc, starts in (("latin-1", (0,)), ("utf-16-le", (0, 1))):
        for o in starts:
            t = data[o:].decode(enc, "ignore")
            low = t.lower()
            for w in WORDS:
                k = low.find(w)
                if k >= 0:
                    found.add("word at %d" % k)
            if not license_text and not name.endswith((".png", ".jpg")):   # picture data is random bytes; licenses name their own authors
                found |= {m.group() for m in PATTERN.finditer(t) if not ALLOWED.search(m.group())}
    if name.endswith(".png"):
        o, chunks = 8, set()
        while o < len(data):
            chunks.add(data[o + 4:o + 8].decode()); o += 12 + int.from_bytes(data[o:o + 4], "big")
        if chunks - {"IHDR", "IDAT", "IEND", "PLTE"}:
            found.add("picture metadata %s" % sorted(chunks))
    if name.endswith(".jpg"):
        o, parts = data.index(b"\xff\xd8") + 2, set()
        while data[o + 1] != 0xDA:   # up to the picture data
            parts.add(data[o + 1]); o += 2 + int.from_bytes(data[o + 2:o + 4], "big")
        if parts - {0xE0, 0xDB, 0xC0, 0xC2, 0xC4, 0xDD} or not data.endswith(b"\xff\xd9"):
            found.add("picture metadata %s" % sorted(map(hex, parts)))
    if name.endswith(".dll"):
        p = pefile.PE(data=data)
        if p.FILE_HEADER.TimeDateStamp or p.DIRECTORY_ENTRY_EXPORT.struct.TimeDateStamp: found.add("build time")
        if hasattr(p, "DIRECTORY_ENTRY_DEBUG"): found.add("debug data")
        if p.FILE_HEADER.NumberOfSymbols: found.add("symbols")
        if any(s.Name.startswith(b".buildid") and any(s.get_data()) for s in p.sections): found.add("build id or time")
    if found:
        hits += 1
        print("HIT ", name, sorted(found)[:12])


count = 0
for d, dirs, files in os.walk(ROOT):
    dirs[:] = [x for x in dirs if x not in (".git", "build")]
    for f in files:
        p = os.path.join(d, f); r = os.path.relpath(p, ROOT).replace("\\", "/")
        scan(r, r.encode() + b"\n" + open(p, "rb").read() if not f.endswith(".png") else open(p, "rb").read(), r.startswith("licenses/")); count += 1
for z in sorted(glob.glob(os.path.join(sys.argv[1], "*.zip"))):
    with zipfile.ZipFile(z) as zf:
        for i in zf.infolist():
            if i.date_time != (2020, 1, 1, 0, 0, 0) or i.extra or i.comment or zf.comment:
                hits += 1; print("HIT ", z, i.filename, "zip date or comment")
            scan(os.path.basename(z) + ">" + i.filename, zf.read(i), i.filename.startswith("licenses/")); count += 1
print("%d files checked, %d with hits" % (count, hits))
sys.exit(1 if hits else 0)
