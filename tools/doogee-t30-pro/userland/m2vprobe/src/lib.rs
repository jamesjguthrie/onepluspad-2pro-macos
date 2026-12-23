// SPDX-License-Identifier: BSD-2-Clause-Patent
//! t30-m2v-probe: the Metal-to-Vulkan translator's own device checks against one Vulkan driver.
//!
//! The translator is metal2vulkan at upstream's pin with upstream's patches (userland/metal/patches), the code behind
//! upstream's Metal device. One `M2V|` line per fact:
//! 1. the driver as Vulkan reports it (version, name, extensions);
//! 2. the translator's description of it (`DeviceDescription::query`) at the instance version the runtime uses, and what the
//!    core features of Vulkan 1.2, 1.3 and 1.4 would add;
//! 3. the compile layer's verdict (`metal2vulkan::device::Device::new`) and the Metal answers it derives;
//! 4. the runtime's device (`Device::system_default_with`, as `MTLCreateSystemDefaultDevice`), every Metal GPU family with
//!    the rows that keep it from being claimed, and one blit fill submitted, waited for and checked.
//!
//! The driver is opened as a loader: a library exporting `vkGetInstanceProcAddr` (vkentry.c stands in for one in front of
//! PanVK, which exports only `vk_icdGetInstanceProcAddr`).

use std::collections::BTreeSet;
use std::ffi::{c_char, c_int, CStr, CString};
use std::path::PathBuf;

use ash::vk;
use metal2vulkan::device::{ApiVersion, DeviceDescription, DevicePolicy, VkFeature};
use metal2vulkan_runtime::{Device, DeviceOptions, GpuFamily, ResourceOptions};

macro_rules! out {
    ($($t:tt)*) => {{
        use std::io::Write;
        let line = format!($($t)*);
        let mut o = std::io::stdout().lock();
        for part in line.lines() {
            let _ = writeln!(o, "M2V| {part}");
        }
        let _ = o.flush();
    }};
}

fn version_text(v: u32) -> String {
    format!("{}.{}.{}", vk::api_version_major(v), vk::api_version_minor(v), vk::api_version_patch(v))
}

fn instance_version() -> ApiVersion {
    match std::env::var("T30_M2V_INSTANCE").as_deref() {
        Ok("1.3") => ApiVersion::V1_3,
        _ => ApiVersion::V1_2,
    }
}

fn packed(v: ApiVersion) -> u32 {
    vk::make_api_version(0, v.major, v.minor, 0)
}

/// The features a Vulkan version makes unconditionally required, as the translator's own (crate-private)
/// `device::description::required_features` lists them (metal2vulkan 46e7cc96, from vk.xml).
fn required_features(version: ApiVersion) -> impl Iterator<Item = VkFeature> {
    use VkFeature as F;
    const V1_0: &[VkFeature] = &[F::RobustBufferAccess];
    const V1_1: &[VkFeature] = &[F::Multiview];
    const V1_2: &[VkFeature] = &[F::UniformBufferStandardLayout, F::ShaderSubgroupExtendedTypes];
    const V1_3: &[VkFeature] = &[
        F::ShaderTerminateInvocation, F::ShaderDemoteToHelperInvocation, F::Synchronization2,
        F::ShaderZeroInitializeWorkgroupMemory, F::RobustImageAccess, F::SubgroupSizeControl, F::ComputeFullSubgroups,
        F::Maintenance4, F::VulkanMemoryModel, F::VulkanMemoryModelDeviceScope, F::BufferDeviceAddress,
    ];
    const V1_4: &[VkFeature] = &[
        F::ImageCubeArray, F::IndependentBlend, F::SampleRateShading, F::DrawIndirectFirstInstance, F::DepthClamp,
        F::DepthBiasClamp, F::SamplerAnisotropy, F::FragmentStoresAndAtomics, F::ShaderStorageImageExtendedFormats,
        F::ShaderImageGatherExtended, F::ShaderInt16, F::StorageBuffer16BitAccess, F::SamplerMirrorClampToEdge,
        F::ScalarBlockLayout, F::ShaderInt8, F::StorageBuffer8BitAccess, F::VertexAttributeInstanceRateDivisor,
        F::DynamicRenderingLocalRead, F::Maintenance5, F::FullDrawIndexUint32,
    ];
    [(0u32, V1_0), (1, V1_1), (2, V1_2), (3, V1_3), (4, V1_4)]
        .into_iter()
        .filter(move |&(minor, _)| version >= ApiVersion { major: 1, minor })
        .flat_map(|(_, features)| features.iter().copied())
}

