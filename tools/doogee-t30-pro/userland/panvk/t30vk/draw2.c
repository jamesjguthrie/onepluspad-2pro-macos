/* SPDX-License-Identifier: MIT */
/* t30vk's second draw checks (included by t30vk.c after draw.c, shares its helpers), each read back and checked pixel by pixel:
 *   depth     D24S8 (or D32S8) depth test LESS: three rects at three depths
 *   stencil   a stencil-only pass marks the top half, a full rect with stencil EQUAL paints only there
 *   blend     red at alpha 0.5 over blue with SRC_ALPHA / ONE_MINUS_SRC_ALPHA (+-1 per channel)
 *   texture   a 64x64 texture uploaded with vkCmdCopyBufferToImage, sampled (nearest) under each pixel
 *   msaa      4x colour target resolved to 1x; a rect edge through the middle of column 32 must give a half mix there
 *   dynamic   VK_KHR_dynamic_rendering + VK_KHR_synchronization2 barriers instead of a render pass
 *   screen    a 1600x2560 target (the panel's size): clear + two rects, every pixel checked, frame times */
#include "rectz_vert.h"
#include "tex_frag.h"

static struct {
   FN(vkCreateSampler); FN(vkDestroySampler); FN(vkCmdCopyBufferToImage);
   FN(vkCmdBeginRenderingKHR); FN(vkCmdEndRenderingKHR); FN(vkCmdPipelineBarrier2KHR);
} d2;

struct img { VkImage i; VkDeviceMemory m; VkImageView v; };
static VkDeviceSize last_image_bytes;
struct target {
   uint32_t w, h;
   VkSampleCountFlagBits s;
   VkFormat ds;
   struct img color, msaa, depth;
   VkRenderPass rp;
   VkFramebuffer fb;
   struct buf rb;
   uint32_t attachments;
};

static VkResult make_image(uint32_t w, uint32_t h, VkFormat f, VkSampleCountFlagBits s, VkImageUsageFlags u, VkImageAspectFlags a,
                           struct img *o)
{
   VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
      .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = s, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = u,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
   VkResult r = dk.vkCreateImage(dev, &ici, NULL, &o->i);
   if (r) return r;
   VkMemoryRequirements req;
   dk.vkGetImageMemoryRequirements(dev, o->i, &req);
   uint32_t type = 0;
   while (type < 32 && !(req.memoryTypeBits & (1u << type))) type++;
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type };
   last_image_bytes = req.size;
   if ((r = vk.vkAllocateMemory(dev, &ai, NULL, &o->m))) return r;
   if ((r = dk.vkBindImageMemory(dev, o->i, o->m, 0))) return r;
   VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o->i, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = f, .subresourceRange = { a, 0, 1, 0, 1 } };
   return dk.vkCreateImageView(dev, &vci, NULL, &o->v);
}

static void free_image(struct img *o)
{
   dk.vkDestroyImageView(dev, o->v, NULL);
   dk.vkDestroyImage(dev, o->i, NULL);
   vk.vkFreeMemory(dev, o->m, NULL);
   memset(o, 0, sizeof(*o));
}

static void free_buf(struct buf *b)
{
   if (!b->b) return;
   vk.vkUnmapMemory(dev, b->m); vk.vkDestroyBuffer(dev, b->b, NULL); vk.vkFreeMemory(dev, b->m, NULL);
   memset(b, 0, sizeof(*b));
}

