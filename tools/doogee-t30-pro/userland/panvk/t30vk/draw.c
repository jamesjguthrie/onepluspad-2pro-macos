/* SPDX-License-Identifier: MIT */
/* t30vk's draw checks (included by t30vk.c, shares its helpers): a 64x64 RGBA8 colour image in a render pass, read back with
 * vkCmdCopyImageToBuffer and checked pixel by pixel. Each pass is a vertex/tiler chain (job slot 1) and a fragment chain
 * (job slot 0) that waits on it.
 *   clear     render pass with a clear and no draw (fragment job alone)
 *   rect      two triangles from gl_VertexIndex (rect.vert) in one colour from the push constants (flat.frag): left half
 *   attr      positions and colours from a vertex buffer, the colour as a varying (attr.vert, attr.frag): bottom half
 *   frames    the rect pass 50 times */
#include "rect_vert.h"
#include "flat_frag.h"
#include "attr_vert.h"
#include "attr_frag.h"

#define W 64
#define H 64                     /* W * H * 4 = N * 4: the readback buffer is one of make_buffer's */

static struct {
   FN(vkCreateImage); FN(vkDestroyImage); FN(vkGetImageMemoryRequirements); FN(vkBindImageMemory);
   FN(vkCreateImageView); FN(vkDestroyImageView); FN(vkCreateRenderPass); FN(vkDestroyRenderPass);
   FN(vkCreateFramebuffer); FN(vkDestroyFramebuffer); FN(vkCreateGraphicsPipelines);
   FN(vkCmdBeginRenderPass); FN(vkCmdEndRenderPass); FN(vkCmdDraw); FN(vkCmdBindVertexBuffers); FN(vkCmdCopyImageToBuffer);
} dk;

#define RGBA(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
#define RED   RGBA(255, 0, 0, 255)
#define GREEN RGBA(0, 255, 0, 255)
#define BLUE  RGBA(0, 0, 255, 255)
#define BLACK RGBA(0, 0, 0, 255)
#define UNTOUCHED 0xcdcdcdcdu

static char pixel_code(uint32_t v)
{
   switch (v) {
   case RED: return 'R'; case GREEN: return 'G'; case BLUE: return 'B'; case BLACK: return 'K'; case UNTOUCHED: return '.';
   default: return '?';
   }
}

/* wrong pixels against want(x, y); on a mismatch: the first one and a 16x16 map (every 4th pixel) */
static unsigned check_image(const char *what, const uint32_t *p, uint32_t (*want)(unsigned, unsigned))
{
   unsigned bad = 0, fx = 0, fy = 0;
   for (unsigned y = 0; y < H; y++)
      for (unsigned x = 0; x < W; x++)
         if (p[y * W + x] != want(x, y)) { if (!bad) { fx = x; fy = y; } bad++; }
   if (bad) {
      say("%s: %u of %u pixels wrong, first (%u,%u) = 0x%08x, want 0x%08x; map (R G B K, . untouched, ? other):", what, bad, W * H,
          fx, fy, p[fy * W + fx], want(fx, fy));
      for (unsigned y = 0; y < H; y += 4) {
         char row[W / 4 + 1];
         for (unsigned x = 0; x < W; x += 4) row[x / 4] = pixel_code(p[y * W + x]);
         row[W / 4] = 0;
         say("  %s", row);
      }
   }
   return bad;
}
static uint32_t want_blue(unsigned x, unsigned y) { (void)x; (void)y; return BLUE; }
static uint32_t want_left_red(unsigned x, unsigned y) { (void)y; return x < W / 2 ? RED : BLUE; }
static uint32_t want_bottom_green(unsigned x, unsigned y) { (void)x; return y >= H / 2 ? GREEN : BLACK; }

static VkResult make_buffer_usage(uint32_t mem_type, VkBufferUsageFlags usage, VkDeviceSize size, struct buf *out)
{
   VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
   VkResult r = vk.vkCreateBuffer(dev, &bi, NULL, &out->b);
   if (r) return r;
   VkMemoryRequirements req;
   vk.vkGetBufferMemoryRequirements(dev, out->b, &req);
   VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = mem_type };
   if ((r = vk.vkAllocateMemory(dev, &ai, NULL, &out->m))) return r;
   if ((r = vk.vkBindBufferMemory(dev, out->b, out->m, 0))) return r;
   return vk.vkMapMemory(dev, out->m, 0, VK_WHOLE_SIZE, 0, (void **)&out->p);
}