/// Steps 1 to 3, on ash directly: what the translator reads before the runtime makes anything.
fn describe(loader: &str, api: ApiVersion) -> Result<(), String> {
    // SAFETY: opening a Vulkan library runs its initialisers only.
    let entry = unsafe { ash::Entry::load_from(loader) }.map_err(|e| format!("cannot open {loader}: {e}"))?;
    // SAFETY: a global command with no instance.
    let loader_version = unsafe { entry.try_enumerate_instance_version() }.ok().flatten().unwrap_or(vk::API_VERSION_1_0);
    out!("instance: loader reports Vulkan {}, asking for {}.{}", version_text(loader_version), api.major, api.minor);
    let name = CString::new("t30-m2v-probe").unwrap();
    let app = vk::ApplicationInfo::default().application_name(&name).api_version(packed(api));
    let info = vk::InstanceCreateInfo::default().application_info(&app);
    // SAFETY: valid create info.
    let instance = unsafe { entry.create_instance(&info, None) }.map_err(|e| format!("vkCreateInstance: {e}"))?;
    // SAFETY: the instance is live.
    let physical = unsafe { instance.enumerate_physical_devices() }.map_err(|e| format!("vkEnumeratePhysicalDevices: {e}"))?;
    out!("physical devices: {}", physical.len());
    let policy = DevicePolicy::default();
    for (i, &pd) in physical.iter().enumerate() {
        // SAFETY: enumerated from the instance.
        let props = unsafe { instance.get_physical_device_properties(pd) };
        let device_name = props.device_name_as_c_str().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
        out!(
            "device {i}: {device_name}, Vulkan {}, driver 0x{:x}, vendor 0x{:04x} device 0x{:x}, type {}",
            version_text(props.api_version),
            props.driver_version,
            props.vendor_id,
            props.device_id,
            props.device_type.as_raw()
        );
        // SAFETY: as above.
        let listed = unsafe { instance.enumerate_device_extension_properties(pd) }.unwrap_or_default();
        let mut names: Vec<String> = listed
            .iter()
            .filter_map(|e| e.extension_name_as_c_str().ok())
            .map(|s| s.to_string_lossy().into_owned())
            .collect();
        names.sort();
        out!("device {i}: {} extensions: {}", names.len(), names.join(" "));
        // SAFETY: as above; `api` is what the instance was made with.
        let desc = match unsafe { DeviceDescription::query(&instance, pd, api) } {
            Ok(d) => d,
            Err(e) => {
                out!("VERDICT description: REFUSED: {e}");
                out!("  detail: {e:?}");
                continue;
            }
        };
        out!("VERDICT description: read (Vulkan {}.{})", desc.api_version.major, desc.api_version.minor);
        out!("description features ({}): {:?}", desc.features.len(), desc.features);
        out!("description extensions ({}): {:?}", desc.extensions.len(), desc.extensions);
        out!("description limits: {:?}", desc.limits);
        out!("description subgroup: {:?}", desc.subgroup);
        out!("description float controls: {:?}", desc.float_controls);
        out!("description allocation: {:?}", desc.allocation);
        for (label, version) in [("1.2", ApiVersion::V1_2), ("1.3", ApiVersion::V1_3), ("1.4", ApiVersion { major: 1, minor: 4 })] {
            let missing: BTreeSet<VkFeature> = required_features(version).filter(|f| !desc.features.contains(f)).collect();
            out!("core features of Vulkan {label} the description lacks ({}): {:?}", missing.len(), missing);
        }
        let recommended = desc.recommended_enables(&policy);
        out!("recommended enables: {} features, {} extensions", recommended.features.len(), recommended.extensions.len());
        let enabled = match desc.clone().with_enabled(&recommended) {
            Ok(d) => d,
            Err(e) => {
                out!("VERDICT compile layer: REFUSED at with_enabled: {e}");
                continue;
            }
        };
        match metal2vulkan::device::Device::new(enabled, policy.clone()) {
            Ok(dev) => {
                out!("VERDICT compile layer: ACCEPTED");
                let profile = dev.profile();
                out!("metal properties: {:#?}", dev.metal_properties());
                out!("profile containment: {:?}", profile.containment());
                out!("profile subgroups: {:?}", profile.subgroups());
                out!("profile workarounds: {:?}", profile.workarounds());
                out!("profile emulates mesh shading: {}", profile.emulates_mesh_shading());
                out!("profile needs for interpolation functions: {:?}", profile.interpolation_function_needs());
                out!("profile needs for addressed buffers: {:?}", profile.addressed_needs());
                out!("profile function storage: {:?}", profile.function_storage());
                out!("allocation: {:?}", dev.allocation());
            }
            Err(e) => {
                out!("VERDICT compile layer: REFUSED: {e}");
                out!("  detail: {e:?}");
            }
        }
    }
    // SAFETY: nothing made from it lives.
    unsafe { instance.destroy_instance(None) };
    Ok(())
}

