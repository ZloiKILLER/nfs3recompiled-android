"""Check the THRASH renderer's GLSL on the PC before a build goes to the phone.

Pulls every shader string out of src/lib/thrashrenderer.cpp (its C string literals, with the
NFS_* macros of string literals put in), puts the GLES preamble before it, and has
glslangValidator compile it as OpenGL ES 3.0, as the renderer compiles it.  Exit 1 and the
compiler's messages on any error.

    python tools/check_shaders.py [--source thrashrenderer.cpp] [--validator path/to/glslangValidator]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, "..", "src", "lib", "thrashrenderer.cpp")
PREAMBLE = "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
VERTEX = {"g_vertexShader", "g_blitVertexShader"}
# Shaders compiled in variants (ThrashRenderer::program): every set of these defines is checked.
VARIANTS = {"g_vertexShader": ["NFS_FLAT", "NFS_HALF", "NFS_SURFACE"],
            "g_fragmentShader": ["NFS_KILL", "NFS_FOG", "NFS_GAMMA", "NFS_CHROMA", "NFS_CUT", "NFS_LIFT", "NFS_FLAT",
                                 "NFS_FADE", "NFS_HALF", "NFS_WHITE", "NFS_SURFACE"]}

LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')
TOKEN = re.compile(r'"(?:[^"\\]|\\.)*"|/\*.*?\*/|//[^\n]*|\bNFS_[A-Z0-9_]+\b|;', re.S)


def unescape(text):
    return bytes(text, "utf-8").decode("unicode_escape")


def strings_of(text, macros):
    """The string an initialiser makes: its literals and macros in order, up to its ';'."""
    out = []
    for token in TOKEN.finditer(text):
        t = token.group(0)
        if t == ";":
            break
        if t.startswith('"'):
            out.append(unescape(t[1:-1]))
        elif t.startswith("NFS_") and t in macros:
            out.append(macros[t])
    return "".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default=SOURCE)
    ap.add_argument("--validator", default=shutil.which("glslangValidator")
                    or r"C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe")
    args = ap.parse_args()
    text = open(args.source, encoding="utf-8").read()

    # The macros of string literals, in the order they are defined (one may use an earlier one).
    macros = {}
    for m in re.finditer(r"^#define (NFS_[A-Z0-9_]+)[ \t]*\\\n((?:.*\\\n)*.*\n)", text, re.M):
        body = m.group(2).replace("\\\n", "\n") + ";"
        macros[m.group(1)] = strings_of(body, macros)

    shaders = {}
    for m in re.finditer(r"static const char (g_\w+)\[\] =", text):
        name = m.group(1)
        if name == "g_preamble":
            continue
        shaders[name] = strings_of(text[m.end():], macros)

    failed = False
    with tempfile.TemporaryDirectory() as folder:
        for name, body in shaders.items():
            stage = "vert" if name in VERTEX else "frag"
            names = VARIANTS.get(name, [])
            for mask in range(1 << len(names)):
                defines = [d for i, d in enumerate(names) if mask >> i & 1]
                path = os.path.join(folder, "%s_%d.%s" % (name, mask, stage))
                with open(path, "w", encoding="utf-8") as f:
                    f.write(PREAMBLE + "".join("#define %s\n" % d for d in defines) + body)
                run = subprocess.run([args.validator, path], capture_output=True, text=True)
                verdict = "ok" if run.returncode == 0 else "FAILED"
                label = name + ("" if not names else " [" + " ".join(d[4:] for d in defines) + "]")
                print("%-40s %s" % (label, verdict))
                if run.returncode != 0:
                    failed = True
                    print(run.stdout.strip())
                    print(run.stderr.strip())
    if not shaders:
        print("no shaders found")
        return 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
