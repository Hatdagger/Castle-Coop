#!/usr/bin/env bash
# The Windows SDK headers are spelled in mixed case, and the sources include some of them with a
# different case than xwin writes (ObjBase.h, SDKDDKVer.h). On a case-sensitive file system, add
# a symlink for each such spelling.
set -euo pipefail
X="${1:?usage: $0 <xwin dir>}"
for name in ObjBase.h SDKDDKVer.h; do
  lower=$(echo "$name" | tr 'A-Z' 'a-z')
  for d in "$X/sdk/include/um" "$X/sdk/include/shared" "$X/sdk/include/ucrt"; do
    if [[ -f "$d/$lower" && ! -e "$d/$name" ]]; then ln -s "$lower" "$d/$name"; fi
  done
done
