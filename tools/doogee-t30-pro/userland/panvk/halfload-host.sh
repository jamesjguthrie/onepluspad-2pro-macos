#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# on the build host, in ~/doogee-macos: bash panvk/halfload-host.sh   the test's own logic on a CPU Vulkan (this build machine only), and what
# the Mali compiler makes of its shaders with and without the two changes
cd ~/doogee-macos; L=/panvk/host-install-main/lib/x86_64-linux-gnu
docker run --rm --network none --user "$(id -u):$(id -g)" -v "$PWD:/w" -v "$PWD/panvk:/panvk" -v /snap/mesa-2604/current/mesa-2604:/lvp:ro -w /panvk panvk-host bash -c '
LD_LIBRARY_PATH=/w/build/ycbcr-host/lib:/lvp/usr/lib/x86_64-linux-gnu timeout 60 ./halfload.host /lvp/usr/lib/x86_64-linux-gnu/libvulkan_lvp.so shader2/hl-lvp.bin
for d in "" ,nomerge,nowiden; do
   HALFLOAD_COMPILE=1 LD_PRELOAD='$L'/libpanfrost_noop_drm_shim.so PAN_GPU_ID=9093 PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 MESA_SHADER_CACHE_DISABLE=true BIFROST_MESA_DEBUG=shaders$d timeout 60 ./halfload.host '$L'/libvulkan_panfrost.so > shader2/hl$d.txt 2>&1
done'
python3 - <<'P'
import re
for d in ('',',nomerge,nowiden'):
    t=open('panvk/shader2/hl%s.txt'%d).read()
    cur=None; out={}
    for l in t.splitlines():
        m=re.match(r'HALFLOAD\| \S+ +(half|storage|uniform) shader',l)
        # everything printed before the "shader" line belongs to it
        out.setdefault('acc',[]).append(l)
        if m:
            a=[x for x in out.pop('acc') if re.match(r'^ +[A-Z][A-Z0-9_]+\.?[a-z0-9_.]* @?r?\d*',x) and '=' not in x]
            print('%-18s %-8s conversions %d  loads %s'%(d or 'both on',m[1],sum('F16_TO_F32' in x for x in a),sorted({k:sum(k in x for x in a) for k in ('LD_PKA.i32','LD_PKA.i64','LD_PKA.i96','LD_PKA.i128')}.items())))
P
