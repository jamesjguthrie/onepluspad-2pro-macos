#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run the test payload of this boot, if the boot image carries one: a tar on the boot image's disk (T30RamDisk), holding run.sh.
# The payload's programs are in the boot image's trust cache. Output goes to the console (and the USB log).
D=$(/usr/sbin/ioreg -r -c T30RamDisk -l 2>/dev/null | /usr/bin/sed -n 's/.*"BSD Name" = "\(disk[0-9]*\)".*/\1/p' | /usr/bin/head -1)
if [ -z "$D" ]; then echo "T30PAY| no boot image disk: nothing to run"; exit 0; fi
P=/private/var/t30pay
/bin/rm -rf $P; /bin/mkdir -p $P
# whole blocks of the raw disk (4 KiB): bsdtar's own 10 KiB reads are refused there; it finds the xz itself
/bin/dd if=/dev/r$D bs=1048576 2>/dev/null | /usr/bin/tar -xf - -C $P 2>/tmp/t30pay.err
if [ ! -f $P/run.sh ]; then echo "T30PAY| $D holds no payload ($(/usr/bin/head -c 300 /tmp/t30pay.err))"; exit 0; fi
echo "T30PAY| payload from $D: $(/bin/cat $P/NAME 2>/dev/null)"
cd $P && /bin/sh ./run.sh 2>&1
echo "T30PAY| payload done, exit $?"