static VkPipeline make_pipeline(VkRenderPass rp, VkPipelineLayout pl, const uint32_t *vs, size_t vs_size, const uint32_t *fs,
                                size_t fs_size, const VkPipelineVertexInputStateCreateInfo *vi, VkResult *res)
{
   VkShaderModule m[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
   VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = vs_size, .pCode = vs };
   VkResult r = vk.vkCreateShaderModule(dev, &smi, NULL, &m[0]);
   smi.codeSize = fs_size; smi.pCode = fs;
   if (!r) r = vk.vkCreateShaderModule(dev, &smi, NULL, &m[1]);
   VkPipelineShaderStageCreateInfo st[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = m[0], .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = m[1], .pName = "main" },
   };
   VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkViewport vp = { 0, 0, W, H, 0, 1 };
   VkRect2D sc = { { 0, 0 }, { W, H } };
   VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                             .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
   VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
   VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
   VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xf };
   VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba };
   VkPipelineVertexInputStateCreateInfo none = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkGraphicsPipelineCreateInfo gpi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
      .pVertexInputState = vi ? vi : &none, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
      .pMultisampleState = &ms, .pColorBlendState = &cb, .layout = pl, .renderPass = rp, .subpass = 0 };
   VkPipeline p = VK_NULL_HANDLE;
   if (!r) r = dk.vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &p);
   vk.vkDestroyShaderModule(dev, m[0], NULL);
   vk.vkDestroyShaderModule(dev, m[1], NULL);
   *res = r;
   return p;
}

static void pass_begin(VkRenderPass rp, VkFramebuffer fb, float r, float g, float b)
{
   VkClearValue cv = { .color = { .float32 = { r, g, b, 1.0f } } };
   VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
                                 .renderArea = { { 0, 0 }, { W, H } }, .clearValueCount = 1, .pClearValues = &cv };
   dk.vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
}

static void pass_end_readback(VkImage img, struct buf *rb)
{
   dk.vkCmdEndRenderPass(cmd);
   VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
   dk.vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb->b, 1, &c);
   to_host();
}

static void draw_rect(VkPipeline p, VkPipelineLayout pl, float x0, float y0, float x1, float y1, float r, float g, float b)
{
   float pc[8] = { x0, y0, x1, y1, r, g, b, 1.0f };
   vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
   vk.vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
   dk.vkCmdDraw(cmd, 6, 1, 0, 0);
}