/// Step 4: the runtime's own device, its GPU families and one submission.
fn runtime(loader: &str, api: ApiVersion) -> bool {
    let mut options = DeviceOptions::default();
    options.loader = Some(PathBuf::from(loader));
    if api != ApiVersion::V1_2 {
        options.instance_api_version = Some(api);
    }
    let device = match Device::system_default_with(&options) {
        Ok(d) => d,
        Err(e) => {
            out!("VERDICT runtime device: REFUSED: {e}");
            out!("  detail: {e:?}");
            return false;
        }
    };
    out!("VERDICT runtime device: MADE: {} (registry id 0x{:x})", device.name(), device.registry_id());
    out!("runtime properties: {:#?}", device.properties());
    let mut claimed = Vec::new();
    for family in GpuFamily::ALL {
        let supported = device.supports_family(family.raw());
        let blockers = device.family_blockers(family);
        out!(
            "FAMILY {:?}: {} ({} blocking rows)",
            family,
            if supported { "SUPPORTED" } else { "not supported" },
            blockers.len()
        );
        for b in &blockers {
            out!("  blocks {family:?}: {:?} -> {:?}", b.row, b.state);
        }
        if supported {
            claimed.push(format!("{family:?}"));
        }
    }
    out!("FAMILIES claimed: {}", if claimed.is_empty() { "none".to_string() } else { claimed.join(", ") });
    submit_check(&device)
}

fn submit_check(device: &Device) -> bool {
    let run = || -> Result<bool, String> {
        let queue = device.new_command_queue().map_err(|e| format!("new_command_queue: {e}"))?;
        let buffer = device.new_buffer(4096, ResourceOptions::shared()).map_err(|e| format!("new_buffer: {e}"))?;
        let bytes = buffer.contents().ok_or("shared buffer has no contents")?;
        // SAFETY: 4096 bytes of a shared buffer, nothing else uses them yet.
        unsafe { std::ptr::write_bytes(bytes.as_ptr(), 0x11, 4096) };
        let cb = queue.command_buffer().map_err(|e| format!("command_buffer: {e}"))?;
        let mut blit = cb.blit_command_encoder().map_err(|e| format!("blit_command_encoder: {e}"))?;
        blit.fill_buffer(&buffer, 256..3840, 0x5a).map_err(|e| format!("fill_buffer: {e}"))?;
        blit.end_encoding().map_err(|e| format!("end_encoding: {e}"))?;
        let start = std::time::Instant::now();
        cb.commit().map_err(|e| format!("commit: {e}"))?;
        cb.wait_until_completed().map_err(|e| format!("wait_until_completed: {e}"))?;
        let took = start.elapsed();
        // SAFETY: the command buffer completed; the bytes are the buffer's.
        let data = unsafe { std::slice::from_raw_parts(bytes.as_ptr(), 4096) };
        let wrong = data.iter().enumerate().filter(|&(i, &b)| b != if (256..3840).contains(&i) { 0x5a } else { 0x11 }).count();
        out!(
            "submit: status {:?}, error {:?}, {:.3} ms, {} of 4096 bytes wrong",
            cb.status(),
            cb.error(),
            took.as_secs_f64() * 1e3,
            wrong
        );
        Ok(wrong == 0)
    };
    match run() {
        Ok(ok) => {
            out!("VERDICT submit: {}", if ok { "blit fill RIGHT" } else { "blit fill WRONG" });
            ok
        }
        Err(e) => {
            out!("VERDICT submit: FAILED: {e}");
            false
        }
    }
}

/// The probe: `loader` is the Vulkan library to open. Returns 0 when the runtime made a device and its fill came back right.
///
/// # Safety
/// `loader` is a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn t30_m2v_probe(loader: *const c_char) -> c_int {
    // SAFETY: the caller's contract.
    let loader = unsafe { CStr::from_ptr(loader) }.to_string_lossy().into_owned();
    let api = instance_version();
    out!("t30-m2v-probe: translator metal2vulkan 46e7cc96 + upstream's patches, loader {loader}");
    out!(
        "environment: MESA_VK_VERSION_OVERRIDE={} PAN_I_WANT_A_BROKEN_VULKAN_DRIVER={} T30_M2V_INSTANCE={}",
        std::env::var("MESA_VK_VERSION_OVERRIDE").unwrap_or_default(),
        std::env::var("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER").unwrap_or_default(),
        std::env::var("T30_M2V_INSTANCE").unwrap_or_default()
    );
    if let Err(e) = describe(&loader, api) {
        out!("VERDICT description: FAILED: {e}");
    }
    let ok = std::panic::catch_unwind(|| runtime(&loader, api)).unwrap_or_else(|_| {
        out!("VERDICT runtime: PANICKED");
        false
    });
    out!("M2VPROBE: {}", if ok { "DONE, device made and used" } else { "DONE, see the VERDICT lines" });
    if ok { 0 } else { 1 }
}
