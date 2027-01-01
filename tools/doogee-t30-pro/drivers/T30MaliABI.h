/* SPDX-License-Identifier: MIT */
#ifndef T30_MALI_ABI_H
#define T30_MALI_ABI_H
#include <stdint.h>

/* Wire ABI of T30Mali, the kernel driver of the Doogee T30 Pro's Mali-G57 MC2 (Valhall, job manager), for the external methods of
 * its user client (IOServiceOpen on "T30Mali", type 0). Fixed little-endian records, both sides arm64; unknown versions, flags and
 * methods are refused. The meaning follows Linux panfrost's uAPI (include/uapi/drm/panfrost_drm.h) so that a Mesa pan_kmod backend
 * and PanVK's job-manager submit path can map call for call:
 *   GetParams    the PANFROST_PARAM_* values, read once from the GPU
 *   BoCreate     DRM_IOCTL_PANFROST_CREATE_BO: the kernel chooses the GPU address (as panfrost, in [va_start, va_end))
 *   BoCpuMap     DRM_IOCTL_PANFROST_MMAP_BO: a token for IOConnectMapMemory64 (memory type = token); CPU mappings are write-combined
 *   Submit       DRM_IOCTL_PANFROST_SUBMIT: one job chain; slot 0 when requirements has T30MaliSubmitFragment, else slot 1; the
 *                listed BOs are kept alive until the chain is done; waits replace in_syncs, the returned fence replaces out_sync
 *                The chains of a slot start in the order of their submission (PanVK relies on it for slot 1).
 *   WaitFence    drmSyncobjWait on that out_sync;   WaitBo  DRM_IOCTL_PANFROST_WAIT_BO
 *   BoImport     no panfrost call: wires [address, address + bytes) of the CALLING task and maps it as a BO (what a dma-buf import is
 *                there), for VK_EXT_external_memory_host. The pages keep the task's own cacheable mapping and this GPU does not snoop
 *                the CPU caches: BoSync is the caller's duty. Pages the task cannot write are refused. No CpuMap of such a BO
 *   BoSync       CPU cache maintenance over ranges of imported BOs: Clean before the GPU reads what the CPU wrote, CleanInvalidate
 *                before the GPU writes and again before the CPU reads what the GPU wrote
 * Both only where GetParams' features has T30MaliFeatureImport (older drivers: 0).
 * Each connection has its own GPU address space. A chain that faults, or runs longer than 2 s, fails (wait result -1) and the GPU is
 * reset; other connections' queued chains go on after the reset. */
enum {
    T30MaliAbiVersion = 1,
    T30MaliMethodGetParams = 0,
    T30MaliMethodBoCreate = 1,
    T30MaliMethodBoFree = 2,
    T30MaliMethodBoCpuMap = 3,
    T30MaliMethodSubmit = 4,
    T30MaliMethodWaitFence = 5,
    T30MaliMethodWaitBo = 6,
    T30MaliMethodGetStatus = 7,
    T30MaliMethodGetTimestamp = 8,
    T30MaliMethodBoImport = 9,
    T30MaliMethodBoSync = 10,
    T30MaliMethodCount = 11,
    T30MaliFeatureImport = 1,
    T30MaliFeaturePassFailed = 2,       /* Submit knows T30MaliSubmitPassFailed */
    T30MaliSyncClean = 1,
    T30MaliSyncCleanInvalidate = 2,
    T30MaliMaxSyncRanges = 128,         /* the whole call stays inline (4 KiB) */
    T30MaliMaxSubmitBos = 4096,
    T30MaliMaxWaitFences = 8,
    T30MaliBoNoExec = 1,                /* PANFROST_BO_NOEXEC */
    T30MaliBoHeap = 2,                  /* PANFROST_BO_HEAP; memory comes in 2 MiB chunks when the GPU touches it; no CPU mapping */
    T30MaliSubmitFragment = 1,          /* PANFROST_JD_REQ_FS */
    T30MaliSubmitPassFailed = 2         /* a listed wait whose chain has failed by this call counts as done; without it, or when it
                                         * fails later, the new chain fails too */
};
struct T30MaliAbiParams {
    uint32_t abi_version;
    uint32_t gpu_id;                    /* GPU_ID: product id << 16 | version */
    uint64_t shader_present, tiler_present, l2_present, stack_present;
    uint32_t as_present, js_present, l2_features, core_features;
    uint32_t tiler_features, mem_features, mmu_features, thread_features;
    uint32_t max_threads, thread_max_workgroup_size, thread_max_barrier_size, coherency_features;
    uint32_t thread_tls_alloc, afbc_features, nr_core_groups, features;     /* features: T30MaliFeature* */
    uint32_t texture_features[4];
    uint32_t js_features[16];
    uint64_t va_start, va_end;          /* where BoCreate places BOs */
    uint64_t max_bo_bytes;
    uint64_t timestamp_frequency;       /* Hz of GetTimestamp's gpu (the system counter) */
};
struct T30MaliAbiBoCreate {
    uint64_t bytes;                     /* rounded up to 16 KiB */
    uint32_t flags;                     /* T30MaliBo* */
    uint32_t reserved;                  /* zero */
};
struct T30MaliAbiBoCreateReply {
    uint64_t handle;                    /* nonzero, fits in 32 bits */
    uint64_t gpu_va;
    uint64_t bytes;                     /* as rounded */
};
struct T30MaliAbiBoImport {
    uint64_t address, bytes;            /* both multiples of 4 KiB; reply: T30MaliAbiBoCreateReply */
};
/* BoSync input: this header, then count T30MaliAbiSyncRange (total size exact). */
struct T30MaliAbiSync {
    uint32_t op;                        /* T30MaliSync* */
    uint32_t count;                     /* 1..T30MaliMaxSyncRanges */
};
struct T30MaliAbiSyncRange {
    uint64_t handle;                    /* an imported BO */
    uint64_t offset, bytes;             /* inside it */
};
struct T30MaliAbiBo {
    uint64_t handle;
};
struct T30MaliAbiBoCpuMapReply {
    uint32_t token;                     /* memory type for IOConnectMapMemory64 */
    uint32_t reserved;
    uint64_t bytes;
};
/* Submit input: this header, then bo_count uint64_t BO handles (total size exact). */
struct T30MaliAbiSubmit {
    uint64_t jc;                        /* GPU address of the first job of the chain */
    uint32_t requirements;              /* T30MaliSubmit* */
    uint32_t bo_count;                  /* 0..T30MaliMaxSubmitBos */
    uint32_t wait_count;                /* 0..T30MaliMaxWaitFences */
    uint32_t reserved;                  /* zero */
    uint64_t wait_fences[T30MaliMaxWaitFences];
};
struct T30MaliAbiSubmitReply {
    uint64_t fence;                     /* nonzero, increasing */
};
struct T30MaliAbiWait {
    uint64_t what;                      /* WaitFence: a fence; WaitBo: a BO handle (waits for every chain that listed it) */
    uint64_t timeout_ns;                /* 0 polls */
};
struct T30MaliAbiWaitReply {
    int32_t result;                     /* 0 done, 1 not yet (timeout), -1 failed: fault, timeout, reset or a failed wait fence */
    uint32_t reserved;
};
struct T30MaliAbiStatus {
    uint64_t faults;                    /* MMU faults of this connection's address space */
    uint64_t resets;                    /* GPU resets since start (any connection) */
    uint64_t jobs_done, jobs_failed;    /* this connection's chains */
};
struct T30MaliAbiTimestamp {
    uint64_t gpu;                       /* GPU_TIMESTAMP */
    uint64_t cpu;                       /* mach_absolute_time at the same moment */
};
#endif
