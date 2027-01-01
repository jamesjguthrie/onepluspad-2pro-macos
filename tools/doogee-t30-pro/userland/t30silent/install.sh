#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# install.sh [remove]   the silent output on the tablet over the USB command line; restarts only coreaudiod. No image, no restart.
set -e; cd "$(dirname "$0")/../.."; U="python3 tools/usb-shell.py -t 40"; D=/Library/Audio/Plug-Ins/HAL
[ "${1:-}" = remove ] && { $U "rm -rf $D/T30Silent.driver; launchctl kickstart -k system/com.apple.audio.coreaudiod; echo removed" < /dev/null; exit; }
O=build/t30silent; B=$O/T30Silent.driver/Contents/MacOS/T30Silent; S=userland/t30silent/t30silent.c; F="-bundle -mmacosx-version-min=14.0 -O2 -fvisibility=hidden $S -framework CoreFoundation -framework CoreAudio"
clang -arch arm64 -mcpu=cortex-a55 $F -o $O/a; clang -arch arm64e -mcpu=cortex-a55+pauth $F -o $O/e
codesign --remove-signature $O/e; python3 userland/t30vt/plain.py $O/e      # the arm64e half as the VideoToolbox plug-in: nothing left for the kernel to rewrite
lipo -create $O/a $O/e -output $B; codesign -f -s - $O/T30Silent.driver; COPYFILE_DISABLE=1 tar -C $O --no-xattrs -cf $O/t30silent.tar T30Silent.driver
python3 tools/usb-push.py $O/t30silent.tar /private/var/tmp/t30silent.tar < /dev/null | tail -1
$U "cd /private/var/tmp && rm -rf t30silent.new && mkdir t30silent.new && tar xf t30silent.tar -C t30silent.new && codesign --verify --strict t30silent.new/T30Silent.driver && chown -R root:wheel t30silent.new && rm -rf $D/T30Silent.driver && mv t30silent.new/T30Silent.driver $D/ && rm -rf t30silent.new t30silent.tar && launchctl kickstart -k system/com.apple.audio.coreaudiod; echo rc \$?" < /dev/null
