#!/usr/bin/env bash
# Rebuilds the direct resolve SPIR-V headers that rexglue-sdk-0.13.1-perf.patch adds under
# src/gpu/xenos/shaders/vulkan_spirv/. Needs glslangValidator, spirv-opt, python3 and Xenia's
# shader sources (src/xenia/gpu/shaders and src/xenia/ui/shaders, BSD license).
#
# Usage: build_direct_resolve.sh <xenia/src/xenia> <rexglue-sdk>
set -euo pipefail
xenia="$(cd "$1" && pwd)"; sdk="$(cd "$2" && pwd)"; here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cp "$xenia"/gpu/shaders/*.xesli "$work/"
cp "$here/resolve_direct_fast_32bpp.cs.xesl" "$work/"
# The split variant needs one more push constant after the stock resolve copy constants.
python3 - "$work/resolve.xesli" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
anchor = "push_const_end_xe"
add = ("  #ifdef XE_RESOLVE_DIRECT_SPLIT\n"
       "    uint xe_resolve_direct_split_row;\n"
       "  #endif\n")
assert s.count(anchor) == 1
open(p, "w").write(s.replace(anchor, add + anchor))
PY
build() {  # <defines> <array name> <header>
  { echo '#version 460'
    echo '#extension GL_EXT_control_flow_attributes : require'
    echo '#extension GL_EXT_samplerless_texture_functions : require'
    echo '#extension GL_GOOGLE_include_directive : require'
    for d in $1; do echo "#define ${d/=/ }"; done
    echo '#include "resolve_direct_fast_32bpp.cs.xesl"'; } |
    glslangValidator --stdin -DSHADING_LANGUAGE_GLSL_XE=1 -S comp -V \
      -I"$work" -I"$xenia/ui/shaders" -o "$work/out.spv" >/dev/null
  spirv-opt -O "$work/out.spv" -o "$work/opt.spv"
  python3 - "$work/opt.spv" "$2" "$sdk/src/gpu/xenos/shaders/vulkan_spirv/$3" "$1" <<'PY'
import struct, sys
spv, name, out, defs = sys.argv[1:]
d = open(spv, "rb").read(); w = struct.unpack(f"<{len(d)//4}I", d)
rows = ["    " + ", ".join(f"0x{x:08X}" for x in w[i:i+8]) + "," for i in range(0, len(w), 8)]
open(out, "w").write(
    "// Castle Coop: direct resolve copy (reads the host render target image\n"
    "// instead of the EDRAM buffer). Source: resolve_direct_fast_32bpp.cs.xesl\n"
    f"// ({defs}), built with glslangValidator + spirv-opt -O.\n\n"
    "#include <rex/types.h>\n\n"
    f"const u32 {name}[] = {{\n" + "\n".join(rows) + "\n};\n")
PY
}
build "XE_DIRECT_4XMSAA=0" kResolveDirectFast32BPP1xMSAACS resolve_direct_fast_32bpp_1xmsaa_cs.h
build "XE_DIRECT_4XMSAA=1" kResolveDirectFast32BPP4xMSAACS resolve_direct_fast_32bpp_4xmsaa_cs.h
build "XE_DIRECT_4XMSAA=0 XE_DIRECT_SRC_4X=1" kResolveDirectFast32BPP1xMSAASrc4xCS \
  resolve_direct_fast_32bpp_1xmsaa_src4x_cs.h
build "XE_DIRECT_4XMSAA=0 XE_DIRECT_SRC_4X=1 XE_DIRECT_SPLIT=1" \
  kResolveDirectFast32BPP1xMSAASrc4xSplitCS resolve_direct_fast_32bpp_1xmsaa_src4x_split_cs.h
echo "headers written to $sdk/src/gpu/xenos/shaders/vulkan_spirv"
