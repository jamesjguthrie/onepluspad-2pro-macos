// SPDX-License-Identifier: BSD-2-Clause-Patent
// Instead of upstream's Qualcomm header: what WifiApple80211.h needs of it. The list is as long as T30WlanStation.h's.
#pragma once
#include <stddef.h>
#include <stdint.h>
namespace sm8750wifi {
constexpr unsigned kScanEntriesMax = 64, kSsidMax = 32;
constexpr uint32_t kScanNamesMax = 9, kDot11ElementRsnxe = 244;
}