/* a w x h RGBA8 target read back into t->rb; s > 1: a multisampled colour image resolved into it; ds: a depth/stencil attachment */
static VkResult make_target(struct target *t, uint32_t w, uint32_t h, VkSampleCountFlagBits s, VkFormat ds, uint32_t host_type)
{
   memset(t, 0, sizeof(*t));
   t->w = w; t->h = h; t->s = s; t->ds = ds;
   const VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
   VkResult r = make_image(w, h, cf, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, &t->color);
   if (!r && s > 1) r = make_image(w, h, cf, s, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, &t->msaa);
   if (!r && ds) r = make_image(w, h, ds, s, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, &t->depth);
   if (r) return r;

   VkAttachmentDescription att[3];
   VkImageView views[3];
   uint32_t n = 0;
   att[n] = (VkAttachmentDescription){ .format = cf, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = s > 1 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
   views[n++] = t->color.v;
   if (s > 1) {
      att[n] = (VkAttachmentDescription){ .format = cf, .samples = s, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
      views[n++] = t->msaa.v;
   }
   uint32_t ds_index = n;
   if (ds) {
      att[n] = (VkAttachmentDescription){ .format = ds, .samples = s, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
      views[n++] = t->depth.v;
   }
   t->attachments = n;
   VkAttachmentReference color_ref = { s > 1 ? 1 : 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference resolve_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference ds_ref = { ds_index, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
   VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref, .pResolveAttachments = s > 1 ? &resolve_ref : NULL, .pDepthStencilAttachment = ds ? &ds_ref : NULL };
   VkSubpassDependency dep = { .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
   VkRenderPassCreateInfo rpi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = n, .pAttachments = att,
                                  .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 1, .pDependencies = &dep };
   if ((r = dk.vkCreateRenderPass(dev, &rpi, NULL, &t->rp))) return r;
   VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = t->rp, .attachmentCount = n,
                                   .pAttachments = views, .width = w, .height = h, .layers = 1 };
   if ((r = dk.vkCreateFramebuffer(dev, &fci, NULL, &t->fb))) return r;
   return make_buffer_usage(host_type, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (VkDeviceSize)w * h * 4, &t->rb);
}

static void free_target(struct target *t)
{
   dk.vkDestroyFramebuffer(dev, t->fb, NULL);
   dk.vkDestroyRenderPass(dev, t->rp, NULL);
   free_image(&t->color); free_image(&t->msaa); free_image(&t->depth);
   free_buf(&t->rb);
}

static void t_begin(const struct target *t, float r, float g, float b)
{
   VkClearValue cv[3];
   for (unsigned i = 0; i < 3; i++) cv[i].color = (VkClearColorValue){ .float32 = { r, g, b, 1.0f } };
   if (t->ds) cv[t->attachments - 1].depthStencil = (VkClearDepthStencilValue){ 1.0f, 0 };
   VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = t->rp, .framebuffer = t->fb,
      .renderArea = { { 0, 0 }, { t->w, t->h } }, .clearValueCount = t->attachments, .pClearValues = cv };
   dk.vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
}

static void readback(VkImage img, struct buf *rb, uint32_t w, uint32_t h)
{
   VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
   dk.vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb->b, 1, &c);
   to_host();
}

static void t_end_readback(const struct target *t)
{
   dk.vkCmdEndRenderPass(cmd);
   readback(t->color.i, (struct buf *)&t->rb, t->w, t->h);
}

struct popt {
   VkRenderPass rp;
   VkPipelineLayout pl;
   const uint32_t *fs;
   size_t fs_size;
   uint32_t w, h;
   VkSampleCountFlagBits samples;
   const VkPipelineDepthStencilStateCreateInfo *ds;
   const VkPipelineColorBlendAttachmentState *blend;
   const void *next;                 /* VkPipelineRenderingCreateInfoKHR for dynamic rendering */
};

/* rectz.vert + o->fs (flat.frag unless given) */
static VkPipeline make_pipeline2(const struct popt *o, VkResult *res)
{
   VkShaderModule m[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(rectz_vert), .pCode = rectz_vert };
   VkResult r = vk.vkCreateShaderModule(dev, &smi, NULL, &m[0]);
   smi.codeSize = o->fs ? o->fs_size : sizeof(flat_frag); smi.pCode = o->fs ? o->fs : flat_frag;
   if (!r) r = vk.vkCreateShaderModule(dev, &smi, NULL, &m[1]);
   VkPipelineShaderStageCreateInfo st[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m[0], .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = m[1], .pName = "main" },
   };
   VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkViewport vp = { 0, 0, (float)o->w, (float)o->h, 0, 1 };
   VkRect2D sc = { { 0, 0 }, { o->w, o->h } };
   VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                             .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
   VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
   VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = o->samples ? o->samples : VK_SAMPLE_COUNT_1_BIT };
   VkPipelineColorBlendAttachmentState plain = { .colorWriteMask = 0xf };
   VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = o->blend ? o->blend : &plain };
   VkGraphicsPipelineCreateInfo gpi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = o->next, .stageCount = 2,
      .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
      .pMultisampleState = &ms, .pDepthStencilState = o->ds, .pColorBlendState = &cb, .layout = o->pl, .renderPass = o->rp };
   VkPipeline p = VK_NULL_HANDLE;
   if (!r) r = dk.vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &p);
   vk.vkDestroyShaderModule(dev, m[0], NULL);
   vk.vkDestroyShaderModule(dev, m[1], NULL);
   *res = r;
   return p;
}

