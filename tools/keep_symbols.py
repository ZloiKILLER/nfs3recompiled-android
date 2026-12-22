#!/usr/bin/env python3
"""Keep the unstripped libraries of a build, so that a crash report from it can be read for as long as it is played.

  python tools/keep_symbols.py [the build's signed APK]

Run after each signed build that leaves this machine.  crash.txt (the game's logs folder) names a function's place
as "libmain.so +0x..." and the build by libmain.so's build id; only the unstripped library with that id turns the
place into a function and a line, and the next build writes over it.  So libmain.so and libSDL3.so of both
architectures go from the last release build's folder to APK/symbols/<version>-<arm64 build id>/, with

  build.txt     the build ids, the commit, and what was changed or not in git
  changes.diff  the changes since that commit, as "git diff HEAD" has them
  mapping-<id>.txt   R8's: which lines of the Java code it moved into which, for a Java crash (retrace); the
                <id> is the first 12 signs after "r8-map-id-" in the crash's lines

A build with the same libraries and another Java code adds its map to those kept.

An APK given is looked into first: its libraries must be the ones kept.  A build kept already is left as it is.
To read a report, find its build id in APK/symbols/*/build.txt, then

  llvm-symbolizer --obj=APK/symbols/<version>-<id>/<architecture>/libmain.so 0x...
"""
import json
import re
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "android/app/build"
LIBRARIES = BUILD / "intermediates/merged_native_libs/release/mergeReleaseNativeLibs/out/lib"
METADATA = BUILD / "outputs/apk/release/output-metadata.json"
MAPPING = BUILD / "outputs/mapping/release/mapping.txt"
KEPT = ROOT / "APK/symbols"

FILES = ["%s/%s" % (abi, name) for abi in ("arm64-v8a", "armeabi-v7a") for name in ("libmain.so", "libSDL3.so")]


def build_id(data, what):
    """The GNU build id of the ELF library `data`, from its notes (stripping leaves them)."""
    if data[:4] != b"\x7fELF":
        raise SystemExit("%s: not a library" % what)
    wide = data[4] == 2
    table, = struct.unpack_from("<Q" if wide else "<I", data, 32 if wide else 28)
    entry, count = struct.unpack_from("<HH", data, 54 if wide else 42)
    for header in range(table, table + entry * count, entry):
        if struct.unpack_from("<I", data, header)[0] != 4:  # PT_NOTE
            continue
        at, = struct.unpack_from("<Q" if wide else "<I", data, header + (8 if wide else 4))
        size, = struct.unpack_from("<Q" if wide else "<I", data, header + (32 if wide else 16))
        end = at + size
        while at + 12 <= end:
            name, length, kind = struct.unpack_from("<III", data, at)
            text = at + 12 + (name + 3 & ~3)
            if kind == 3 and data[at + 12:at + 12 + name] == b"GNU\0":
                return data[text:text + length].hex()
            at = text + (length + 3 & ~3)
    raise SystemExit("%s: no build id in it" % what)


def git(*arguments):
    return subprocess.run(("git", "-C", str(ROOT)) + arguments, stdout=subprocess.PIPE, check=True).stdout


def main():
    missing = [str(path) for path in [METADATA, MAPPING] + [LIBRARIES / file for file in FILES] if not path.is_file()]
    if missing:
        raise SystemExit("no release build here:\n  " + "\n  ".join(missing))
    ids = {file: build_id((LIBRARIES / file).read_bytes(), LIBRARIES / file) for file in FILES}
    if len(sys.argv) > 1:
        with zipfile.ZipFile(sys.argv[1]) as apk:
            for file in FILES:
                theirs = build_id(apk.read("lib/" + file), file)
                if theirs != ids[file]:
                    raise SystemExit("%s is of another build: its %s has the id %s, the build folder's %s"
                                     % (sys.argv[1], file, theirs, ids[file]))

    version = json.loads(METADATA.read_text(encoding="utf-8"))["elements"][0]["versionName"]
    folder = KEPT / ("%s-%s" % (version, ids[FILES[0]][:12]))
    # The Java code can change while the libraries stay: its map goes by its own id, the one a Java crash names.
    with MAPPING.open(encoding="utf-8") as text:
        mapping = "mapping-%s.txt" % re.search(r"pg_map_id: (\w{12})", text.read(2000)).group(1)
    if folder.exists():
        if not (folder / mapping).exists():
            shutil.copy2(MAPPING, folder / mapping)
            print("the Java code's map added: %s" % (folder / mapping))
            return
        print("kept already: %s" % folder)
        return
    commit = git("rev-parse", "HEAD").decode().strip()
    status = git("status", "--porcelain").decode("utf-8", "replace")
    changes = git("diff", "--binary", "HEAD")

    # Under another name until all of it is there: a run broken off leaves nothing that looks kept.
    part = folder.with_name(folder.name + ".part")
    shutil.rmtree(part, ignore_errors=True)
    for file in FILES:
        (part / file).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(LIBRARIES / file, part / file)
    lines = ["version %s" % version] + ["%s  %s" % (ids[file], file) for file in FILES] + ["commit %s" % commit]
    (part / "build.txt").write_text("\n".join(lines) + "\n" + status, encoding="utf-8", newline="\n")
    (part / "changes.diff").write_bytes(changes)
    shutil.copy2(MAPPING, part / mapping)
    part.rename(folder)
    print("kept: %s" % folder)


if __name__ == "__main__":
    main()
