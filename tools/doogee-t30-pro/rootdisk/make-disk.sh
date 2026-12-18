#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Make an APFS root disk and its trust cache OUT.img.tc (macOS only, no sudo). usage: make-disk.sh LAUNCHD OUT.img [SIZE] [TREE] [CACHE.pack]
# VOLUMES=1 adds macOS's Data, Preboot, VM, xART and Hardware volumes in two containers, for a disk that Apple's boot tasks accept (drivers/T30RamDisk);
# DATA=FOLDER goes into the Data volume. OWN="PROGRAM ...": more programs of our own to trust.
# TREE: folder whose contents go into the disk. CACHE.pack: from userland/pick.py. Everything on the disk belongs to root.
set -eu
H=$(cd "$(dirname "$0")" && pwd); L=$1 O=$2 S=${3:-24m} X=${4:-} C=${5:-}; T=$(mktemp -d)
trap 'hdiutil detach "$T/m" -quiet 2>/dev/null || true; rm -rf "$T"' EXIT
hdiutil create -quiet -size "$S" -fs "Case-sensitive APFS" -volname T30Root -layout NONE "$T/d.dmg"
mkdir "$T/m"; hdiutil attach -quiet -nobrowse -owners on -mountpoint "$T/m" "$T/d.dmg"
mkdir -p "$T"/m/{sbin,bin,dev,etc,tmp,var,private,System/Library,usr/lib,usr/bin,Volumes}
cp "$L" "$T/m/sbin/launchd"; chmod 755 "$T/m/sbin/launchd"
[ -z "$X" ] || ditto --norsrc --noqtn "$X" "$T/m"
[ -z "$C" ] || python3 "$H/unpack-cache.py" "$C" "$T/m/System/Cryptexes/OS/System/Library/dyld"
if [ -n "${VOLUMES:-}" ]; then
  mkdir -p "$T"/m/System/Volumes/{Data,Preboot,VM,xarts,Update,Hardware,iSCPreboot} "$T"/m/usr/share
  for d in etc tmp var; do rmdir "$T/m/$d"; ln -s "private/$d" "$T/m/$d"; done
  for d in private Users Library Volumes Applications; do mkdir -p "$T/m/$d"; printf '/%s\t%s\n' $d $d; chflags opaque "$T/m/$d"
    xattr -wx com.apple.fs.firmlinX "$(printf '%s\0' $d | xxd -p)" "$T/m/$d"; done > "$T/m/usr/share/firmlinks"
fi
rm -rf "$T/m/.fseventsd"; df -k "$T/m" | tail -1
# As on an installed macOS, what belongs to the system is "restricted" (root-owner.py turns nodump into that). launchd treats a service as
# Apple's, and AMFI lets Apple's services start, only if the service's file is. Not: mount points, firmlinks, usr/local and our own org.t30 services.
[ -z "${VOLUMES:-}" ] || (cd "$T/m"; find System usr bin sbin \( -path System/Volumes/\* -o -path usr/local -o -name org.t30.\* \) -prune -o ! -flags +opaque -print0 | xargs -0 chflags -h nodump)
hdiutil detach -quiet "$T/m"
if [ -n "${VOLUMES:-}" ]; then
  hdiutil create -quiet -size 16m -fs APFS -volname xART -layout NONE "$T/i.dmg"
  add() {   # IMAGE VOLUME...: more volumes; leaves the image attached as $D with the container $N
    python3 "$H/volume-fields.py" "$1"; hdiutil attach -nobrowse -nomount "$1" 2>/dev/null > "$T/att"; shift
    D=$(awk 'NR==1{print $1}' "$T/att"); N=$(awk '/EF57347C/{print $1}' "$T/att")
    diskutil info "$D" | grep -q 'Media Name: *Disk Image' && [ -n "$N" ] || { echo "not our disk image: $D"; exit 1; }
    for v; do diskutil quiet apfs addVolume "${N#/dev/}" APFS "$v" -nomount || { hdiutil detach -quiet "$D"; echo "volume $v failed"; exit 1; }; done; }
  add "$T/i.dmg" Hardware; hdiutil detach -quiet "$D"; add "$T/d.dmg" Data Preboot VM
  mkdir "$T/data"; diskutil quiet mount nobrowse -mountPoint "$T/data" "${N}s2"
  mkdir -p "$T"/data/{Users,Library,Volumes,Applications} "$T"/data/private/{etc,tmp} "$T"/data/private/var/{db,log,run,tmp,folders,empty,root,vm,audit}
  chmod 1777 "$T"/data/private/tmp "$T"/data/private/var/tmp; [ -z "${DATA:-}" ] || ditto --norsrc --noqtn "$DATA" "$T/data"
  rm -rf "$T/data/.fseventsd"; diskutil quiet unmount "$T/data"
  hdiutil detach -quiet "$D"
fi
hdiutil convert -quiet "$T/d.dmg" -format UDTO -o "$T/r"; mv "$T/r.cdr" "$O"
[ -z "${VOLUMES:-}" ] || python3 "$H/volume-fields.py" "$O" T30Root=S Data=D Preboot=B VM=V
python3 "$H/root-owner.py" "$O" "$(id -u)" "$(id -g)"
if [ -n "${VOLUMES:-}" ]; then
  hdiutil convert -quiet "$T/i.dmg" -format UDTO -o "$T/i"; python3 "$H/volume-fields.py" "$T/i.cdr" xART=X Hardware=H
  mv "$O" "$T/main.img"; python3 "$H/gpt.py" "$T/i.cdr" "$T/main.img" "$O"
fi
python3 "$H/trustcache.py" "$O.tc" "$L" ${OWN:-}; ls -l "$O" "$O.tc"
