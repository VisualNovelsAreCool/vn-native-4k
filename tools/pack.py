"""Packs the built DLLs into clean zips and writes CHECKSUMS.txt.
Usage: TC=/path/to/llvm-mingw/bin python tools/pack.py OUTPUT_FOLDER     (needs: pip install pefile)
Build paths, symbols, build ids and build times are removed; the zips get fixed dates."""
import glob, hashlib, os, subprocess, sys, tempfile, zipfile
import pefile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODS = {"rance-x": ("RanceX4K", "d3d11.dll"), "rance-ix": ("Rance9Upscale", "d3d9.dll"),
        "muramasa": ("MuramasaUpscale", "d3d11.dll"), "hentai-prison": ("HenpriUpscale", "d3d11.dll"),
        "the-shell": ("ShellUpscale", "d3d11.dll"), "rewrite-plus": ("RewriteUpscale", "d3d9.dll"),
        "black-sheep-town": ("BstText", "version.dll")}


def clean(path):
    with tempfile.TemporaryDirectory() as t:
        out = os.path.join(t, "x.dll")
        subprocess.check_call([os.path.join(os.environ["TC"], "llvm-strip"), "--strip-all", "-o", out, path])
        data = open(out, "rb").read()
    old, p = pefile.PE(path), pefile.PE(data=data)
    p.FILE_HEADER.TimeDateStamp = 0
    if hasattr(p, "DIRECTORY_ENTRY_EXPORT"):
        p.DIRECTORY_ENTRY_EXPORT.struct.TimeDateStamp = 0
    p.OPTIONAL_HEADER.DATA_DIRECTORY[6].VirtualAddress = p.OPTIONAL_HEADER.DATA_DIRECTORY[6].Size = 0
    where = [(x.PointerToRawData, x.SizeOfRawData) for x in p.sections if x.Name.startswith(b".buildid")]
    data = bytearray(p.write())
    for o, n in where:   # build id and build time; wiped in the finished file because pefile writes parsed fields back
        data[o:o + n] = bytes(n)
    p = pefile.PE(data=bytes(data))
    p.OPTIONAL_HEADER.CheckSum = p.generate_checksum()
    data = p.write()
    code = lambda q, n: [s.get_data()[:s.Misc_VirtualSize] for s in q.sections if s.Name.startswith(n)]
    new = pefile.PE(data=data)
    for n in (b".text", b".data", b".reloc", b".tls"):
        assert code(old, n) == code(new, n), "cleaning changed " + n.decode()
    return bytes(data)


out = sys.argv[1]
os.makedirs(out, exist_ok=True)
sums = []
for mod, (name, dll) in MODS.items():
    files = {dll: clean(os.path.join(ROOT, "mods", mod, "build", dll)),
             "INSTALL.txt": open(os.path.join(ROOT, "mods", mod, "INSTALL.txt"), "rb").read(),
             "licenses/LICENSE.txt": open(os.path.join(ROOT, "LICENSE"), "rb").read()}
    for f in sorted(glob.glob(os.path.join(ROOT, "licenses", "*.txt"))):
        if mod == "black-sheep-town" and "FSR" in f:
            continue
        files["licenses/" + os.path.basename(f)] = open(f, "rb").read()
    z = os.path.join(out, name + ".zip")
    with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED) as zf:
        for n, b in files.items():
            i = zipfile.ZipInfo(n, (2020, 1, 1, 0, 0, 0))
            i.create_system, i.compress_type = 0, zipfile.ZIP_DEFLATED
            zf.writestr(i, b)
    sums += [(hashlib.sha256(open(z, "rb").read()).hexdigest(), name + ".zip"),
             (hashlib.sha256(files[dll]).hexdigest(), name + ".zip > " + dll)]
    print("packed", name + ".zip")
with open(os.path.join(ROOT, "CHECKSUMS.txt"), "w", newline="\n") as f:
    f.write("SHA-256 of the downloads and of the DLL inside each one\n\n" + "".join("%s  %s\n" % s for s in sums))
