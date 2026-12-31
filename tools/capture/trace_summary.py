"""Summarize a D3D9 apitrace dump frame by frame (streamed; works on GB-sized traces).

Usage:
  apitrace dump --color=never <trace> | py -3 tools/capture/trace_summary.py [--frames a,b,c]
Prints: device creation parameters, render targets, texture creation histogram, per-frame draw/state counts
(min/median/max over all frames), and a detailed call histogram for the frames listed in --frames.
Frames are delimited by IDirect3DDevice9::Present / IDirect3DSwapChain9::Present.
"""
import re
import sys
import statistics
from collections import Counter

DRAW = re.compile(r"::(DrawPrimitive|DrawPrimitiveUP|DrawIndexedPrimitive|DrawIndexedPrimitiveUP)\(")
CALL = re.compile(r"^\d+ ([A-Za-z0-9_]+::[A-Za-z0-9_]+|[A-Za-z0-9_]+)\(")


def main():
    detail = set()
    if "--frames" in sys.argv:
        detail = {int(x) for x in sys.argv[sys.argv.index("--frames") + 1].split(",")}
    frames = []          # per frame: dict of counters
    cur = Counter()
    cur_detail = Counter()
    tex_create = Counter()
    rts = Counter()
    other = []
    shaders = 0
    for line in sys.stdin:
        m = CALL.match(line)
        if not m:
            continue
        name = m.group(1)
        if name.endswith("::Present"):
            frames.append(cur)
            if len(frames) - 1 in detail:
                print(f"\n== frame {len(frames) - 1} call histogram")
                for k, v in cur_detail.most_common(40):
                    print(f"  {v:6d} {k}")
            cur = Counter()
            cur_detail = Counter()
            continue
        if DRAW.search(line):
            cur["draws"] += 1
            pm = re.search(r"PrimitiveCount = (\d+)", line)
            if pm:
                cur["prims"] += int(pm.group(1))
        if name.endswith("::SetTexture"):
            cur["SetTexture"] += 1
        if name.endswith("::SetRenderState"):
            cur["SetRenderState"] += 1
        if name.endswith("::SetSamplerState"):
            cur["SetSamplerState"] += 1
        if name.endswith("::SetRenderTarget"):
            cur["SetRenderTarget"] += 1
        if name.endswith("::LockRect") or name.endswith("::UpdateSurface") or name.endswith("::UpdateTexture"):
            cur["uploads"] += 1
        if name.endswith("::StretchRect"):
            cur["StretchRect"] += 1
        if name.endswith("::Clear"):
            cur["Clear"] += 1
        if name.endswith("::CreatePixelShader") or name.endswith("::CreateVertexShader"):
            shaders += 1
        if len(frames) in detail:
            key = name
            if name.endswith("::SetRenderState") or name.endswith("::SetSamplerState"):
                st = re.search(r"State = (\w+), Value = (\w+)", line) or re.search(r"Type = (\w+), Value = (\w+)", line)
                if st:
                    key = f"{name} {st.group(1)}={st.group(2)}"
            cur_detail[key] += 1
        if name.endswith("::CreateTexture"):
            cur["texcreated"] += 1
            w =re.search(r"Width = (\d+), Height = (\d+)", line)
            f = re.search(r"Format = (\w+)", line)
            u = re.search(r"Usage = ([\w| ]+?), Format", line)
            tex_create[(f"{w.group(1)}x{w.group(2)}" if w else "?", f.group(1) if f else "?",
                        (u.group(1) if u else "?"))] += 1
        if name.endswith("::CreateRenderTarget") or name.endswith("::CreateDepthStencilSurface"):
            w = re.search(r"Width = (\d+), Height = (\d+), Format = (\w+), MultiSample = (\w+)", line)
            rts[(name.split("::")[1],) + (w.groups() if w else ("?",))] += 1
        if name in ("IDirect3D9::CreateDevice", "IDirect3DDevice9::Reset"):
            other.append(line.strip()[:600])
    frames.append(cur)
    print("== device creation / reset")
    for o in other:
        print(" ", o)
    print("== render targets / depth surfaces created")
    for k, v in rts.most_common():
        print(f"  {v:5d} {k}")
    print(f"== shaders created: {shaders}")
    print("== textures created (size, format, usage): top 25 of", sum(tex_create.values()))
    for k, v in tex_create.most_common(25):
        print(f"  {v:5d} {k}")
    print(f"== frames: {len(frames)}")
    keys = ["draws", "prims", "SetTexture", "SetRenderState", "SetSamplerState", "SetRenderTarget", "uploads",
            "StretchRect", "Clear"]
    for k in keys:
        vals = [f[k] for f in frames]
        if any(vals):
            print(f"  {k:16s} min {min(vals):6d}  median {statistics.median(vals):8.0f}  max {max(vals):6d}")
    print("== heaviest upload frames (frame: uploads, draws, textures created)")
    for i in sorted(range(len(frames)), key=lambda i: -frames[i]["uploads"])[:10]:
        f = frames[i]
        print(f"  {i:6d}: uploads {f['uploads']:6d}  draws {f['draws']:4d}  created {f['texcreated']:5d}")
    # coarse timeline: draws per frame in 20 buckets, to locate menu vs in-game frames
    n = len(frames)
    print("== timeline (frame range: median draws, median prims)")
    step = max(1, n // 20)
    for i in range(0, n, step):
        seg = frames[i:i + step]
        print(f"  {i:6d}-{i + len(seg) - 1:6d}: draws {statistics.median([f['draws'] for f in seg]):6.0f}"
              f"  prims {statistics.median([f['prims'] for f in seg]):7.0f}")


if __name__ == "__main__":
    main()
