/* SPDX-License-Identifier: MIT */
/* pack: Mesa's own packing (genxml, Valhall v9) of the turn job's constant words -> the numbers in drivers/T30MaliTurn.h. Build machine only. */
#include <stdio.h>
#include <string.h>
#include "genxml/gen_macros.h"
static void show(const char *n, const void *p, unsigned bytes)
{
   const uint32_t *w = p; printf("%s:", n);
   for (unsigned i = 0; i < bytes / 4; i++) printf(" %08x", w[i]);
   printf("\n");
}
int main(void)
{
   struct mali_shader_program_packed spd;
   pan_pack(&spd, SHADER_PROGRAM, c) {
      c.stage = MALI_SHADER_STAGE_COMPUTE; c.register_allocation = MALI_SHADER_REGISTER_ALLOCATION_32_PER_THREAD;
      c.preload.r48_r63 = 0x0680; c.binary = 0x1122334455667700ull;
   }
   show("SHADER_PROGRAM", &spd, sizeof(spd));
   struct mali_local_storage_packed tls; pan_pack(&tls, LOCAL_STORAGE, c); show("LOCAL_STORAGE", &tls, sizeof(tls));
   struct mali_sampler_packed s; pan_pack(&s, SAMPLER, c) { c.wrap_mode_r = c.wrap_mode_s = c.wrap_mode_t = MALI_WRAP_MODE_CLAMP_TO_EDGE; } show("SAMPLER", &s, sizeof(s));
   struct mali_resource_packed r; pan_pack(&r, RESOURCE, c) { c.address = 0x1122334455660ull; c.size = 32; } show("RESOURCE", &r, sizeof(r));
   struct mali_job_header_packed h; pan_pack(&h, JOB_HEADER, c) { c.type = MALI_JOB_TYPE_COMPUTE; c.index = 1; } show("JOB_HEADER", &h, sizeof(h));
   struct mali_compute_payload_packed p;
   pan_pack(&p, COMPUTE_PAYLOAD, c) {
      c.workgroup_size_x = 4; c.workgroup_size_y = 4; c.workgroup_size_z = 1; c.allow_merging_workgroups = true;
      c.task_increment = 1; c.task_axis = MALI_TASK_AXIS_Z; c.workgroup_count_x = 0x280; c.workgroup_count_y = 0x19; c.workgroup_count_z = 1;
      c.compute.fau_count = 7; c.compute.resources = 0xaaaaaaaaaaa84ull; c.compute.shader = 0xbbbbbbbbbbb20ull; c.compute.thread_storage = 0xccccccccccc00ull; c.compute.fau = 0xddddddddddd40ull;
   }
   show("COMPUTE_PAYLOAD", &p, sizeof(p));
   return 0;
}
