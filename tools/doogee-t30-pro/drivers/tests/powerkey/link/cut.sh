# SPDX-License-Identifier: BSD-2-Clause-Patent
# cut.sh T30Battery.cpp > powerkey.inc   the power button's part of T30Battery.cpp, as it stands there, for link/test.cpp
sed -n '/^\/\/ ---- the power button ----$/,/^void T30Battery::run()$/p' "$1" | sed '$d'
