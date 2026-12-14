#!/usr/bin/env bash
# Chay cppcheck + MISRA addon tren loi dieu khien (lib/irr_core).
set -eu
cd "$(dirname "$0")/../.."

# Van ban quy tac MISRA co ban quyen nen KHONG duoc dua vao repo.
if [ -f tools/misra/misra_rules.txt ]; then
  printf '{"script":"misra.py","args":["--rule-texts=tools/misra/misra_rules.txt"]}\n' > build_misra.json
else
  printf '{"script":"misra.py","args":[]}\n' > build_misra.json
fi

cppcheck --std=c99 --enable=warning,style,portability --inline-suppr \
  --suppressions-list=tools/misra/suppressions.txt \
  --addon=build_misra.json --error-exitcode=1 \
  -I lib/irr_core/include lib/irr_core/src