static void draw_z(VkPipeline p, VkPipelineLayout pl, float x0, float y0, float x1, float y1, float r, float g, float b, float a, float z)
{
   float pc[12] = { x0, y0, x1, y1, r, g, b, a, z, 0, 0, 0 };
   vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
   vk.vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
   dk.vkCmdDraw(cmd, 6, 1, 0, 0);
}

/* wrong pixels of a w x h image against want(x, y), each channel within tol; on a mismatch the first one, the value at (mx, my)
 * and a 16x16 map */
static unsigned check_image2(const char *what, const uint32_t *p, uint32_t w, uint32_t h, uint32_t (*want)(unsigned, unsigned),
                             unsigned tol)
{
   unsigned bad = 0, fx = 0, fy = 0;
   for (unsigned y = 0; y < h; y++)
      for (unsigned x = 0; x < w; x++) {
         uint32_t got = p[(size_t)y * w + x], exp = want(x, y);
         if (got == exp) continue;
         int off = 0;
         for (unsigned c = 0; c < 32; c += 8) {
            int d = (int)((got >> c) & 255) - (int)((exp >> c) & 255);
            if (d > (int)tol || d < -(int)tol) off = 1;
         }
         if (!off) continue;
         if (!bad) { fx = x; fy = y; }
         bad++;
      }
   if (bad) {
      say("%s: %u of %u pixels wrong, first (%u,%u) = 0x%08x, want 0x%08x; map (R G B K, . untouched, ? other):", what, bad, w * h,
          fx, fy, p[(size_t)fy * w + fx], want(fx, fy));
      for (unsigned j = 0; j < 16; j++) {
         char row[17];
         for (unsigned i = 0; i < 16; i++) row[i] = pixel_code(p[(size_t)(j * h / 16) * w + i * w / 16]);
         row[16] = 0;
         say("  %s", row);
      }
      if (w * h <= 4096) {      /* small image: every pixel (. right, 0 all zero, x other wrong) and wrong pixels per 16x16 block */
         unsigned zero = 0, blocks[4][4] = { { 0 } };
         say("%s: every pixel (. right, 0 all zero, x other wrong):", what);
         for (unsigned y = 0; y < h; y++) {
            char row[65];
            for (unsigned x = 0; x < w && x < 64; x++) {
               uint32_t got = p[y * w + x];
               int ok = 1;
               for (unsigned c = 0; c < 32; c += 8) {
                  int d = (int)((got >> c) & 255) - (int)((want(x, y) >> c) & 255);
                  if (d > (int)tol || d < -(int)tol) ok = 0;
               }
               row[x] = ok ? '.' : got == 0 ? '0' : 'x';
               if (!ok) { zero += got == 0; if (x < 64 && y < 64) blocks[y / 16][x / 16]++; }
            }
            row[w < 64 ? w : 64] = 0;
            say("  %2u %s", y, row);
         }
         say("%s: %u of the wrong pixels are 0; wrong per 16x16 block (rows of blocks):", what, zero);
         for (unsigned j = 0; j < 4; j++) say("  %3u %3u %3u %3u", blocks[j][0], blocks[j][1], blocks[j][2], blocks[j][3]);
      }
   }
   return bad;
}

