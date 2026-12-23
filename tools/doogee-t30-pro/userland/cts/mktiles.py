#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""lists/tiles1.txt, tiles2.txt: mustpass cases on what a render pass loads, clears and stores (fixed strides), for driver changes to tile loads.
tiles1 = load/store ops, suspended passes, clears and unused attachments; tiles2 = the other formats, subpasses and partial clears."""
import glob, re
base = "VK-GL-CTS/external/vulkancts/mustpass/main/vk-default"; T = []
for f in sorted(glob.glob(base + "/*.txt") + glob.glob(base + "/*/*.txt")): T += [l.strip() for l in open(f) if l.startswith("dEQP-VK.")]
CI = "../panvk/mesa-main/src/panfrost/ci/"
sk = [re.compile(l.strip()) for f in ("panvk-skips.txt", "panfrost-g52-skips.txt") for l in open(CI + f) if l.strip().startswith("dEQP-VK")]
T = [t for t in T if not any(r.match(t) for r in sk)]; seen = set()
for name, groups in (("tiles1", [(r"load_store_op_none", 4), (r"dynamic_rendering\..*(suspend|resum)", 6), (r"renderpasses\..*unused_(clear_)?attachment", 60), (r"renderpasses\..*attachment\.\d+\.", 8), (r"renderpasses\..*(partial_binary|random)", 40)]),
                     ("tiles2", [(r"renderpasses\..*suballocation\.(formats|simple|subpass_dependencies)", 90), (r"renderpasses\..*depth_stencil", 60), (r"api\.image_clearing\..*(clear_color_attachment|partial_clear)", 60), (r"renderpasses\..*multisample", 90), (r"fragment_operations\.(scissor|early_fragment)", 20)])):
    out = []
    for p, n in groups:
        g = [t for t in T if re.search(p, t) and t not in seen]; pick = g[::n]; out += pick; seen.update(pick); print(f"{name} {p:62s} {len(g):6d} -> {len(pick):4d}")
    open(f"lists/{name}.txt", "w").write("\n".join(out) + "\n"); print(name, len(out))
