<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# macOS on the Doogee T30 Pro

An experiment to run macOS directly on the Doogee T30 Pro, an Android tablet with a MediaTek Helio G99 (MT6789).

> **There is nothing to install, and nothing here is ready for daily use.** The tablet starts Apple's complete macOS from its own storage and logs in to the desktop, drawn by the GPU. Touch with two-finger scrolling, the keyboard case, Wi-Fi, the speakers, the power button, video decoding in hardware and charging work. Moving a large window runs at about 51 frames a second, or about 58 with a bigger picture size; the panel can show 58.7. There is no Bluetooth, no camera and no real sleep, and some faults are open. Running it **replaces Android** in the tablet's data partition. Everything has been tried on one tablet only, and a wrong step can leave a tablet unable to start.

**This is a fork of [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)**, which runs macOS on the OnePlus Pad 2 Pro. That project did the groundwork this one stands on: the XNU patches for non-Apple hardware, the kernel build and the kernel collection linker. This fork branched off at its v0.10.3. Its own README is kept in [English](docs/oneplus-pad-2-pro/README.en.md) and [Chinese](docs/oneplus-pad-2-pro/README.md). **Never flash its images to a Doogee**, and please do not report Doogee problems to that project.

[Status](#status) · [Desktop speed](#desktop-speed) · [Video decoding](#video-decoding) · [Milestones](#milestones) · [Known issues](#known-issues) · [How it works](#how-it-works) · [Building](#building) · [Licensing](#licensing)

## Status

As of 1 January 2027, with macOS 27.3 (build 26C5035r) and XNU 12377.121.6:

| What | In the emulator (QEMU) | On the tablet |
| --- | --- | --- |
| XNU with Apple's own kernel extensions | ✅ | ✅ |
| All eight CPUs (six Cortex-A55, two Cortex-A76) | ✅ 8 CPUs | ✅ |
| All 8 GiB of RAM | ✅ | ✅ `hw.memsize` 8196390912; memory test: 6656 MiB, 10 passes, no errors |
| Starts from the tablet's own storage (our UFS driver, reading and writing) | ✅ | ✅ 228 GiB APFS disk in `userdata` |
| `launchd` in normal mode, 13 of 19 optional start-up tasks | ✅ 8 of 8 starts | ✅ |
| `syslogd`, `notifyd`, `logd`, `configd`, `opendirectoryd`, `taskgated` | ✅ 8 of 8 starts each | ✅ Their tests pass |
| Live kernel log and a root command line over USB | ✅ | ✅ |
| Restart into the bootloader's fastboot from macOS | ✅ | ✅ |
| Storage driver uses the interrupt instead of polling | ✅ | ✅ One-hour write test clean |
| Storage flushed at shutdown | ✅ | ✅ |
| Storage chip powered down after that flush | ✅ | ✅ |
| Storage recovers from a failed command (tested with injected faults) | ✅ | ✅ |
| A panic's text is saved and printed at the next start | ✅ | ✅ |
| Touch screen: our I2C driver, read by interrupt | Input device only, with made-up touches | ✅ One finger moves the pointer, taps and drags; two fingers scroll, with a flick that runs out; a two-finger tap is a right click. The driver makes the scrolling itself: macOS does not get the fingers as multi-touch |
| macOS's full system volume (Apple's 27.3 system, Preboot and Data volumes) from `userdata` | ✅ | ✅ Logs in by itself to a local account; Finder, Dock and System Settings run; root command line over USB |
| Display: the bootloader's framebuffer as a macOS display (the OnePlus project's `NativeGopDisplay`), turned to landscape | ✅ | ✅ Two frame buffers, shown in turn |
| Turning each frame for the portrait panel with the chip's picture unit (MediaTek calls it MDP): our driver `T30Mdp` | Against a model of the unit | ✅ 2560x1600 in 7.0 ms, right to the pixel, beside the GPU's own work; the GPU or the CPU does it if the unit cannot. It can also enlarge a 1920x1200 picture to the panel |
| GPU (Mali-G57 MC2) at 1003 MHz: our kernel driver `T30Mali` | ❌ No GPU in QEMU | ✅ 13 of 13 self-tests; address spaces, buffers, job submission, fences, fault recovery, memory shared with the CPU. One fault is open, see [Known issues](#known-issues) |
| Vulkan: Mesa's PanVK, extended for this GPU generation (Valhall v9) and for macOS | ❌ | ✅ Reports Vulkan 1.3 by Mesa's own rule. Not certified: the parts of the Khronos conformance tests run so far pass, except one timestamp test that fails only after certain others |
| Metal: the OnePlus project's Metal-to-Vulkan translator on top of that, as the plugin `T30MaliMetal` | ❌ | ✅ Used by `WindowServer`, the apps and Safari |
| **Video decoder: HEVC (H.265) and H.264 in hardware**, 8 and 10 bits, up to 4096x2160, through VideoToolbox, Safari included | Driver starts; no decoder hardware in QEMU | ✅ See [Video decoding](#video-decoding) |
| A built-in network interface `en0` (no hardware behind it), which `WindowServer` waits for | ✅ | ✅ |
| Battery and charger (MT6375): readings, input and charge current from what the USB-C port offers, charge LED, fuel gauge, a battery for macOS | Made-up readings, no fuel gauge | ✅ Charges under macOS to 4.4 V and stops as Android does; LED red while charging, green when full. The percentage follows the gauge's charge counter and stays put when a cable is pulled |
| Clocks: the date survives a restart (MT6366), and macOS sees the 24 MHz time base it expects | Made-up date | ✅ |
| CPU clocks: both core types at full speed (2.0 and 2.2 GHz) | ❌ | ✅ |
| Desktop | ❌ | ✅ Works; see [Desktop speed](#desktop-speed) |
| Key store: the OnePlus project's software `AppleKeyStore`, with key material of the tablet's own | ✅ Its host tests and 38 checks on each core type | ✅ The automatic login unlocks it, the lock screen locks it and the password unlocks it; Game Center's service runs |
| Wi-Fi (the radio built into the MT6789): our driver `T30Conn` | Starts; no radio in QEMU | ✅ WPA2 on 2.4 and 5 GHz. Starts and reconnects by itself, with macOS's own Wi-Fi menu and System Settings. Does not change access points when you walk away |
| Speakers: our driver `T30Audio` | Starts; no sound hardware in QEMU | ✅ Stereo, on by itself after each start. Headphones are not detected yet |
| Keyboard case: keyboard and trackpad | Apple's event driver takes made-up devices | ✅ Since 1 January; also while charging, not with a computer on the cable |
| Power button and backlight | Driver starts only | ✅ Locks the tablet and switches the display and its light off; the button or a tap wakes it. No brightness control |
| Safari | Instruction tests only | ✅ Opens real web pages without crashing, draws with the GPU and decodes video in hardware |
| Full-screen 1080p60 video | ❌ | ✅ About 58 pictures a second, the panel's limit |
| Swap | Not tried | ✅ One test: 888 MB written out, 418 MB read back, no errors |
| Bluetooth, cameras, system sleep | ❌ | ❌ Not started; system sleep is refused on purpose |

Emulator results are split between an emulated Cortex-A55 and Cortex-A76, the two core types in the Helio G99. Apple's programs run unmodified and code signature checks stay on. Most tablet results come from a few starts.

**The code behind these results is in the repository**, under [`tools/doogee-t30-pro/`](tools/doogee-t30-pro/), except for a few parts that belong to others and are not ours to publish: the tablet's firmware, a table with the amplifiers' settings, and recordings of the vendor's video library. Without the amplifiers' table the sound driver builds but stays silent. It is the code as it runs here, not yet a build kit: see [Building](#building).

### Desktop speed

A test program moves a window while the display driver counts the frames it shows. The panel can show 58.7 a second.

| | What changed | Frames a second |
| --- | --- | --- |
| 24 December | Start: the CPU turns and copies each frame (19 ms) | 27 |
| 24 December | The GPU turns it (5 ms), into one of two buffers | 33 |
| 25 December | The picture unit turns it; Core Animation starts a frame without waiting for the next refresh; the Metal driver is built with a profile of its own work | 36 to 37 |
| 25 December | `WindowServer` hands over a frame before it is fully translated for the GPU, and the threads that share a GPU connection no longer wait for one lock | 43 to 55 |
| 26 December | The Metal driver copies only the parts of a texture that changed, for the blur behind the Dock | 50 to 57 |
| 28 December | The Metal driver needs about half the processor time for a desktop frame, and the GPU works on the next pass before the last one has ended. Measured with a large see-through window, a harder scene than the rows above | 50 to 51 at normal size, about 58 at the bigger picture size |
| 28 December | The GPU draws only the tiles that a pass touches (no clear gain in this scene) | 51 at normal size, 58 to 59 at the bigger picture size |

The open windows and the test program were not the same each time, so the table shows the direction rather than the worth of each step. "Normal size" is 1280x800 points, drawn with all of the panel's 2560x1600 pixels. "Bigger" is 960x600 points, drawn with 1920x1200 pixels and enlarged by the picture unit. The goal is reached there, and missed by 13 % at normal size. After a restart the enlarging has to be switched on by hand.

The last two rows hold for one scene: a window dragged by the program, Chess in front, a still wallpaper and no on-screen keyboard. With that keyboard under the window it was 38 to 41 at normal size and 54 at the bigger one (28 December, before the last step). Dragging by finger was last measured before the last two rows, at about 46. The figures have not been measured again since. One part of the 28 December work, the early start of the next pass, was switched off on 30 December while a GPU fault was being looked for, which was put at 1 to 2 frames a second. Whether the later change to a 24 MHz time base costs any is not settled.

What is left at normal size is work for the GPU's pixels: it is busy for nearly the whole frame, and most of that goes into large windows that let the ones behind show through. The GPU has run at 1003 instead of 990 MHz since 31 December, the highest step that this tablet's own Android uses, without a measurable gain.

**Full-screen video.** A 1080p60 video on YouTube, full screen, runs at about 58 pictures a second (31 December; 51 to 56 before). Of 360 pictures in 6 seconds mostly 8 or 9 are dropped, and about 8 must be, because the panel is slower than the video. The gain came from cheaper code for one function in the GPU's shaders. YouTube's Ambient mode was off.

**Safari.** On our own test page a click showed its result after 18 ms instead of 85 once Safari drew with the GPU (30 December).

The programs behind these figures are in [`userland/`](tools/doogee-t30-pro/userland/): `t30move` moves the window or holds it in chosen places, `t30wins` lists what is on the screen, `t30mode` changes the picture size, `cabench` measures the Metal driver alone.

### Video decoding

The Helio G99 has a video decoder, and macOS has no driver for it. Ours, [`T30Vdec`](tools/doogee-t30-pro/drivers/T30Vdec.cpp), runs it with our own code: it reads the video's headers ([`T30Hevc.h`](tools/doogee-t30-pro/drivers/T30Hevc.h), [`T30H264.h`](tools/doogee-t30-pro/drivers/T30H264.h)), works out the decoder's registers ([`T30HevcHw.h`](tools/doogee-t30-pro/drivers/T30HevcHw.h), [`T30H264Hw.h`](tools/doogee-t30-pro/drivers/T30H264Hw.h)), and shares the decoder between up to eight programs. A plug-in for VideoToolbox ([`userland/t30vt`](tools/doogee-t30-pro/userland/t30vt/)) offers it to every program: macOS plays the animated wallpaper with it, QuickLook and `avconvert` read MP4 files with it, and Safari has used it since 30 December.

Measured on the tablet with a 2848x1600, 10-bit HEVC video and the display off:

| | Hardware | Apple's software decoder |
| --- | --- | --- |
| Fastest, pictures a second | 69 | 59 |
| Processor time at 30 pictures a second (100 % = one core) | 46 % | 160 % (measured a day earlier) |

Test streams (the official conformance streams of both formats and our own) were compared picture by picture with ffmpeg:

- **H.264.** Through VideoToolbox, 229 of 247 streams played in hardware, and all of their 18,698 pictures are identical. Three more stop partway, at parts that the driver refuses. The other 15 went to Apple's software decoder, which could play one of them. Those 18 use 4:2:2 colour, slice groups or switching pictures, or are too small for the driver.
- **HEVC.** Straight from the decoder, 258 of 266 streams are identical, and the other 8, which ffmpeg shows differently, are right by the checksums inside the streams. Through VideoToolbox, 264 of 270 streams played in hardware. The other six are outside the driver's limits, and macOS played them in software.
- **Long runs.** 1.2 million H.264 pictures without a hang, and one stream of 67,000 pictures, all identical.
- **A fault of the chip.** In interlaced H.264 whose lower field comes first, the decoder works out wrong distances between pictures. The driver gives it numbers that make up for that.
- **Limits.** HEVC Main and Main 10. H.264 with 8 or 10 bits and 4:2:0 colour, also interlaced, without slice groups. A stream that changes its picture size in the middle loses that part. The driver polls the decoder instead of using its interrupt. Turning the decoder's tiles into rows still takes much of the processor time above; the GPU could do it.
- **Left out of this repository:** recordings of the register steps that the vendor's library makes for three small clips, used only by the driver's self-tests 3 to 6. Stand-ins take their place, and the driver then refuses those tests.

## Milestones

| | Milestone | Published here |
| :---: | --- | :---: |
| ✅ | **Survey and access**: identify the hardware, unlock the bootloader, read the partitions for backup ([survey](docs/doogee-t30-pro/SURVEY.md)) | Yes |
| ✅ | **First code**: our own test program starts from `boot_a` and draws on the screen | Yes |
| ✅ | **First XNU start**: Apple's kernel, built without pointer authentication, starts on the tablet ([build](docs/doogee-t30-pro/BUILD.md)) | Yes |
| ✅ | **Kernel extensions**: Apple's extensions, rewritten for these cores, start and pass `corecrypto`'s self-tests | Yes |
| ✅ | **Root disk**: APFS memory disk, and a clean restart | Yes |
| ✅ | **Apple's programs**: command-line tools with the shared cache | Yes |
| ✅ | **`launchd`** in normal mode, with most start-up tasks | Yes |
| ✅ | **First services**: `syslogd`, `notifyd`, `logd`, `configd`, `opendirectoryd`, `taskgated` | Yes |
| ✅ | **All eight cores**, after removing a race in the kernel's instruction rewriting | Yes |
| ✅ | **Internal storage**: a UFS driver; macOS starts from `userdata` and is the tablet's default start | Yes |
| ✅ | **USB**: a live log and a root command line, as USB serial ports | Yes |
| ✅ | **Storage safety**: flush at shutdown and at a panic, power-down of the chip, recovery from storage errors, the storage interrupt | Yes |
| ✅ | **All 8 GiB of RAM**: the loader hands macOS the memory below the kernel's range as well | Yes |
| ✅ | **Touch screen**: a driver for the FocalTech controller on the MediaTek I2C bus, with its interrupt, as a macOS multi-touch input device | Yes |
| ✅ | **Full system**: Apple's complete macOS system volume in `userdata`, starting its services as far as `loginwindow` | Yes |
| ✅ | **Desktop on the GPU**: the Mali-G57 kernel driver, PanVK, and Metal on top of Vulkan as the OnePlus project does for its Adreno | Yes |
| ✅ | **Battery, charging, clock**: charger, fuel gauge, charge LED, real-time clock, full CPU and GPU speed | Yes |
| ✅ | **HEVC video in hardware**, for every program through VideoToolbox | Yes |
| ✅ | **H.264 video in hardware**, for every program through VideoToolbox | Yes |
| ✅ | **Key store**: macOS's key service in software, so that programs can ask whether the tablet is unlocked | Yes |
| ✅ | **Frames turned in hardware**: the chip's picture unit writes them into the panel's memory, instead of the CPU | Yes |
| ✅ | **Two-finger scrolling** and right click on the touch screen | Yes |
| ✅ | **Wi-Fi**: a driver for the MT6789's own radio, a service that keeps it connected, and macOS's Wi-Fi menu | Yes, without the firmware |
| ✅ | **Safari**: the missing instructions emulated, drawing on the GPU, video from the hardware decoder | Yes |
| ✅ | **Speakers**: stereo sound, on by itself after each start | Yes, without the amplifiers' table |
| ✅ | **Full-screen 1080p60 video** at the panel's limit | Yes |
| ✅ | **Power button**: locks the tablet, display and backlight off | Yes |
| ✅ | **Keyboard case**: keyboard and trackpad, also while charging | Yes |
| ⬜ | **A smooth desktop**: the panel's 58.7 frames a second, also with large see-through windows. Reached at the bigger picture size, 51 at normal size | |
| ⬜ | **Wi-Fi that changes access points** when the tablet moves | |
| ⬜ | **Headphones**: notice the plug and switch the speakers off | |
| ⬜ | **Remaining hardware**: brightness, Bluetooth, cameras and real sleep | |

There are no dates: this is a spare-time experiment and any of the open steps may turn out not to work.

## Known issues

**Read this before trying anything**

- **Android is replaced.** macOS takes the whole `userdata` partition and slot a becomes the default start; slot b is made unbootable, because Android would format `userdata` and erase macOS. Getting Android back needs fastboot and your own backup of the tablet's partitions (`tools/flash/android-restore.sh`). The way into fastboot without a working system: from off, hold Volume Up and power, choose "Fastboot Mode" with Volume Up, confirm with Volume Down.
- **Do not plug in headphones.** The driver does not notice them yet, and they would get the full speaker signal.
- **The command line over USB has no password.** Anyone with a cable is root.
- **Holding the power button for about 10 seconds is a hard restart.** The power chip does it, not macOS, and work that is not saved is lost.
- **Wi-Fi is set up for the United Kingdom.** The channels and power limits in the driver are for that country. Elsewhere they may not be legal.
- **One tablet.** Nothing has been tried on a second T30 Pro or on other firmware.

**Open faults**

- **The GPU can fail and end the session.** Five times on 29 and 30 December the GPU read a wrong address while drawing the desktop. The first time the picture froze. Since then the tablet recovers by itself after some seconds, but at the login screen, and open programs are lost. The cause is not proved. A change of 30 December (separate memory for the GPU's second queue) is a likely repair: the failure records looked at since then show no new case, which is too short a time to call it fixed. A second fault was seen once on 30 December, in Safari's graphics process: the GPU read a buffer that had already been released. Released buffers are now kept until the GPU has finished with them. It did not come back in five test runs, which does not prove it is gone.
- **Wi-Fi does not change access points.** Carried to another room, the tablet kept an access point that was too weak to use and still said it was connected. Switching Wi-Fi off and on helps. A repair is written but has not run on the tablet.
- **The Wi-Fi menu goes away after a crash or a forced restart.** As a safeguard the next start shows Wi-Fi to macOS as Ethernet, until `t30wifi menu 2` and a restart bring the menu back. After a normal start it takes two to three minutes until Wi-Fi is connected.
- **Wi-Fi is basic.** WPA2 with a password only, one antenna stream and 20 MHz channels, none of the channels shared with radar. Speed has not been measured properly; 1.4 to 3.2 MB a second were seen. Not tested: losing the router for real, heat, and days of use.
- **The keyboard case and a computer exclude each other.** The chip has one USB controller. While the keyboard works there is no log and no command line over USB, and with a computer on the cable the keyboard is off. Plugging in a charger interrupts the keyboard for about 4 seconds.
- **The keyboard case is new.** Its everyday mode has been used for minutes, not days. Each time the case comes off or a computer is plugged in, macOS keeps one dead input device, so after about 60 times a restart is needed (calculated). Not tried yet: a restart with the keyboard on, and long use on battery. The case has no Command or Esc key: Home and End act as Command, and the key with the house as Esc. Closing the case does nothing, because it gives no signal.
- **No real sleep.** The power button switches off the display and its light, and macOS keeps running. System sleep is blocked, because by our reading of the code it would hang the tablet. How long the battery lasts has not been measured.
- **No brightness control.** The backlight is fully on or off.
- **The desktop is a little short of the panel's speed** at normal size. See [Desktop speed](#desktop-speed). For about ten minutes after a start macOS is busy in the background and everything is slower, and slower still after an update of the Metal driver, while shaders are compiled again.
- **The Calendar widget can be blank.** It loses its contents while a window has the focus and shows them again after a click on the desktop. The cause is not known.
- **Garbled text may not be gone everywhere.** Three faults in the graphics layers were found and repaired on 31 December: a thin line beside some characters, black icons, and short numbers and menu texts drawn from old memory. The tests for all three now pass. Whether the last repair covers every case is still being watched.
- **YouTube's Ambient mode costs a lot.** With it on, 13 to 49 % of the pictures of a 720p60 video were dropped; with it off, 4 %. Switch it off.
- **A 4K video and a video in Safari may not fit into the decoder's memory together.** The later one may then be decoded by the processor. AV1, VP9 and ProRes are always left to the processor, because the driver handles only HEVC and H.264; how well they play has not been measured.
- **Some instructions are still missing.** The kernel now emulates those that made web pages crash. A few that an M1 has and these cores lack are not covered (FCMLA, FCADD, FMLAL and SHA-512); Apple's maths libraries contain some of them.
- **Storage errors are repaired, but a repair may lose recent writes.** After a fatal error the driver restarts the controller and the chip (about 0.1 s on the tablet) and repeats the commands that were running. Writes that the chip still held in its own cache may be lost in that reset; the log says how many. After 8 repairs in one start the disk is given up. Real errors have not been seen yet: the tests inject them.
- **At a panic the driver asks the chip to flush its cache.** In QEMU, after a forced panic during writes, the disk checks clean and the next start passes every test, also with everything after the last flush thrown away. On the tablet a forced panic during writes came back after about 2 minutes with every test passing; files synced before the panic were all there, files still being written were gone (APFS went back to its last checkpoint). On the tablet the flush took about 1.6 ms. A watchdog restart without a panic does not flush, and neither does a forced restart with the power button.
- **Restart loop.** After a watchdog restart the tablet can restart every 25 seconds for about 13 minutes with a dark screen, then recover by itself. Orderly restarts go through PSCI and have not done this.
- **A panic's text is saved once.** The driver writes the last 60 KiB of the console to the saved log at the panic, and the next start prints it to the live log. On the tablet only the first save happens before the watchdog restart, so the text may end before the backtrace.
- **The memory test covers most, not all, of the RAM.** `t30-memtest` ([`rootdisk/tests/`](tools/doogee-t30-pro/rootdisk/tests/)) wires all free memory but about 540 MiB and checks it with eight patterns: 6656 MiB, 10 passes, no errors on the tablet. The memory already in use when it starts is not tested, and a fault would be reported by virtual address only.
- **New accounts depend on the key store.** An account made while it runs may get a software SecureToken, and may then not be able to log in on an image without it. The account that logs in by itself is marked `;DisabledTags;SecureToken` to prevent that. Making accounts has not been tried on the tablet; in the emulator, setting a password takes too long to finish.
- **One Vulkan conformance test fails** (a multiview timestamp query), but only when the whole list runs before it; alone it passes. The full conformance suite has not been run.
- **`en0` is a placeholder.** It has no hardware behind it and never has a link; Wi-Fi is `en1`. It exists because macOS's time-sync service (and `WindowServer` behind it) waits for a built-in network interface. Its address is a locally administered one, the same on every tablet.
- **`mobileactivationd` is stopped and retried every 10 seconds.** It needs Apple's activation identity, which only Apple hardware has. It is left that way on purpose: nothing here pretends to be an Apple device.
- **The hardware UUID is a placeholder**, the same for every tablet.
- **Early log messages can be unreadable.** If a short program logs while `logd_helper` is still starting, `log show` prints `<compose failure [UUID]>` until that program logs again. The cause is not known.
- **Slow cryptography.** `corecrypto` checks its own code, so its missing instructions are emulated one at a time. Its self-test takes about 13 seconds in the emulator.

**By design**

- **Switched off on this tablet by choice:** Siri and Apple Intelligence, to save processor time and memory, and the automatic download and installation of macOS updates. An update from Apple would not know this hardware. The update service itself must keep running: without it Safari opened no page.
- **Less protection than on a Mac.** These cores have no pointer authentication, and the instructions for it are removed or ignored. Do not use this for anything that needs to be secure.
- **The key store protects little.** There is no Secure Enclave. The keys are made from 32 random bytes in the boot image (`KEYSTORE_ID` for [`make-adt.py`](tools/doogee-t30-pro/board/make-adt.py)): whoever has that image can unwrap what macOS stored with them. Use your own bytes, keep them, and never pass on a boot image.
- **No App Store, and very likely no iCloud, iMessage or FaceTime.** Signing in to an Apple account fails with "An unknown error occurred" (1 January). Before it accepts a sign-in, Apple has the device set itself up as an Apple device, and the last step of that fails here. It probably needs an identity that only Apple's hardware has. Programs downloaded from elsewhere need no account.
- **FairPlay cannot work.** It needs keys that exist only inside Apple's chips. Its daemon and kernel extension load and do nothing useful.
- **Metal goes through Vulkan.** There is no native Metal driver for the Mali. `T30Mali` is a panfrost-style kernel driver, PanVK turns Vulkan into its jobs, and the OnePlus project's translator turns Metal into Vulkan. Our changes: [`mesa-main-patches`](tools/doogee-t30-pro/userland/panvk/mesa-main-patches/), [`m2v-patches`](tools/doogee-t30-pro/userland/t30metal/m2v-patches/) and [`frontend-patches`](tools/doogee-t30-pro/userland/t30metal/frontend-patches/).

## How it works

- **Kernel.** XNU is built from Apple's source for ARMv8.2 without pointer authentication, with the OnePlus project's patches as of its 0.10.3 and the 34 in [`kernel/patches`](tools/doogee-t30-pro/kernel/patches/), most of them our own and some taken from its later versions (each names its author). 0030, which only makes the log quieter, is probably not in the tablet's current kernel. The newest two, 0033 and 0034, emulate instructions that an M1 has and these cores lack: Safari's JavaScript engine uses them without asking, and every web page crashed.
- **Kernel extensions.** Apple's binaries are rewritten one instruction for one on the developer's own computer, following [ProjectMalum](https://github.com/Cam396/ProjectMalum). SHA-3 instructions, which have no single replacement, are moved into small stubs ([`collection/`](tools/doogee-t30-pro/collection/)).
- **Programs.** Apple's programs stay as they are. The kernel replaces or emulates pointer authentication, SHA-3 and some other instructions as it reaches them, using the OnePlus project's `arm64e-compat`. The full system has Apple's complete shared cache; the scripts for the earlier, smaller test disks, which held only the pages in use, are still in [`userland/`](tools/doogee-t30-pro/userland/).
- **Time.** The chip's counter runs at 13 MHz, but parts of macOS, the sound system among them, take 24 MHz for granted. The kernel scales the counter to 24 MHz. Before that, ten seconds of sound had 21 to 46 gaps; now there are none.
- **Our drivers** ([`drivers/`](tools/doogee-t30-pro/drivers/)): `T30Ufs` for the storage, written from the UFS standards and the tablet's own Linux module; `T30Usb` for the USB serial ports and the keyboard case; `T30RamDisk` for a memory disk; `T30Touch` for the touch screen and its scrolling; `T30Gpu` for the GPU's power and clock; `T30Mali` for the GPU's jobs; `T30Mdp` for the picture unit; `T30Battery` for the charger, battery, charge LED, clock and power button; `T30Cpufreq` for the CPU clocks; `T30Vdec` for the video decoder; `T30Conn` for the radio and Wi-Fi; `T30Audio` for the speakers; `T30Net` for the placeholder `en0`. From the OnePlus project: the key store ([`drivers/keystore/`](tools/doogee-t30-pro/drivers/keystore/), with one change), `NativeGopDisplay` (display, kept in [`drivers/gop/`](tools/doogee-t30-pro/drivers/gop/), with the backlight added here), the part that shows Wi-Fi to macOS ([`drivers/wifi80211/`](tools/doogee-t30-pro/drivers/wifi80211/), adapted) and its software AES service.
- **Wi-Fi.** The radio is part of the MT6789 and runs MediaTek's firmware, which is not in this repository: the driver reads it from files that you take from your own tablet. Nothing is sent before the radio is calibrated and the country's limits are set. A service ([`userland/t30wifi`](tools/doogee-t30-pro/userland/t30wifi/)) starts the radio about two minutes after macOS and keeps it connected; with the Wi-Fi menu on, macOS itself chooses the network.
- **Sound.** The driver feeds the chip's audio unit, the power chip's converter and four amplifiers, and limits the level to what was tried step by step on this tablet. A service ([`userland/t30sound`](tools/doogee-t30-pro/userland/t30sound/)) checks the parts silently after each start and then switches the sound on.
- **Keyboard case.** The case is a USB keyboard and mouse on the tablet's contact pins, and it shares the chip's only USB controller with the USB-C port. When a cable goes in, the driver gives the port to the cable for about 4 seconds: if a computer answers it keeps the port, otherwise it is a charger and the keyboard comes back. The 5 V for the case are cut by timers of their own if the service or the driver stops. The service is [`userland/t30case`](tools/doogee-t30-pro/userland/t30case/), the keys are set by [`userland/t30keys`](tools/doogee-t30-pro/userland/t30keys/), and the power button's helper is [`userland/t30powerkey`](tools/doogee-t30-pro/userland/t30powerkey/).
- **Signed files that are in use.** The kernel's replacement of pointer-authentication instructions also shows in the file's pages, so a file whose signature macOS checks again while it is loaded looks modified. [`plain.py`](tools/doogee-t30-pro/userland/t30vt/plain.py) replaces them before signing; VideoToolbox plug-ins need that.
- **Start-up.** A small loader takes the place of the Linux kernel in the tablet's own boot image, in `boot_a`. The system disk is in `userdata` ([`rootdisk/`](tools/doogee-t30-pro/rootdisk/)).
- **What does not carry over.** The Snapdragon drivers in this repository are for the OnePlus. Bluetooth, the cameras, brightness and real sleep would need MediaTek drivers of their own, and none has been started.

## Building

[BUILD.md](docs/doogee-t30-pro/BUILD.md) builds the first published kernel and runs it in QEMU. The later code is published as it runs on the developer's machines and is **not yet a build kit**: the scripts expect an x86_64 Linux build host with Docker and this repository's OnePlus build tree, a Mac for Apple's disk tools, and Apple's files that you obtain yourself. The tablet scripts in [`tools/flash/`](tools/doogee-t30-pro/tools/flash/) expect your own partition backup (`BACKUP=`). Read each script before running it.

Unlocking the bootloader erases the tablet, and a wrong write can make it unusable. Keep a verified backup of every partition before writing anything.

## Licensing

This section is a summary, not legal advice. The SPDX identifier in each file decides, the full texts are in [LICENSES/](LICENSES/), and third-party sources are listed in [NOTICE](NOTICE).

**Source code**

| Part | Licence |
| --- | --- |
| Original code of the OnePlus project, © 2026 yzddmr6 and contributors, and the Doogee code added here | [BSD-2-Clause-Patent](LICENSE) |
| Changes to XNU | [APSL-2.0](LICENSES/APSL-2.0.txt) |
| Code taken from Linux and VoodooInput (OnePlus drivers and tools); for the Doogee, the I2C timing in `T30Touch.cpp` and `T30Battery.cpp`, from Linux | [GPL-2.0-only](LICENSES/GPL-2.0-only.txt) |
| Some of the tools that make APFS disk images | [GPL-2.0-or-later](LICENSES/GPL-2.0-or-later.txt) |
| Mesa and Turnip patches, PanVK's among them; for the Doogee, part of `collection/armv82.py` (from ProjectMalum) and one CPU driver patch from Droid-VM | [MIT](LICENSES/MIT.txt) |
| Part of the Doogee's Wi-Fi driver (`T30WlanStation.h`), after an open MT6789 driver | [BSD-3-Clause-Clear](LICENSES/BSD-3-Clause-Clear.txt) |
| The Doogee's patches to metal2vulkan | [GPL-2.0-or-later](LICENSES/GPL-2.0-or-later.txt) or [LGPL-3.0-or-later](LICENSES/LGPL-3.0-or-later.txt) |
| The Doogee's patch to the Vulkan conformance tests | [Apache-2.0](LICENSES/Apache-2.0.txt) |
| The Doogee's VideoToolbox plug-in declarations, from WebKit | BSD-2-Clause, text in the file |
| Smaller third-party parts (network headers, a font and others) | APSL-1.1, OFL-1.1, MIT and BSD, see [NOTICE](NOTICE) |
| Photographs in `docs/images`, from the OnePlus project | [CC-BY-4.0](LICENSES/CC-BY-4.0.txt) |
| OnePlus and Qualcomm firmware in `firmware/vendor/` | Belongs to its owners. The OnePlus entry records origin only and **grants no rights**. Not used for the Doogee |

If you reuse this code, keep the copyright notices and licence texts. The APSL also requires you to publish the source of changes to XNU that you distribute.

**Share source, not builds.** A finished kernel collection, boot image or disk image contains Apple's files, and a Doogee boot image also contains parts of the tablet's own firmware. The OnePlus build also links GPL-2.0-only code with APSL code and Apple's binaries. Nobody here can license such a combination to you, so build it yourself and do not pass it on.

**Apple's software is not included, and its licence is a real limit.** You obtain macOS from Apple yourself. Apple's macOS licence grants its use on Apple-branded computers, and this tablet is not one. Rewriting Apple's kernel extensions may also conflict with its terms. An open-source licence on this repository does not change that. Read Apple's [licence](https://www.apple.com/legal/sla/) and the law where you live, and decide for yourself.

**No affiliation.** This project is not connected with or endorsed by Apple, Doogee, MediaTek, OnePlus, Qualcomm or the original project's authors. macOS is a trademark of Apple Inc.; other names belong to their owners.

**No warranty.** Everything is provided as is. You alone carry the risk of data loss, a damaged tablet or a lost warranty.

## Credits

- [yzddmr6 and contributors](https://github.com/yzddmr6/onepluspad-2pro-macos), for the OnePlus Pad 2 Pro project this is built on, and through it UniXNU, Leo Zhang's UniXNU-xiaomipad8pro, Droid-VM, Mesa and the others in [NOTICE](NOTICE)
- [ProjectMalum](https://github.com/Cam396/ProjectMalum) by cam396 (MIT), for the method and most of the instruction table used to rewrite kernel extensions
- [HelioDarwin](https://github.com/squeeeezy/HelioDarwin) and the mainline Linux work on MT6789, as references for MediaTek hardware; HelioDarwin's storage driver showed what to copy and what to avoid (no code was taken from it)
- The open Linux driver for the MT6789's Wi-Fi by damnms (linux-mainline-yunluo), built on mt76: the Wi-Fi commands, channel plans and power limits here follow it
- [Mesa](https://mesa3d.org) and its panfrost developers; Ashley Smith's and Erik Faye-Lund's first work on Vulkan for the Mali-G57 (merge request !40244) is what the PanVK port here grew from
- [ffmpeg](https://ffmpeg.org) and [x265](https://www.videolan.org/developers/x265.html), to make and check test streams, and [WebKit](https://webkit.org), whose published declarations describe VideoToolbox's plug-in interface
- [Droid-VM](https://github.com/Droid-VM/macOS-DroidVM), for the fix that lets the other CPUs start
