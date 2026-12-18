// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wakes Apple's fairplayd the way its clients do (a Mach message to one of its services, so launchd starts it on IPC demand) and checks that
// what it does. The message has an ID that no routine has. On a Mac (26B131) neither service answers such a message (timed out, 0x10004003),
// so no answer is normal; the point is the start on IPC demand, after which fairplayd stays up and holds a FairPlayIOKit user client.
//   clang -arch arm64 -mmacosx-version-min=11.0 -O1 -o fpclient fpclient.c; codesign -f -s - fpclient
// usage: fpclient [SERVICE ...]   (default com.apple.fpsd com.apple.fairplayd); exit 0 if every look-up worked
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <mach/mig.h>
#include <stdio.h>

int main(int argc, char **argv)
{
	const char *def[] = {"com.apple.fpsd", "com.apple.fairplayd"};
	const char **names = argc > 1 ? (const char **)argv + 1 : def;
	int count = argc > 1 ? argc - 1 : 2, bad = 0;
	for (int i = 0; i < count; i++) {
		mach_port_t service = MACH_PORT_NULL, reply = MACH_PORT_NULL;
		kern_return_t kr = bootstrap_look_up(bootstrap_port, names[i], &service);
		if (kr != KERN_SUCCESS) { printf("%s: look-up failed: %d\n", names[i], kr); bad++; continue; }
		reply = mig_get_reply_port();      // a real reply port: a plain receive right is a guard violation (REQUIRE_REPLY_PORT_SEMANTICS)
		struct { mach_msg_header_t h; char pad[1024]; } m = {0};
		m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
		m.h.msgh_size = sizeof(mach_msg_header_t); m.h.msgh_remote_port = service; m.h.msgh_local_port = reply; m.h.msgh_id = 0x7f3d0001;
		kr = mach_msg(&m.h, MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT, m.h.msgh_size, sizeof(m), reply, 5000, 10000);
		if (kr != KERN_SUCCESS) { printf("%s: no answer: %#x\n", names[i], kr); }
		else {
			int ret = m.h.msgh_size >= sizeof(mig_reply_error_t) ? ((mig_reply_error_t *)&m)->RetCode : 0;
			printf("%s: answered: id %d, %u bytes, return code %d%s\n", names[i], m.h.msgh_id, m.h.msgh_size, ret, ret == MIG_BAD_ID ? " (MIG_BAD_ID)" : "");
		}
		mach_port_deallocate(mach_task_self(), service);
	}
	return bad != 0;
}
