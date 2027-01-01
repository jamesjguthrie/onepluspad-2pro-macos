// SPDX-License-Identifier: BSD-2-Clause-Patent
// T30VdecWho.h   the programs besides root that may use the video decoder, by an entitlement that only Apple can give (macOS does not start a program that
// signs itself with one of these). No kernel headers: work/metal87/vdec/who-host.cpp tests it on a computer.
//   VTDecoderXPCService      VideoToolbox's decoder service (HEVC, and H.264 for ordinary programs)
//   com.apple.WebKit.GPU     Safari's graphics process, which decodes H.264 within itself. Its name's first 16 characters are those of WebKit's other
//                            processes too, and they share most entitlements (client-sandboxed-decoder: WebContent as well): the one here is its alone.
#pragma once
#include <string.h>
namespace t30vdec {
struct Program { const char *name, *entitlement; bool web; };      // name: 16 characters, as the kernel compares them for the sandbox's grant
constexpr Program kPrograms[] = { { "VTDecoderXPCServ", "com.apple.private.codec-registry", false }, { "com.apple.WebKit", "com.apple.rootless.storage.WebKitGPUSandbox", true } };
constexpr unsigned kProgramCount = sizeof(kPrograms) / sizeof(*kPrograms);

// May a program with these entitlements open the decoder? has(entitlement): does it have it
template <class Has> bool mayOpen(bool web, Has has) { for (const Program &p : kPrograms) if ((web || !p.web) && has(p.entitlement)) return true; return false; }
// Which program skips the sandbox's verdict, or kProgramCount: name AND entitlement, since for a web process that verdict is the first of only two guards
template <class Has> unsigned skipsSandbox(const char *name, bool web, Has has)
{
  for (unsigned i = 0; i < kProgramCount; i++) if ((web || !kPrograms[i].web) && !strncmp(name, kPrograms[i].name, 16) && has(kPrograms[i].entitlement)) return i;
  return kProgramCount;
}
}