static uint32_t want_depth(unsigned x, unsigned y) { (void)y; return x < 32 ? GREEN : RED; }
static uint32_t want_stencil(unsigned x, unsigned y) { (void)x; return y < 32 ? RED : BLUE; }
static uint32_t want_blend(unsigned x, unsigned y) { (void)x; (void)y; return RGBA(128, 0, 128, 128); }
static uint32_t texel(unsigned x, unsigned y) { return RGBA(x * 4, y * 4, (x * 7 + y * 13) & 255, 255); }
static uint32_t want_msaa(unsigned x, unsigned y) { (void)y; return x < 32 ? RED : x == 32 ? RGBA(128, 0, 128, 255) : BLUE; }
static uint32_t want_screen(unsigned x, unsigned y) { return x < 800 ? RED : y >= 1280 ? GREEN : BLUE; }

static VkFormat pick_ds_format(VkPhysicalDevice pd)
{
   const VkFormat c[] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT };
   for (unsigned i = 0; i < 2; i++) {
      VkFormatProperties fp;
      vk.vkGetPhysicalDeviceFormatProperties(pd, c[i], &fp);
      if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) return c[i];
   }
   return VK_FORMAT_UNDEFINED;
}

#define LOST(r) ((r) == VK_ERROR_DEVICE_LOST)

