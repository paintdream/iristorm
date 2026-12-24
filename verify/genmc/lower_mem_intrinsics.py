#!/usr/bin/env python3
"""
Lower fixed-size 8-byte-aligned llvm.memset / llvm.memcpy intrinsics into plain
i64 loads/stores, and strengthen `cmpxchg weak` to `cmpxchg`, so GenMC v0.20
(LLVM 19 opaque pointers) can verify unmodified C++17/20 headers cleanly.
"""
import re
import sys

MEMSET_RE = re.compile(
    r'^(\s*)(?:tail\s+)?call\s+void\s+@llvm\.memset\.p0\.i64\('
    r'ptr\s+(?:[a-z0-9_()\s]+?\s+)?(%[^\s,]+|@[^\s,]+),\s*'
    r'i8\s+0,\s*i64\s+(\d+),\s*i1\s+false\)(?:,\s*!.*)?\s*$'
)

MEMCPY_RE = re.compile(
    r'^(\s*)(?:tail\s+)?call\s+void\s+@llvm\.memcpy\.p0\.p0\.i64\('
    r'ptr\s+(?:[a-z0-9_()\s]+?\s+)?(%[^\s,]+|@[^\s,]+),\s*'
    r'ptr\s+(?:[a-z0-9_()\s]+?\s+)?(%[^\s,]+|@[^\s,]+),\s*'
    r'i64\s+(\d+),\s*i1\s+false\)(?:,\s*!.*)?\s*$'
)

def transform(text: str) -> str:
    out = []
    uid = 0
    for line in text.splitlines():
        line = line.replace("cmpxchg weak ", "cmpxchg ")
        m = MEMSET_RE.match(line)
        if m:
            indent, dst, length = m.group(1), m.group(2), int(m.group(3))
            if length % 8 == 0 and length <= 256:
                for off in range(0, length, 8):
                    if off == 0:
                        out.append(f"{indent}store i64 0, ptr {dst}, align 8")
                    else:
                        uid += 1
                        p = f"%__iris_ms_p{uid}"
                        out.append(f"{indent}{p} = getelementptr inbounds i8, ptr {dst}, i64 {off}")
                        out.append(f"{indent}store i64 0, ptr {p}, align 8")
                continue
        m = MEMCPY_RE.match(line)
        if m:
            indent, dst, src, length = m.group(1), m.group(2), m.group(3), int(m.group(4))
            if length % 8 == 0 and length <= 256:
                for off in range(0, length, 8):
                    uid += 1
                    v = f"%__iris_mc_v{uid}"
                    if off == 0:
                        out.append(f"{indent}{v} = load i64, ptr {src}, align 8")
                        out.append(f"{indent}store i64 {v}, ptr {dst}, align 8")
                    else:
                        ps = f"%__iris_mc_s{uid}"
                        pd = f"%__iris_mc_d{uid}"
                        out.append(f"{indent}{ps} = getelementptr inbounds i8, ptr {src}, i64 {off}")
                        out.append(f"{indent}{v} = load i64, ptr {ps}, align 8")
                        out.append(f"{indent}{pd} = getelementptr inbounds i8, ptr {dst}, i64 {off}")
                        out.append(f"{indent}store i64 {v}, ptr {pd}, align 8")
                continue
        out.append(line)
    return "\n".join(out) + "\n"

if __name__ == "__main__":
    src_path, dst_path = sys.argv[1], sys.argv[2]
    with open(src_path, "r", encoding="utf-8") as f:
        data = f.read()
    with open(dst_path, "w", encoding="utf-8") as f:
        f.write(transform(data))
