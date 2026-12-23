#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""CTS case lists for the T30 (Mali-G57, PanVK v9) from the mustpass (vk-default): tier 1 = the version and feature checks,
whole; tier 2 = every Nth test of the groups behind Vulkan 1.1/1.2/1.3 core features and of the draw paths (deqp-runner style
fraction: a fixed stride, so the same tests each time). Writes lists/t1.txt and lists/t2.txt."""
import glob, os, re
base = "VK-GL-CTS/external/vulkancts/mustpass/main/vk-default"
tests = []
for f in sorted(glob.glob(base + "/*.txt") + glob.glob(base + "/*/*.txt")):
    tests += [l.strip() for l in open(f) if l.startswith("dEQP-VK.")]
T1 = [r"^dEQP-VK\.api\.info\.", r"^dEQP-VK\.api\.version_check\.", r"^dEQP-VK\.api\.device_init\.", r"^dEQP-VK\.api\.smoke\.", r"^dEQP-VK\.info\."]
T2 = [  # (pattern, stride)
    (r"^dEQP-VK\.imageless_framebuffer\.", 1), (r"^dEQP-VK\.synchronization2?\.timeline_semaphore\.", 20),
    (r"^dEQP-VK\.synchronization2\.basic\.", 1), (r"^dEQP-VK\.synchronization\.basic\.", 1), (r"dynamic_rendering", 50),
    (r"^dEQP-VK\.memory_model\.", 50), (r"^dEQP-VK\.subgroups\.(basic|size_control|ballot_broadcast|builtin_var)\.", 10),
    (r"demote", 1), (r"terminate_invocation", 1), (r"zero_initialize_workgroup_memory", 10), (r"inline_uniform", 1),
    (r"private_data", 1), (r"dot_product", 1), (r"image_robustness", 50), (r"host_query_reset|reset_query", 50),
    (r"^dEQP-VK\.binding_model\.buffer_device_address\.", 20), (r"creation_cache_control", 1),
    (r"separate_depth_stencil|separate_layouts", 200), (r"^dEQP-VK\.multiview\.", 5), (r"^dEQP-VK\.draw\.", 10),
    (r"^dEQP-VK\.rasterization\.", 20), (r"^dEQP-VK\.ubo\.", 50), (r"^dEQP-VK\.compute\.", 50),
    (r"^dEQP-VK\.api\.(buffer|image|object_management|command_buffers|copy_and_blit\.core)\.", 80),
    (r"^dEQP-VK\.pipeline\.monolithic\.(vertex_input|input_assembly|depth|stencil|blend|multisample)\.", 30),
]
# what Mesa CI skips for PanVK (slow, or known to hang the GPU): regular expressions, one a line
CI = "../panvk/mesa-main/src/panfrost/ci/"
skips = [re.compile(l.strip()) for f in ("panvk-skips.txt", "panfrost-g52-skips.txt") for l in open(CI + f)
         if l.strip().startswith("dEQP-VK")]
tests = [t for t in tests if not any(r.match(t) for r in skips)]
print(f"after Mesa CI skips ({len(skips)} patterns): {len(tests)}")
os.makedirs("lists", exist_ok=True)
t1 = [t for t in tests if any(re.search(p, t) for p in T1)]
seen = set(t1); t2 = []
for p, n in T2:
    g = [t for t in tests if re.search(p, t) and t not in seen]
    pick = g[::n]; t2 += pick; seen.update(pick)
    print(f"{p:80s} {len(g):6d} -> {len(pick):5d}")
open("lists/t1.txt", "w").write("\n".join(t1) + "\n"); open("lists/t2.txt", "w").write("\n".join(t2) + "\n")
print(f"tier 1: {len(t1)}, tier 2: {len(t2)}")
