# SPDX-License-Identifier: BSD-2-Clause-Patent
export LD_PRELOAD=$(ls /panvk/host-build-main/src/panfrost/drm-shim/libpanfrost_noop_drm_shim.so) PAN_GPU_ID=9093 PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 MESA_SHADER_CACHE_DISABLE=true
