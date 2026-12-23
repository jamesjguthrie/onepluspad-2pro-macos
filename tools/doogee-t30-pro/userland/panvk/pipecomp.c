// SPDX-License-Identifier: BSD-2-Clause-Patent
// pipecomp VERT.spv FRAG.spv [N]: build one graphics pipeline from two SPIR-V modules with PanVK and time it, N times (default 1).
// Host tool (x86_64, the panvk-host image): PanVK is loaded straight from libvulkan_panfrost.so (no loader), over Mesa's
// noop DRM shim: LD_PRELOAD=libpanfrost_noop_drm_shim.so PAN_GPU_ID=9093 (the tablet's Mali-G57) PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1.
// Dynamic rendering, one B8G8R8A8 colour attachment, no vertex input, all state dynamic where it can be: what matters is the compile.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

static PFN_vkGetInstanceProcAddr gipa;
#define GET(i, name) PFN_##name name = (PFN_##name)gipa(i, #name)

static uint32_t *readFile(const char *path, size_t *bytes)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *bytes = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *d = malloc(*bytes);
    if (fread(d, 1, *bytes, f) != *bytes) { perror(path); exit(1); }
    fclose(f);
    return d;
}

// The descriptor layout the modules declare: each variable with DescriptorSet and Binding decorations, typed from SPIR-V
// (Uniform + Block: uniform buffer, Uniform + BufferBlock or StorageBuffer: storage buffer, UniformConstant: sampler, sampled
// image, storage image, texel buffers or combined image sampler by type), arrays by their length (runtime arrays: 256).
#define MAXB 256
struct binding { int set, binding; VkDescriptorType type; uint32_t count; };
static struct binding bindings[MAXB]; static int nbindings; static int maxSet = -1;
static void scan(const uint32_t *d, size_t words)
{
    enum { MAXID = 1 << 20 };
    static int32_t setOf[MAXID], bindOf[MAXID]; static uint8_t block[MAXID];
    static uint32_t op[MAXID], a1[MAXID], a2[MAXID], a3[MAXID], a6[MAXID];      // the defining instruction's words, by result id
    memset(setOf, -1, sizeof setOf); memset(bindOf, -1, sizeof bindOf); memset(block, 0, sizeof block); memset(op, 0, sizeof op);
    for (size_t i = 5; i < words;) {
        const uint32_t wc = d[i] >> 16, o = d[i] & 0xffff;
        if (!wc) break;
        if (o == 71 && wc >= 3) {      // OpDecorate
            const uint32_t id = d[i + 1], dec = d[i + 2];
            if (id < MAXID && dec == 34) setOf[id] = d[i + 3];
            if (id < MAXID && dec == 33) bindOf[id] = d[i + 3];
            if (id < MAXID && dec == 2) block[id] = 1;      // Block
            if (id < MAXID && dec == 3) block[id] = 2;      // BufferBlock
        }
        uint32_t rid = 0;
        if (o == 32 || o == 25 || o == 27 || o == 26 || o == 28 || o == 29 || o == 30) rid = d[i + 1];      // pointer, image, sampled image, sampler, array, runtime array, struct
        if (o == 43) rid = d[i + 2];      // OpConstant: id in word 2
        if (o == 59) rid = d[i + 2];      // OpVariable
        if (rid && rid < MAXID) {
            op[rid] = o; a1[rid] = wc > 1 ? d[i + 1] : 0; a2[rid] = wc > 2 ? d[i + 2] : 0; a3[rid] = wc > 3 ? d[i + 3] : 0;
            a6[rid] = wc > 7 ? d[i + 7] : 0;      // OpTypeImage: word 7 = Sampled; word 3 = Dim
        }
        i += wc;
    }
    for (uint32_t id = 0; id < MAXID; id++) {
        if (op[id] != 59 || setOf[id] < 0 || bindOf[id] < 0) continue;
        const uint32_t ptr = a1[id], sc = a3[id];
        uint32_t ty = op[ptr] == 32 ? a3[ptr] : 0, count = 1;
        if (op[ty] == 28) { const uint32_t len = a3[ty]; count = op[len] == 43 ? a3[len] : 1; ty = a2[ty]; }
        else if (op[ty] == 29) { count = 256; ty = a2[ty]; }
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        if (sc == 12 || (sc == 2 && block[ty] == 2)) type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        else if (sc == 0) {
            if (op[ty] == 27) type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            else if (op[ty] == 26) type = VK_DESCRIPTOR_TYPE_SAMPLER;
            else if (op[ty] == 25) {
                const int buffer = a3[ty] == 5, storage = a6[ty] == 2;
                type = buffer ? (storage ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
                              : (storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
            }
        }
        int seen = 0;
        for (int b = 0; b < nbindings; b++)
            if (bindings[b].set == setOf[id] && bindings[b].binding == bindOf[id]) seen = 1;
        if (seen || nbindings == MAXB) continue;
        bindings[nbindings++] = (struct binding){setOf[id], bindOf[id], type, count};
        if (setOf[id] > maxSet) maxSet = setOf[id];
        fprintf(stderr, "  set %d binding %d: type %d x%u\n", setOf[id], bindOf[id], type, count);
    }
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: pipecomp VERT.spv FRAG.spv [N]\n"); return 2; }
    const char *lib = getenv("PANVK_LIB") ? getenv("PANVK_LIB") : "libvulkan_panfrost.so";
    void *h = dlopen(lib, RTLD_NOW);
    if (!h) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
    if (!gipa) { fprintf(stderr, "no vk_icdGetInstanceProcAddr\n"); return 1; }
    GET(NULL, vkCreateInstance);
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    if (vkCreateInstance(&ici, NULL, &inst)) { fprintf(stderr, "vkCreateInstance failed\n"); return 1; }
    GET(inst, vkEnumeratePhysicalDevices); GET(inst, vkCreateDevice); GET(inst, vkGetDeviceProcAddr);
    GET(inst, vkGetPhysicalDeviceProperties);
    uint32_t n = 1; VkPhysicalDevice pd;
    if (vkEnumeratePhysicalDevices(inst, &n, &pd) < 0 || !n) { fprintf(stderr, "no device\n"); return 1; }
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    fprintf(stderr, "device: %s\n", props.deviceName);
    float prio = 1;
    VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = VK_TRUE,
                                            .shaderDemoteToHelperInvocation = VK_TRUE};
    VkPhysicalDeviceFeatures f10 = {.robustBufferAccess = getenv("NOROBUST") ? VK_FALSE : VK_TRUE};   // as m2v asks
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pEnabledFeatures = &f10, .pNext = &f13, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q};
    VkDevice dev;
    if (vkCreateDevice(pd, &dci, NULL, &dev)) {      // without the 1.3 features if refused
        dci.pNext = NULL;
        if (vkCreateDevice(pd, &dci, NULL, &dev)) { fprintf(stderr, "vkCreateDevice failed\n"); return 1; }
    }
#define DGET(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    DGET(vkCreateShaderModule); DGET(vkCreatePipelineLayout); DGET(vkCreateGraphicsPipelines); DGET(vkDestroyPipeline);
    VkShaderModule m[2];
    for (int i = 0; i < 2; i++) {
        size_t bytes; uint32_t *code = readFile(argv[1 + i], &bytes);
        VkShaderModuleCreateInfo smci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = code};
        if (vkCreateShaderModule(dev, &smci, NULL, &m[i])) { fprintf(stderr, "module %s refused\n", argv[1 + i]); return 1; }
        fprintf(stderr, "%s:\n", argv[1 + i]);
        scan(code, bytes / 4);
    }
    DGET(vkCreateDescriptorSetLayout);
    VkDescriptorSetLayout sets[8] = {0};
    for (int s = 0; s <= maxSet && s < 8; s++) {
        VkDescriptorSetLayoutBinding b[MAXB]; uint32_t nb = 0;
        for (int i = 0; i < nbindings; i++)
            if (bindings[i].set == s)
                b[nb++] = (VkDescriptorSetLayoutBinding){.binding = bindings[i].binding, .descriptorType = bindings[i].type,
                                                         .descriptorCount = bindings[i].count, .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS};
        VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nb, .pBindings = b};
        if (vkCreateDescriptorSetLayout(dev, &dl, NULL, &sets[s])) { fprintf(stderr, "set layout %d refused\n", s); return 1; }
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_ALL_GRAPHICS, 0, props.limits.maxPushConstantsSize};
    VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = (uint32_t)(maxSet + 1),
                                       .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkPipelineLayout layout; vkCreatePipelineLayout(dev, &plci, NULL, &layout);
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m[0], .pName = "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = m[1], .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                               .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                                           .pDynamicStates = dyn};
    VkFormat fmt = VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo pr = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &pr, .stageCount = 2, .pStages = st,
                                       .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb,
                                       .pDynamicState = &ds, .layout = layout};
    const int runs = argc > 3 ? atoi(argv[3]) : 1;
    for (int r = 0; r < runs; r++) {
        VkPipeline p; double t0 = now();
        VkResult res = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &p);
        printf("pipeline %d: result %d, %.3f s\n", r, res, now() - t0);
        fflush(stdout);
        if (res == VK_SUCCESS) vkDestroyPipeline(dev, p, NULL);
    }
    return 0;
}
