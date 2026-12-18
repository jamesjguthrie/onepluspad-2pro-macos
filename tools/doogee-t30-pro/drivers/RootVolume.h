// SPDX-License-Identifier: BSD-2-Clause-Patent
// With rd=uuid the kernel waits for a "boot-uuid-media" resource. APFS gives it for containers with an index of their volume groups, which a
// disk made by rootdisk/make-disk.sh lacks; so the driver of the disk names the volume with the UUID of boot-uuid= itself.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBSD.h>
#include <pexpert/pexpert.h>

static void nameRoot(void *, wait_result_t)
{
  char wanted[64];
  if (!PE_parse_boot_argn("boot-uuid", wanted, sizeof(wanted))) return;
  OSString *uuid = OSString::withCString(wanted);
  OSDictionary *matching = IOService::serviceMatching("IOMedia"), *properties = OSDictionary::withCapacity(1);
  if (uuid && matching && properties && properties->setObject("UUID", uuid) && matching->setObject(kIOPropertyMatchKey, properties)) {
    if (IOService *volume = IOService::waitForMatchingService(matching)) {
      while (!volume->getProperty(kIOBSDNameKey)) IOSleep(10);     // set by the volume's BSD client, and what the kernel reads next
      IOLog("T30: root volume %s\n", wanted);
      IOService::publishResource("boot-uuid-media", volume);
      volume->release();
    }
  }
  OSSafeReleaseNULL(uuid); OSSafeReleaseNULL(matching); OSSafeReleaseNULL(properties);
}
