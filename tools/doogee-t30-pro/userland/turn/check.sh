#!/bin/bash
# SPDX-License-Identifier: MIT
# hk.sh bash turn/check.sh   the kernel's job (T30MaliTurn.h beside this file) as Mesa's decoder reads it, against PanVK's trace.txt
cd /panvk/turn; A=$(find /panvk/host-build-main/src -name "*.a" ! -name "*drm_shim*" ! -name "*shim*" | tr "\n" " ")
clang++ -O1 -w -std=c++17 -o /tmp/check check.cpp -Wl,--start-group $A -Wl,--end-group -lz -l:libzstd.so.1 -lexpat -lm -lpthread -ldl 2>&1 | grep -v "warning" | tail -5
/tmp/check > /tmp/own.txt 2>&1
norm() { sed -n '/^Job Header/,/^vertex\/tiler/p' "$1" | grep -v '^vertex/tiler' | sed -E 's/@[0-9a-f]+/@/g; s/\((ee|ef)[0-9a-f]+\)/()/; s/(Resources|Shader|Thread storage|FAU|Address|Binary): 0x[1-9a-f][0-9a-f]+/\1: */; s/^Shader 0x[0-9a-f]+ .*/Shader/; /^$/d; s/ +$//'; }
norm trace.txt > /tmp/a; norm /tmp/own.txt > /tmp/b; wc -l /tmp/a /tmp/b | head -2; diff /tmp/a /tmp/b && echo "SAME JOB"
