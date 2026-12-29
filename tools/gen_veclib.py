#!/usr/bin/env python3
"""Generate src/bridge/veclib_generated.h from the vDSP, vForce and CBLAS headers of the 10.6 SDK.

  gen_veclib.py [--sdk PATH] [--output FILE]

The SDK defaults to the S32_SDK_10_6 environment variable. accelerate.c holds what converts the arguments and the
functions that need more than that."""

import argparse
import os
import re

FOLDER = "System/Library/Frameworks/vecLib.framework/Versions/A/Headers"
HEADERS = ["vDSP.h", "vForce.h", "cblas.h"]
BY_HAND = {"vDSP_create_fftsetup", "vDSP_create_fftsetupD", "vDSP_destroy_fftsetup", "vDSP_destroy_fftsetupD",
           "vDSP_vgathra", "vDSP_vgathraD", "vvfabf", "cblas_errprn"}
SPLIT = {"DSPSplitComplex*": "split", "DSPDoubleSplitComplex*": "split_double"}


def read(path):
    text = open(path, encoding="latin-1").read()
    return re.sub(r"//.*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def prototypes(text):
    text = re.sub(r"(?m)^\s*#(.*\\\n)*.*$", "", text)
    found = {}
    for m in re.finditer(r"(\w[\w \n]*?[\s\*]+)((?:vDSP|cblas|catlas)_\w+|vv\w+)\s*\(([^()]*)\)[^;{]*;", text):
        result = " ".join(m.group(1).split()).replace("extern ", "")
        found[m.group(2)] = (result, [" ".join(p.split()) for p in m.group(3).split(",")])
    return found


def kind_of(parameter):
    m = re.match(r"((?:const )?(?:enum |unsigned )?\w+)( ?\*)?( ?\w+)?(\[\w*\])?$", parameter)
    if not m:
        raise SystemExit("what is %s?" % parameter)
    base = re.sub(r"^const |^enum ", "", re.sub(r"^const ", "", m.group(1)))
    return base + ("*" if m.group(2) or m.group(4) else "")


def bridge(name, result, parameters):
    before, after, passed, word = [], [], [], 0
    for k, parameter in enumerate(parameters):
        kind, at = kind_of(parameter), "A(c, %d)" % word
        word += 1
        if kind in ("FFTSetup", "FFTSetupD"):
            before.append("%s p%d = handle_host(%s);" % (kind, k, at))
            before.append("if (!p%d) return;" % k)
            passed.append("p%d" % k)
        elif kind in SPLIT:
            before.append("%s p%d = %s(%s);" % (kind[:-1], k, SPLIT[kind], at))
            passed.append("&p%d" % k)
        elif kind == "vDSP_Length*":
            before.append("vDSP_Length p%d = gr32(%s);" % (k, at))
            after.append("gw32(%s, (uint32_t)p%d);" % (at, k))
            passed.append("&p%d" % k)
        elif kind.endswith("*"):
            passed.append("gp(%s)" % at)
        elif kind == "vDSP_Stride":
            passed.append("stride(%s)" % at)
        elif kind == "float":
            passed.append("AF(c, %d)" % (word - 1))
        elif kind == "double":
            passed.append("AD(c, %d)" % (word - 1))
            word += 1
        elif kind in ("vDSP_Length", "unsigned int"):
            passed.append(at)
        elif kind in ("int", "FFTDirection", "FFTRadix") or kind.startswith("CBLAS_"):
            passed.append("(int)%s" % at)
        else:
            raise SystemExit("%s: what is %s?" % (name, kind))
    call = "%s(%s)" % (name, ", ".join(passed))
    if result in ("float", "double"):
        call = "RD(c, %s)" % call
    elif result != "void":
        call = "R32(c, (uint32_t)%s)" % call
    return "BRIDGE(v_%s) { %s }" % (name, " ".join(before + [call + ";"] + after))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--sdk", default=os.environ.get("S32_SDK_10_6"))
    p.add_argument("--output", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "bridge", "veclib_generated.h"))
    a = p.parse_args()
    if not a.sdk:
        p.error("give --sdk or set S32_SDK_10_6")
    folder = os.path.join(a.sdk, FOLDER)
    found = {}
    for header in HEADERS:
        found.update(prototypes(read(os.path.join(folder, header))))
    older = dict(re.findall(r"(?m)^\s*#define\s+(\w+)\s+(\w+)\s*$", read(os.path.join(folder, "vDSP_translate.h"))))
    names = sorted(n for n in found if n not in BY_HAND)
    with open(a.output, "w") as f:
        f.write("/* made by tools/gen_veclib.py */\n")
        for name in names:
            f.write(bridge(name, *found[name]) + "\n")
        f.write("\nstatic const struct bridge_def generated[] = {\n")
        for name in names:
            f.write('    BFN("_%s", v_%s),\n' % (name, name))
            if name in older:
                f.write('    BFN("_%s", v_%s),\n' % (older[name], name))
        f.write("};\n")


main()