static void draw2_tests(VkPhysicalDevice pd, uint32_t host_type, const VkPhysicalDeviceProperties *props, int dynamic)
{
#define D2(x) d2.x = (PFN_##x)vk.vkGetDeviceProcAddr(dev, #x)
   D2(vkCreateSampler); D2(vkDestroySampler); D2(vkCmdCopyBufferToImage);
   D2(vkCmdBeginRenderingKHR); D2(vkCmdEndRenderingKHR); D2(vkCmdPipelineBarrier2KHR);

   VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, .offset = 0, .size = 48 };
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pcr };
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkResult r = vk.vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   double ms = 0;
   unsigned bad;
   struct target t;
   memset(&t, 0, sizeof(t));

   /* depth and stencil */
   VkFormat dsf = pick_ds_format(pd);
   say("depth/stencil format: %d (%s)", (int)dsf, dsf == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : dsf == VK_FORMAT_D32_SFLOAT_S8_UINT ? "D32S8" : "none");
   if (!r && dsf) r = make_target(&t, W, H, VK_SAMPLE_COUNT_1_BIT, dsf, host_type);
   if (check(!r && dsf, "64x64 target with a depth/stencil attachment", r)) {
      VkPipelineDepthStencilStateCreateInfo dz = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
         .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS };
      struct popt o = { .rp = t.rp, .pl = pl, .w = W, .h = H, .ds = &dz };
      VkPipeline p_depth = make_pipeline2(&o, &r);
      if (check(!r, "pipeline with depth test", r)) {
         memset(t.rb.p, 0xcd, W * H * 4);
         begin();
         t_begin(&t, 0, 0, 1);
         draw_z(p_depth, pl, -1, -1, 1, 1, 1, 0, 0, 1, 0.5f);      /* red, middle */
         draw_z(p_depth, pl, -1, -1, 0, 1, 0, 1, 0, 1, 0.25f);     /* green, nearer: left half */
         draw_z(p_depth, pl, -1, -1, 1, 1, 0, 0, 0, 1, 0.75f);     /* black, farther: hidden */
         t_end_readback(&t);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2("depth", t.rb.p, W, H, want_depth, 0);
         say("depth pass: %.3f ms, %u wrong", ms, bad);
         check(!r && !bad, "depth test LESS: near green left, red right, far black hidden", r);
      }
      vk.vkDestroyPipeline(dev, p_depth, NULL);

      VkStencilOpState mark = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 1 };
      VkStencilOpState test = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL, 0xff, 0, 1 };
      VkPipelineDepthStencilStateCreateInfo sm = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                   .stencilTestEnable = VK_TRUE, .front = mark, .back = mark };
      VkPipelineDepthStencilStateCreateInfo stt = sm;
      stt.front = stt.back = test;
      VkPipelineColorBlendAttachmentState nocolor = { .colorWriteMask = 0 };
      o.ds = &sm; o.blend = &nocolor;
      VkPipeline p_mark = LOST(r) ? VK_NULL_HANDLE : make_pipeline2(&o, &r);
      o.ds = &stt; o.blend = NULL;
      VkPipeline p_test = r ? VK_NULL_HANDLE : make_pipeline2(&o, &r);
      if (check(!r, "pipelines writing and testing stencil", r)) {
         memset(t.rb.p, 0xcd, W * H * 4);
         begin();
         t_begin(&t, 0, 0, 1);
         draw_z(p_mark, pl, -1, -1, 1, 0, 1, 1, 1, 1, 0.5f);       /* top half: stencil 1, no colour */
         draw_z(p_test, pl, -1, -1, 1, 1, 1, 0, 0, 1, 0.5f);       /* red where stencil == 1 */
         t_end_readback(&t);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2("stencil", t.rb.p, W, H, want_stencil, 0);
         say("stencil pass: %.3f ms, %u wrong", ms, bad);
         check(!r && !bad, "stencil: marked top half red, bottom half blue", r);
      }
      vk.vkDestroyPipeline(dev, p_mark, NULL);
      vk.vkDestroyPipeline(dev, p_test, NULL);
   }
   vk.vkDeviceWaitIdle(dev);
   free_target(&t);
   if (LOST(r)) goto done;

   /* blending */
   r = make_target(&t, W, H, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_UNDEFINED, host_type);
   if (check(!r, "64x64 target for the blend and texture checks", r)) {
      VkPipelineColorBlendAttachmentState bl = { .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
         .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
         .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .alphaBlendOp = VK_BLEND_OP_ADD,
         .colorWriteMask = 0xf };
      struct popt o = { .rp = t.rp, .pl = pl, .w = W, .h = H, .blend = &bl };
      VkPipeline p_blend = make_pipeline2(&o, &r);
      if (check(!r, "pipeline with alpha blending", r)) {
         memset(t.rb.p, 0xcd, W * H * 4);
         begin();
         t_begin(&t, 0, 0, 1);
         draw_z(p_blend, pl, -1, -1, 1, 1, 1, 0, 0, 0.5f, 0);
         t_end_readback(&t);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2("blend", t.rb.p, W, H, want_blend, 1);
         say("blend pass: %.3f ms, %u wrong, pixel 0x%08x", ms, bad, t.rb.p[0]);
         check(!r && !bad, "blend: red at alpha 0.5 over blue = (128,0,128,128) +-1", r);
      }
      vk.vkDestroyPipeline(dev, p_blend, NULL);
   }
   if (LOST(r)) goto free_t;

   /* texture + sampler: the target of the blend check. Variant 0 as an app would; variant 1 also TRANSFER_SRC, the upload read
    * back directly in its own submit before sampling (tells a wrong upload from wrong sampling) */
   for (unsigned variant = 0; variant < 2 && t.rp && !LOST(r); variant++) {
      struct img tex = { 0 };
      struct buf stage = { 0 };
      VkSampler smp = VK_NULL_HANDLE;
      VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
      VkDescriptorPool dp = VK_NULL_HANDLE;
      VkPipelineLayout tpl = VK_NULL_HANDLE;
      VkPipeline p_tex = VK_NULL_HANDLE;
      r = make_image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     (variant ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0), VK_IMAGE_ASPECT_COLOR_BIT, &tex);
      say("texture variant %u: %llu bytes (64x64 RGBA8 linear would be 16384)", variant, (unsigned long long)last_image_bytes);
      if (!r) r = make_buffer_usage(host_type, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, W * H * 4, &stage);
      VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
         .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
         .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0 };
      if (!r) r = d2.vkCreateSampler(dev, &sci, NULL, &smp);
      VkDescriptorSetLayoutBinding b = { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
      VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b };
      if (!r) r = vk.vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl);
      VkPipelineLayoutCreateInfo tpli = pli;
      tpli.setLayoutCount = 1; tpli.pSetLayouts = &dsl;
      if (!r) r = vk.vkCreatePipelineLayout(dev, &tpli, NULL, &tpl);
      struct popt o = { .rp = t.rp, .pl = tpl, .w = W, .h = H, .fs = tex_frag, .fs_size = sizeof(tex_frag) };
      if (!r) p_tex = make_pipeline2(&o, &r);
      VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1 };
      VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1,
                                         .pPoolSizes = &ps };
      VkDescriptorSet set = VK_NULL_HANDLE;
      if (!r) r = vk.vkCreateDescriptorPool(dev, &dpi, NULL, &dp);
      VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                           .descriptorSetCount = 1, .pSetLayouts = &dsl };
      if (!r) r = vk.vkAllocateDescriptorSets(dev, &dsai, &set);
      if (check(!r, variant ? "texture (+TRANSFER_SRC), sampler, descriptor set, pipeline" : "texture, sampler, descriptor set, pipeline sampling it", r)) {
         VkDescriptorImageInfo dii = { .sampler = smp, .imageView = tex.v, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
         VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
                                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii };
         vk.vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
         for (unsigned y = 0; y < H; y++) for (unsigned x = 0; x < W; x++) stage.p[y * W + x] = texel(x, y);
         memset(t.rb.p, 0xcd, W * H * 4);
         begin();
         VkImageMemoryBarrier ib = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = tex.i, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
         vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
         VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
         d2.vkCmdCopyBufferToImage(cmd, stage.b, tex.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
         if (variant) {
            /* the upload read back directly into the staging buffer (cleared first), in its own submit */
            ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
            struct buf back = { 0 };
            r = make_buffer_usage(host_type, VK_BUFFER_USAGE_TRANSFER_DST_BIT, W * H * 4, &back);
            if (!r) {
               memset(back.p, 0xcd, W * H * 4);
               readback(tex.i, &back, W, H);
               r = submit_wait(&ms);
               bad = r ? W * H : check_image2("texture upload, read back", back.p, W, H, texel, 0);
               say("texture upload read back: %.3f ms, %u wrong", ms, bad);
               check(!r && !bad, "texture upload read back directly (vkCmdCopyImageToBuffer): every texel", r);
            }
            free_buf(&back);
            begin();
            ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; ib.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
         } else {
            ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
         }
         ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
         vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
         t_begin(&t, 0, 0, 1);
         vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_tex);
         vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tpl, 0, 1, &set, 0, NULL);
         float pc[12] = { -1, -1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0 };
         vk.vkCmdPushConstants(cmd, tpl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
         dk.vkCmdDraw(cmd, 6, 1, 0, 0);
         t_end_readback(&t);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2(variant ? "texture (+TRANSFER_SRC) sampled" : "texture", t.rb.p, W, H, texel, 0);
         say("texture pass (variant %u): %.3f ms, %u wrong", variant, ms, bad);
         check(!r && !bad, variant ? "texture (+TRANSFER_SRC) sampled nearest: every texel"
                                   : "texture uploaded with vkCmdCopyBufferToImage, sampled nearest: every texel", r);
      }
      vk.vkDeviceWaitIdle(dev);
      vk.vkDestroyPipeline(dev, p_tex, NULL);
      vk.vkDestroyPipelineLayout(dev, tpl, NULL);
      vk.vkDestroyDescriptorPool(dev, dp, NULL);
      vk.vkDestroyDescriptorSetLayout(dev, dsl, NULL);
      d2.vkDestroySampler(dev, smp, NULL);
      free_image(&tex);
      free_buf(&stage);
   }
