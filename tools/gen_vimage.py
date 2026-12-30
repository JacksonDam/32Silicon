#!/usr/bin/env python3
"""Generate src/bridge/vimage_generated.h from the vImage headers of the 10.6 SDK.

  gen_vimage.py [--sdk PATH] [--output FILE]

The SDK defaults to the S32_SDK_10_6 environment variable. vImage_Buffer, histogram counts and lists of pointers have
32-bit members in a program; vimage.c holds what converts them and the functions that take callbacks."""

import argparse
import os
import re

HEADERS = ["Alpha.h", "BasicImageTypes.h", "Conversion.h", "Convolution.h", "Geometry.h", "Histogram.h", "Morphology.h",
           "Transform.h"]
FOLDER = "System/Library/Frameworks/Accelerate.framework/Versions/A/Frameworks/vImage.framework/Versions/A/Headers"
BY_HAND = {"vImageGetResamplingFilterSize", "vImageNewResamplingFilterForFunctionUsingBuffer"}
WORDS = {"vImage_Flags", "vImagePixelCount", "uint32_t", "unsigned int", "Pixel_8", "size_t", "uint8_t", "int32_t", "int"}


def prototypes(folder):
    text = "".join(open(os.path.join(folder, h), encoding="latin-1").read() for h in HEADERS)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*", "", text)
    text = re.sub(r"(?m)^\s*#.*$", "", text)
    found = {}
    for m in re.finditer(r"(\w[\w ]*?[\s\*]+)(vImage\w+)\s*\(((?:[^()]|\([^()]*\))*)\)[^;{]*;", text):
        result = " ".join(m.group(1).split()).replace("extern ", "")
        found.setdefault(m.group(2), (result, [" ".join(a.split()) for a in re.split(r",(?![^()]*\))", m.group(3))]))
    return found


def bridge(name, result, parameters):
    before, after, passed, word = [], [], [], 0
    split = [re.match(r"(.*?)(\w+)((?:\[[^\]]*\])*)$", p).groups() for p in parameters]
    index = {n: k for k, (_, n, _) in enumerate(split)}

    def count(k, n):
        if "histogram" in n:
            return "A(c, %d)" % index["histogram_entries"] if "histogram_entries" in index else "256"
        if n.lower().endswith("coefficients"):
            return "1u << (A(c, %d) & 15)" % index["log2segments"]
        if n in ("srcs", "dests"):
            return "A(c, %d)" % index["src_planes" if n == "srcs" else "dest_planes"]
        if n == "kernels":
            return "4"
        return "A(c, %d)" % index["channelCount"]

    for k, (kind, n, dimensions) in enumerate(split):
        kind = kind.strip()
        at = "A(c, %d)" % word
        word += 1
        if kind.replace(" ", "") == "constvImage_Buffer*" and dimensions:
            before.append("const vImage_Buffer **p%d = buffers_in(%s, %s);" % (k, at, count(k, n)))
            after.append("free(p%d);" % k)
            passed.append("p%d" % k)
        elif kind.replace(" ", "") == "constvImage_Buffer*":
            before.append("vImage_Buffer p%d;" % k)
            passed.append("buffer_in(%s, &p%d)" % (at, k))
        elif "vImagePixelCount *" in kind:
            planes = 4 if dimensions else 1
            before.append("struct counts p%d;" % k)
            before.append("counts_in(&p%d, %s, %d, %s, %d);" % (k, at, planes, count(k, n), "const" in kind))
            after.append("counts_out(&p%d);" % k)
            passed.append("(void *)p%d.%s" % (k, "planes" if dimensions else "planes[0]"))
        elif kind.endswith("**") or (kind.endswith("*") and dimensions):
            before.append("void **p%d = pointers_in(%s, %s);" % (k, at, count(k, n)))
            after.append("free(p%d);" % k)
            passed.append("(void *)p%d" % k)
        elif kind.endswith("*") or dimensions or kind.replace("const ", "") in ("Pixel_8888", "Pixel_FFFF"):
            passed.append("gp(%s)" % at)
        elif kind.replace("const ", "") in ("ResamplingFilter", "GammaFunction"):
            passed.append("made_in(%s)" % at)
        elif kind in ("float", "Pixel_F"):
            passed.append("AF(c, %d)" % (word - 1))
        elif kind == "double":
            passed.append("AD(c, %d)" % (word - 1))
            word += 1
        elif kind == "bool":
            passed.append("%s != 0" % at)
        elif kind in WORDS:
            passed.append("(%s)%s" % (kind, at))
        else:
            raise SystemExit("%s: what is %s?" % (name, kind))
    call = "%s(%s)" % (name, ", ".join(passed))
    if result == "void":
        body = before + ["handle_detach(A(c, 0));", call + ";", "handle_drop(A(c, 0));"] + after
    elif result in ("ResamplingFilter", "GammaFunction"):
        body = before + ["R32(c, made_out(%s));" % call] + after
    else:
        body = before + ["R32(c, (uint32_t)%s);" % call] + after
    return "BRIDGE(v_%s) { %s }" % (name, " ".join(body))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--sdk", default=os.environ.get("S32_SDK_10_6"))
    p.add_argument("--output", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "bridge", "vimage_generated.h"))
    a = p.parse_args()
    if not a.sdk:
        p.error("give --sdk or set S32_SDK_10_6")
    found = {n: v for n, v in prototypes(os.path.join(a.sdk, FOLDER)).items() if n not in BY_HAND}
    with open(a.output, "w") as f:
        f.write("/* made by tools/gen_vimage.py */\n")
        for name in sorted(found):
            f.write(bridge(name, *found[name]) + "\n")
        f.write("\nstatic const struct bridge_def generated[] = {\n")
        for name in sorted(found):
            f.write('    BFN("_%s", v_%s),\n' % (name, name))
        f.write("};\n")


main()
