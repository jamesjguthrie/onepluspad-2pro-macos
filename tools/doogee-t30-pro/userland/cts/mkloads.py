#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""lists/loads1.txt, loads2.txt: mustpass cases (fixed strides) for metal28's compiler changes. loads1 = half floats used by 32-bit
arithmetic; loads2 = buffer loads that may be merged: robust buffer access, SSBO and UBO layouts, small real shaders."""
import glob, re
base = "VK-GL-CTS/external/vulkancts/mustpass/main/vk-default"; T = []
for f in sorted(glob.glob(base + "/*.txt") + glob.glob(base + "/*/*.txt")): T += [l.strip() for l in open(f) if l.startswith("dEQP-VK.")]
CI = "../panvk/mesa-main/src/panfrost/ci/"
sk = [re.compile(l.strip()) for f in ("panvk-skips.txt", "panfrost-g52-skips.txt") for l in open(CI + f) if l.strip().startswith("dEQP-VK")]
T = [t for t in T if not any(r.match(t) for r in sk)]; seen = set()
for name, groups in (("loads1", [(r"spirv_assembly\.instruction\.compute\.float16\.", 3), (r"spirv_assembly\.instruction\.graphics\.float16\.", 15), (r"spirv_assembly\.instruction\.compute\.float_controls\..*(fp16|16_to_32|input_args)", 20), (r"glsl\.builtin\.function\.pack_unpack\.", 1), (r"glsl\.builtin\.precision_fp16", 6), (r"spirv_assembly\.instruction\.compute\.16bit_storage\.", 4)]),
                     ("loads2", [(r"robustness\.buffer_access\.", 5), (r"robustness\.(vertex_access|pipeline_robustness)", 8), (r"pipeline\.monolithic\..*robustness", 20), (r"ssbo\.layout\.", 25), (r"\.ubo\.", 60), (r"binding_model\.shader_access\..*(uniform|storage)_buffer", 60), (r"graphicsfuzz\.", 6)])):
    out = []
    for p, n in groups:
        g = [t for t in T if re.search(p, t) and t not in seen]; pick = g[::n]; out += pick; seen.update(pick); print(f"{name} {p:62s} {len(g):6d} -> {len(pick):4d}")
    open(f"lists/{name}.txt", "w").write("\n".join(out) + "\n"); print(name, len(out))