free_t:
   vk.vkDeviceWaitIdle(dev);
   free_target(&t);
   if (LOST(r)) goto done;

   /* 4x multisampling, resolved */
   say("sample counts: colour 0x%x, depth 0x%x; standard sample locations %u", props->limits.framebufferColorSampleCounts,
       props->limits.framebufferDepthSampleCounts, props->limits.standardSampleLocations);
   r = (props->limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_4_BIT) ? make_target(&t, W, H, VK_SAMPLE_COUNT_4_BIT,
                                                                                          VK_FORMAT_UNDEFINED, host_type)
                                                                            : VK_ERROR_FORMAT_NOT_SUPPORTED;
   if (check(!r, "64x64 4x multisampled target with a resolve attachment", r)) {
      struct popt o = { .rp = t.rp, .pl = pl, .w = W, .h = H, .samples = VK_SAMPLE_COUNT_4_BIT };
      VkPipeline p_ms = make_pipeline2(&o, &r);
      if (check(!r, "4x multisampled pipeline", r)) {
         memset(t.rb.p, 0xcd, W * H * 4);
         begin();
         t_begin(&t, 0, 0, 1);
         draw_z(p_ms, pl, -1, -1, 32.5f / 32 - 1, 1, 1, 0, 0, 1, 0);      /* right edge through the middle of column 32 */
         t_end_readback(&t);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2("msaa", t.rb.p, W, H, want_msaa, 1);
         say("msaa pass: %.3f ms, %u wrong; column 31 0x%08x, 32 0x%08x, 33 0x%08x", ms, bad, t.rb.p[31], t.rb.p[32], t.rb.p[33]);
         check(!r && !bad, "4x MSAA resolve: column 32 half covered = (128,0,128) +-1", r);
      }
      vk.vkDestroyPipeline(dev, p_ms, NULL);
   }
   vk.vkDeviceWaitIdle(dev);
   free_target(&t);
   if (LOST(r)) goto done;

   /* dynamic rendering and synchronization2 */
   if (!dynamic || !d2.vkCmdBeginRenderingKHR || !d2.vkCmdPipelineBarrier2KHR) {
      check(0, "VK_KHR_dynamic_rendering and VK_KHR_synchronization2 enabled", 0);
   } else {
      struct img im = { 0 };
      struct buf rb = { 0 };
      r = make_image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &im);
      if (!r) r = make_buffer_usage(host_type, VK_BUFFER_USAGE_TRANSFER_DST_BIT, W * H * 4, &rb);
      const VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
      VkPipelineRenderingCreateInfoKHR pri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR, .colorAttachmentCount = 1,
                                               .pColorAttachmentFormats = &cf };
      struct popt o = { .pl = pl, .w = W, .h = H, .next = &pri };
      VkPipeline p_dyn = r ? VK_NULL_HANDLE : make_pipeline2(&o, &r);
      if (check(!r, "pipeline for dynamic rendering (no render pass)", r)) {
         memset(rb.p, 0xcd, W * H * 4);
         begin();
         VkImageMemoryBarrier2KHR b2 = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2_KHR,
            .srcStageMask = VK_PIPELINE_STAGE_2_NONE_KHR, .srcAccessMask = 0,
            .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT_KHR, .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT_KHR,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im.i,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
         VkDependencyInfoKHR di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO_KHR, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b2 };
         d2.vkCmdPipelineBarrier2KHR(cmd, &di);
         VkRenderingAttachmentInfoKHR ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR, .imageView = im.v,
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .color = { .float32 = { 0, 0, 1, 1 } } } };
         VkRenderingInfoKHR ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR, .renderArea = { { 0, 0 }, { W, H } }, .layerCount = 1,
                                   .colorAttachmentCount = 1, .pColorAttachments = &ca };
         d2.vkCmdBeginRenderingKHR(cmd, &ri);
         draw_z(p_dyn, pl, -1, -1, 0, 1, 1, 0, 0, 1, 0);
         d2.vkCmdEndRenderingKHR(cmd);
         b2.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT_KHR; b2.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT_KHR;
         b2.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT_KHR; b2.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT_KHR;
         b2.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; b2.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
         d2.vkCmdPipelineBarrier2KHR(cmd, &di);
         readback(im.i, &rb, W, H);
         r = submit_wait(&ms);
         bad = r ? W * H : check_image2("dynamic", rb.p, W, H, want_left_red, 0);
         say("dynamic rendering pass: %.3f ms, %u wrong", ms, bad);
         check(!r && !bad, "dynamic rendering + synchronization2 barriers: left half red over blue", r);
      }
      vk.vkDeviceWaitIdle(dev);
      vk.vkDestroyPipeline(dev, p_dyn, NULL);
      free_image(&im);
      free_buf(&rb);
      if (LOST(r)) goto done;
   }

   /* the panel's size */
   r = make_target(&t, 1600, 2560, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_UNDEFINED, host_type);
   if (check(!r, "1600x2560 target (the panel's size), 16 MB readback buffer", r)) {
      struct popt o = { .rp = t.rp, .pl = pl, .w = 1600, .h = 2560 };
      VkPipeline p_big = make_pipeline2(&o, &r);
      if (!r) {
         memset(t.rb.p, 0xcd, (size_t)1600 * 2560 * 4);
         begin();
         t_begin(&t, 0, 0, 1);
         draw_z(p_big, pl, -1, -1, 0, 1, 1, 0, 0, 1, 0);       /* left half red */
         draw_z(p_big, pl, 0, 0, 1, 1, 0, 1, 0, 1, 0);         /* bottom-right quarter green */
         t_end_readback(&t);
         r = submit_wait(&ms);
         struct timespec t0;
         clock_gettime(CLOCK_MONOTONIC, &t0);
         bad = r ? 1600 * 2560 : check_image2("screen", t.rb.p, 1600, 2560, want_screen, 0);
         say("1600x2560 pass with readback: %.3f ms (+ %.1f ms CPU check), %u wrong", ms, ms_since(&t0), bad);
         check(!r && !bad, "1600x2560: clear + 2 rects, all 4096000 pixels", r);
      }
      if (!r) {
         /* render only (no readback): the cost of one full-screen frame */
         struct timespec t0;
         clock_gettime(CLOCK_MONOTONIC, &t0);
         unsigned ok = 0;
         for (int i = 0; i < 20; i++) {
            begin();
            t_begin(&t, 0, 0, 1);
            draw_z(p_big, pl, -1, -1, 0, 1, 1, 0, 0, 1, 0);
            draw_z(p_big, pl, 0, 0, 1, 1, 0, 1, 0, 1, 0);
            dk.vkCmdEndRenderPass(cmd);
            ok += submit_wait(NULL) == VK_SUCCESS;
         }
         say("20 full-screen frames without readback: %.2f ms each (%.0f frames/s)", ms_since(&t0) / 20, 20000.0 / ms_since(&t0));
         check(ok == 20, "20 full-screen frames", 0);
      }
      vk.vkDeviceWaitIdle(dev);
      vk.vkDestroyPipeline(dev, p_big, NULL);
   }
   free_target(&t);

done:
   vk.vkDeviceWaitIdle(dev);
   vk.vkDestroyPipelineLayout(dev, pl, NULL);
}
