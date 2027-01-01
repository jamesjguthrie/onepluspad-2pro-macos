# SPDX-License-Identifier: BSD-2-Clause-Patent
# cut.sh DRIVER.h > light.inc   T30LightDriver.h's text for the tests: without the kernel's includes, a few looks inside, and the register accesses atomic (the panic path has no lock)
sed '/^#include </d' "$1" | sed 's/^private:$/    void t30_test_hold(bool on) { if (on) IOLockLock(lock); else IOLockUnlock(lock); }\
    uint32_t t30_test_late() { IOLockLock(lock); const uint32_t n = light.late; IOLockUnlock(lock); return n; }\
    bool t30_test_mapped() { return light.block.io.page[0]; }\
private:/; s/return \*word(a);/return __atomic_load_n(word(a), __ATOMIC_ACQUIRE);/; s/\*word(a) = v;/__atomic_store_n(word(a), v, __ATOMIC_RELEASE);/'