static void draw_tests(uint32_t host_type)
{
#define DD(x) dk.x = (PFN_##x)vk.vkGetDeviceProcAddr(dev, #x)
   DD(vkCreateImage); DD(vkDestroyImage); DD(vkGetImageMemoryRequirements); DD(vkBindImageMemory);
   DD(vkCreateImageView); DD(vkDestroyImageView); DD(vkCreateRenderPass); DD(vkDestroyRenderPass);
   DD(vkCreateFramebuffer); DD(vkDestroyFramebuffer); DD(vkCreateGraphicsPipelines);
   DD(vkCmdBeginRenderPass); DD(vkCmdEndRenderPass); DD(vkCmdDraw); DD(vkCmdBindVertexBuffers); DD(vkCmdCopyImageToBuffer);

   /* target image, readback buffer, render pass, framebuffer */
   VkImageCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
   VkImage img = VK_NULL_HANDLE;
   VkDeviceMemory img_mem = VK_NULL_HANDLE;
   VkImageView view = VK_NULL_HANDLE;
   VkRenderPass rp = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   VkPipelineLayout pl = VK_NULL_HANDLE;
   VkPipeline p_rect = VK_NULL_HANDLE, p_attr = VK_NULL_HANDLE;
   struct buf rb = { 0 }, vb = { 0 };
   VkResult r = dk.vkCreateImage(dev, &ici, NULL, &img);
   if (!r) {
      VkMemoryRequirements req;
      dk.vkGetImageMemoryRequirements(dev, img, &req);
      uint32_t type = 0;
      while (type < 32 && !(req.memoryTypeBits & (1u << type))) type++;
      VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type };
      say("colour image: %llu bytes, alignment %llu, memory type %u", (unsigned long long)req.size, (unsigned long long)req.alignment, type);
      r = vk.vkAllocateMemory(dev, &ai, NULL, &img_mem);
      if (!r) r = dk.vkBindImageMemory(dev, img, img_mem, 0);
   }
   VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   if (!r) r = dk.vkCreateImageView(dev, &vci, NULL, &view);
   VkAttachmentDescription att = { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
   VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref };
   VkSubpassDependency dep = { .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
   VkRenderPassCreateInfo rpi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att,
                                  .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 1, .pDependencies = &dep };
   if (!r) r = dk.vkCreateRenderPass(dev, &rpi, NULL, &rp);
   VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1,
                                   .pAttachments = &view, .width = W, .height = H, .layers = 1 };
   if (!r) r = dk.vkCreateFramebuffer(dev, &fci, NULL, &fb);
   if (!r) r = make_buffer_usage(host_type, VK_BUFFER_USAGE_TRANSFER_DST_BIT, W * H * 4, &rb);
   if (!check(r == VK_SUCCESS, "64x64 RGBA8 colour image, render pass, framebuffer, readback buffer", r)) goto done;

   /* clear only */
   double ms = 0;
   unsigned bad;
   memset(rb.p, 0xcd, W * H * 4);
   begin();
   pass_begin(rp, fb, 0, 0, 1);
   pass_end_readback(img, &rb);
   r = submit_wait(&ms);
   bad = r ? W * H : check_image("clear", rb.p, want_blue);
   say("clear pass: %.3f ms, %u wrong", ms, bad);
   if (!check(!r && !bad, "render pass with a clear only (fragment job), read back", r) && r == VK_ERROR_DEVICE_LOST) goto done;

   /* two triangles, one colour */
   VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, .offset = 0, .size = 32 };
   VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pcr };
   r = vk.vkCreatePipelineLayout(dev, &pli, NULL, &pl);
   struct timespec t0;
   clock_gettime(CLOCK_MONOTONIC, &t0);
   if (!r) p_rect = make_pipeline(rp, pl, rect_vert, sizeof(rect_vert), flat_frag, sizeof(flat_frag), NULL, &r);
   say("graphics pipeline (rect.vert + flat.frag) compiled in %.1f ms", ms_since(&t0));
   if (check(r == VK_SUCCESS, "graphics pipeline from gl_VertexIndex, push constants", r)) {
      memset(rb.p, 0xcd, W * H * 4);
      begin();
      pass_begin(rp, fb, 0, 0, 1);
      draw_rect(p_rect, pl, -1, -1, 0, 1, 1, 0, 0);
      pass_end_readback(img, &rb);
      r = submit_wait(&ms);
      bad = r ? W * H : check_image("rect", rb.p, want_left_red);
      say("rect pass: %.3f ms, %u wrong", ms, bad);
      if (!check(!r && !bad, "two triangles: left half red over a blue clear", r) && r == VK_ERROR_DEVICE_LOST) goto done;
   }

   /* vertex buffer and a varying */
   VkVertexInputBindingDescription vbd = { 0, 24, VK_VERTEX_INPUT_RATE_VERTEX };
   VkVertexInputAttributeDescription vad[2] = { { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 8 } };
   VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &vbd, .vertexAttributeDescriptionCount = 2,
      .pVertexAttributeDescriptions = vad };
   p_attr = make_pipeline(rp, pl, attr_vert, sizeof(attr_vert), attr_frag, sizeof(attr_frag), &vi, &r);
   if (!r) r = make_buffer_usage(host_type, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 6 * 24, &vb);
   if (check(r == VK_SUCCESS, "graphics pipeline with a vertex buffer and a varying", r)) {
      static const float v[6][6] = { { -1, 0, 0, 1, 0, 1 }, { 1, 0, 0, 1, 0, 1 }, { -1, 1, 0, 1, 0, 1 },
                                     { 1, 0, 0, 1, 0, 1 }, { 1, 1, 0, 1, 0, 1 }, { -1, 1, 0, 1, 0, 1 } };
      memcpy(vb.p, v, sizeof(v));
      memset(rb.p, 0xcd, W * H * 4);
      begin();
      pass_begin(rp, fb, 0, 0, 0);
      vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_attr);
      VkDeviceSize off = 0;
      dk.vkCmdBindVertexBuffers(cmd, 0, 1, &vb.b, &off);
      dk.vkCmdDraw(cmd, 6, 1, 0, 0);
      pass_end_readback(img, &rb);
      r = submit_wait(&ms);
      bad = r ? W * H : check_image("attr", rb.p, want_bottom_green);
      say("vertex buffer pass: %.3f ms, %u wrong", ms, bad);
      if (!check(!r && !bad, "vertex buffer + varying: bottom half green over black", r) && r == VK_ERROR_DEVICE_LOST) goto done;
   }

   /* 50 frames of the rect pass */
   if (p_rect) {
      unsigned ok = 0, wrong = 0;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      for (int i = 0; i < 50; i++) {
         memset(rb.p, 0xcd, W * H * 4);
         begin();
         pass_begin(rp, fb, 0, 0, 1);
         draw_rect(p_rect, pl, -1, -1, 0, 1, 1, 0, 0);
         pass_end_readback(img, &rb);
         if (submit_wait(NULL) != VK_SUCCESS) continue;
         ok++;
         for (unsigned k = 0; k < W * H; k++) if (rb.p[k] != want_left_red(k % W, k / W)) { wrong++; break; }
      }
      say("50 rect passes: %.3f ms each, %u submitted right, %u frames wrong", ms_since(&t0) / 50, ok, wrong);
      check(ok == 50 && !wrong, "50 rect passes in a row", 0);
   }

done:
   vk.vkDeviceWaitIdle(dev);
   vk.vkDestroyPipeline(dev, p_rect, NULL);
   vk.vkDestroyPipeline(dev, p_attr, NULL);
   vk.vkDestroyPipelineLayout(dev, pl, NULL);
   dk.vkDestroyFramebuffer(dev, fb, NULL);
   dk.vkDestroyRenderPass(dev, rp, NULL);
   dk.vkDestroyImageView(dev, view, NULL);
   dk.vkDestroyImage(dev, img, NULL);
   vk.vkFreeMemory(dev, img_mem, NULL);
   if (rb.b) { vk.vkUnmapMemory(dev, rb.m); vk.vkDestroyBuffer(dev, rb.b, NULL); vk.vkFreeMemory(dev, rb.m, NULL); }
   if (vb.b) { vk.vkUnmapMemory(dev, vb.m); vk.vkDestroyBuffer(dev, vb.b, NULL); vk.vkFreeMemory(dev, vb.m, NULL); }
}
