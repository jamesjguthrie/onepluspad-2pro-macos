<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 架构

[English](ARCHITECTURE.en.md)

本页讲原理：平板怎样从原厂引导程序走到 macOS 桌面，电脑上的构建和安装为什么这样做，以及代码放在哪里。操作步骤见[安装、升级与恢复](INSTALL.md)和[构建](BUILD.md)。

```text
电脑（x86_64 Linux）
│  输入：Apple 服务器上 macOS 27.3（26C62）恢复镜像的成员；
│        预构建模式下加 Release 的预构建包，源码构建时加 SDK、KDK 和本仓源码
│
├─▶ tools/build    在本地组装安装包（只供自用，不可分发）
└─▶ tools/install  经 USB 写入平板
                       │
                       ▼
一加平板 2 Pro
│  原厂引导程序 XBL → ABL（已解锁，不修改）；原厂 Gunyah 虚拟化层留在 EL2
│
└─▶ boot_a：Stage 0
     ├─▶ 原厂 Android 内核（含 Android 的布局：充电、recovery，或选了 Android）
     └─▶ 板级 UEFI → macos_esp 上的 UniXNU 启动菜单
          ├─▶ Ubuntu：Ext4Dxe 从 linux_rootfs 读 /boot/erhai
          └─▶ macOS：DarwinLoader 读 EFI/DARWIN/BOOT.BIN，算出内存表，交出 Apple 设备树
               └─▶ XNU（EL1，4 KiB 页）+ 保留的 Apple 内核扩展 + 本项目驱动
                    └─▶ macOS 桌面（系统盘在 macos 分区上）
```

## 启动链

Mac 上，iBoot 负责把内核、设备树、内存信息和信任缓存交给 XNU。这台平板上没有 iBoot，原厂引导程序也不能改，所以启动链分成几段，每段只做它那一层必须做的事。

### Stage 0

原厂 ABL 只会从 `boot_a` 启动一个 Android 启动镜像。Stage 0 是一小段放在这个镜像里的代码，ABL 把它当作内核启动，它再决定往哪里走：

- 含 Android 的布局：安装器用 `tools/boot-hook.py --android` 把 Stage 0 和板级 UEFI 挂在原厂 Android v4 内核上，原厂内核原样保留在后面。设备树里的启动模式是充电或 recovery 时，Stage 0 直接跳回原厂内核；
- 不含 Android 的布局：`tools/boot-hook.py --no-android` 生成只有 Stage 0 和板级 UEFI 的镜像；
- 其他情况下，Stage 0 读 PMIC SDAM2 里跨复位保留的一次性启动请求和启动守卫计数，读音量键，把结果写进一块保留内存交给 UEFI，然后启动板级 UEFI。选了 Android 的请求由 Stage 0 跳回原厂内核。

镜像按 `boot_a` 的大小封上 AVB 尾部。这台平板的 ABL 在 `boot_a` 没有 AVB 尾部时拒绝 `fastboot boot`，所以 `boot_a` 不能擦空。Stage 0 的板级地址都由 `tools/boot-hook.py` 从 `boards/erhai/board.toml` 填进它的参数块，代码里不写死。

### 板级 UEFI 和启动菜单

板级 UEFI 给后面的启动菜单和 DarwinLoader 一个标准的环境：读 UFS、读写 FAT、显示、按键。它按 GPT 类型和名字找到 `macos_esp`，启动其中的 `EFI/UniXNU/UniXNU.efi`，失败时改用上一版的 `UniXNU.prev.efi`。

UniXNU 是触控和按键都能用的中英双语启动菜单，读 `EFI/UniXNU/unixnu.toml` 里的系统、默认项和倒计时：

- macOS：交给 DarwinLoader，载荷是 `EFI/DARWIN/BOOT.BIN`；
- Ubuntu：用 `Ext4Dxe.efi` 从 `linux_rootfs` 读 `/boot/erhai/` 里的内核、initrd、设备树和命令行，把 ABL 实时设备树里的校准数据和内存信息移植过去，按 EFI stub 启动；
- Android：写一次性请求后复位，由 Stage 0 进原厂内核。

系统里的 `boot-switch next` 也是写这个一次性请求，所以日常切换不写 `boot_a`。

### DarwinLoader

DarwinLoader 做 iBoot 在 Mac 上做的事：

1. 从 ESP 读 `BOOT.BIN`（内核集合、Apple 设备树、系统盘的空种子、项目映像和信任缓存）；
2. 按 ABL 交来的实时设备树算出内存表，见[开机时生成内存表](#开机时生成内存表)；
3. 从 ESP 读本机身份 `EFI/DARWIN/IDENTITY.BIN`（安装时随机生成的 ECID、序列号、MLB、Wi‑Fi 地址），填进 Apple 设备树和 NVRAM；
4. 把启动参数、设备树和内存信息交给 EL1 的 XNU。

Apple 设备树的主体在构建时由 `boot/adt/` 从板级参数生成，随 `BOOT.BIN` 发布；DarwinLoader 只填开机时才知道的部分。

### XNU

原厂的 Gunyah 虚拟化层占着 EL2，替换不了，XNU 只能跑在 EL1。Gunyah 下的 CPU 在 EL1 不提供 16 KiB 页（`TGran16` 为 0），而 Apple 发布的内核是 16 KiB 页的，所以内核是从 Apple 公开的 XNU 源码自编的 4 KiB 页 arm64e 内核，补丁在 `kernel/patches/`。用户态的地址分配仍按 16 KiB 对齐，原版的 macOS 程序照常运行。

### 启动守卫与回退

安装包里的系统用 `--reset-after 0` 构建，打开启动守卫：

- 开机时内核让 Gunyah 看门狗一直上膛，180 秒内没有启动 WindowServer 就复位，回到 Stage 0；
- 桌面就绪后，`org.erhai.boot-healthy` 运行 `boot-switch clear-attempts`，清零 PMIC SDAM2 里的尝试计数；
- UniXNU 和 DarwinLoader 按计数回退：`BOOT.BIN` 连续两次没有清零就改用 `BOOT.PREV.BIN`（上一个版本），仍然失败就暂停自动启动，停在菜单。

安装器的试启动也用这套计数：新的启动镜像只有在计数被清零（默认系统确实到了桌面）后才写进 `boot_a`。

## 开机时生成内存表

12 GB 和 16 GB 机型的内存大小和保留区域不同，这些信息都在 ABL 交给内核的实时设备树里。板级 UEFI 的早期阶段和 DarwinLoader 每次开机用同一套规则（`boot/darwin/ErhaiMemoryFdt.c`）解析这棵设备树，生成 UEFI 的内存映射和 Apple 设备树 `/chosen` 里的内存属性。所以同一个安装包适用于两种内存，构建时不需要连接平板。

电脑上的 `tools/erhai-memory.py` 实现同一套规则。安装器写盘之前，从 RAM 安装环境下载平板的 `/sys/firmware/fdt`，按这套规则算一遍，算不出来就拒绝安装，什么都不写。

## 内核集合

macOS 的内核和内核扩展装在一个内核集合（kernel collection）里。这里的内核集合以 Apple 26C62 的 `kernelcache.release.mac17j` 为底本：

- 保留 APFS、AMFI、sandbox、IOHIDFamily、IOUSBHostFamily 等闭源的 Apple 内核扩展，原样留在原来的位置，清单在 `kernel/config/desktop-kc-keep.txt`；
- Apple 的内核换成自编的 XNU，底本里的其余部分丢掉；
- 本项目的驱动由 `tools/build-support/kc/` 的链接器在主机上链接进去，模块清单在 `tools/build-support/collection.py` 的 `MODULES`。

链接必须在用户自己的电脑上做：结果里既有 Apple 的文件，又有 GPL-2.0-only 的驱动和 APSL-2.0 的 XNU 链接在一起，不能分发，见[常见问题](FAQ.md#为什么要自己构建不提供下载)。预构建包只带未链接的目标文件。

## 系统盘

macOS 要一块像 Mac 内置磁盘那样的系统盘。`image/system_disk.py` 这样组装它：

- GPT 里有两个 APFS 容器：iBoot 系统容器（xART、Hardware 卷，launchd 的挂载阶段要在单独的容器里找它们），和主容器；
- 主容器就是 Apple 恢复镜像里的 OS 映像，原地扩到分区大小，再加上 Data、Preboot、VM 卷，Data 卷和 Apple 的 System 卷组成卷组。System 卷只改了卷组标识，和从恢复镜像还原时一样；
- OS 和 App 两个 cryptex 放进 Preboot 卷的 `Cryptexes/`，System 卷里的 `/System/Cryptexes` 链接指向那里；
- 内核把构建时记下的 System 卷作为根卷挂载。

电脑不能直接写 APFS，卷内的文件由构建在一个一次性的 Linux 辅助虚拟机（QEMU/KVM）里写；容器的布局、扩容和加卷由 `image/system_disk.py` 直接改映像文件。

系统盘不是原样写进 `macos` 分区，而是写成一个“存储”：

- 块 0 是头块，然后是一张位图，系统盘的每一页（4 KiB）一位，再后面是各页；
- 位图里没置位的页读出来是全零，所以安装只写头块、位图和有数据的页，几百 GiB 的系统盘只写几十 GiB；
- 安装分两次写：第一次写位图和各页，头块清零；第二次只写头块。中途停下的安装没有有效的头块，驱动不会打开它；
- `BOOT.BIN` 里带一个同样大小的空种子，只说明系统盘多大。驱动只接受 GPT 类型为 Apple APFS、名为 `macos` 的分区，空种子只配它自己大小的存储，驱动从不新建或重置存储。

分区：

| 分区 | 类型 | 内容 |
| --- | --- | --- |
| `macos_esp` | EFI System，FAT32，1 GiB | `EFI/DARWIN/BOOT.BIN`、`VERSION`、本机身份、传感器校准包，`EFI/UniXNU/` 下的启动菜单和配置 |
| `macos_nvram` | 本项目自定的固定类型 GUID，8 MiB | 预留给 NVRAM，安装时清零 |
| `macos` | Apple APFS 类型，至少 64 GiB | 系统盘的存储 |

写盘的安全边界见[参与贡献：来源、数据与存储](../CONTRIBUTING.md#来源数据与存储)。

## 信任缓存

macOS 的 AMFI 按信任缓存认定哪些程序属于系统。Mac 上，信任缓存经 Apple 签名的启动链交给内核；这里没有那条签名链，启动载荷自带信任缓存，由 DarwinLoader 交给内核：

- `apple.trustcache`：Apple 随恢复镜像发布的静态信任缓存；
- `graphics.trustcache`：构建时只读扫描系统盘的 System、Preboot、Data 卷和项目映像里的全部 Mach-O，按 XNU 的 CodeDirectory 算法生成。

打包时逐项核对启动载荷里的信任缓存覆盖了扫描到的每个程序，缺一项构建就失败；没有签名的 arm64 用户程序也让构建失败。系统盘里的程序换了，信任缓存要跟着重新生成。

## 项目映像

本项目自己的组件（驱动的用户态部分、图形插件、Wi‑Fi 和蓝牙服务、相机应用、命令行工具、外设固件、开机脚本）打成一个只读的项目映像，放在 `BOOT.BIN` 里。开机时它只读地叠在本项目专属的目录上，例如 `/opt/erhai`、`/Library/Application Support/onepluspad-2pro-macos` 和几个固件目录，清单是 `tools/build-support/desktop.py` 的 `PROJECT_MOUNTS`。`/usr/local/bin`、“应用程序”等共用目录照常可写，里面只放指向 `/opt/erhai` 的链接，每次开机核对一遍。

这样做的原因：`update` 只换 ESP 上的文件，不写系统盘；组件都在 `BOOT.BIN` 里，换 `BOOT.BIN` 就把它们连同对应的信任缓存一起换了，系统盘上的用户数据不受影响。

## 预构建包

构建里能分发的部分和不能分发的部分在这里分开：凡是只用本项目源码和公开工具链就能做出来的（启动固件、XNU 内核、驱动的未链接目标文件、用户态组件、APFS 工具），在 Release 里作为预构建包提供；凡是要用到 Apple 文件或要把 Apple 的内核扩展和 GPL 代码链接起来的（内核集合、系统盘、信任缓存、`BOOT.BIN`、安装包），始终在用户电脑上做。

预构建包里每个组件都带一个版本标识，是从对应的源码算出来的。使用前，构建从本地源码重新算一遍，必须逐项一致；所以预构建包等于同一份源码在本地编出来的结果，版本、源码对不上就拒绝。文件清单、校验方式和信任前提见[构建：预构建包](BUILD.md#预构建包)。

## 安装器的安全设计

安装器假定任何一步都可能中断，所以每一步之后平板都停在一个能回来的状态。

**RAM 安装环境**：用 `fastboot boot` 临时启动，不写进平板（中途保护 `boot_a` 时除外）。它是锁定版本的一加 Ubuntu 内核加 BusyBox，和电脑之间走 USB ACM 串口，命令和回应按编号配对。启动后先把磁盘设为只读，要写时才临时打开；默认不挂载任何文件系统。电脑 900 秒没有发来命令，或一条命令运行满 900 秒，它就回到 fastboot；Gunyah 看门狗一直在喂，内核卡死也会复位。

**写之前核对**：型号、项目号、序列号；前 14 个原厂分区和 `userdata` 起点与已知布局完全一致；设备树能算出内存表；安装包的每个文件按 `install.json` 核对 SHA-256。

**先备份**：分区表和 A 槽的三个启动分区下载到电脑，按平板上算出的 SHA-256 核对后才继续。原厂 Android 的启动分区另存一份，取自原厂布局、Ubuntu 切换器的存档或用户给的文件；`boot_a` 已经被改过（RAM 安装环境、Linux 或 Stage 0）时不当作原厂。

**改分区表之前保护 `boot_a`**：把 RAM 安装环境写进 `boot_a` 并读回核对。之后任何复位都进入只读的 RAM 安装环境，旧系统不会在已经改了位置的分区上启动。`boot_a` 从不被擦空。

**写系统盘**：用 `fastboot flash` 写 sparse 镜像，存储的头块最后写。

**写 `boot_a` 之前试启动**：用 `fastboot boot` 临时启动最终的启动镜像，平板进默认系统，最长 180 秒后自动复位回到 `boot_a` 里的 RAM 安装环境。安装器读 PMIC SDAM2 的启动守卫计数，只有计数被清零，说明默认系统确实到了桌面，才写入 `boot_a`，然后整分区读回核对。

**可以续跑**：做完的每一步记在 `--work/install-state.json`。`resume` 要求平板的分区表和保存的计划完全一致，只做没做完的步骤。

**升级**：ESP 上的文件先写成 `.NEW`、同步，再改名替换；旧的 `BOOT.BIN` 和 `UniXNU.efi` 留作 `.PREV`。要换 `boot_a` 时同样先试启动，失败就还原原来的 `boot_a` 和 ESP 文件。

## 仓库布局与改动位置

| 层 / 改动类型 | 位置 | 边界与说明 |
| --- | --- | --- |
| 板级 UEFI 与启动菜单 | `firmware/` | 板级 UEFI 补丁与 `UniXNU.efi` 启动菜单；原厂 XBL、TZ、Gunyah、ABL 不改 |
| 引导与设备树 | `boot/` | Stage 0、DarwinLoader、Apple 设备树生成、启动菜单配置和 RAM 安装环境 |
| 板级参数 | `boards/<板>/board.toml` | 固定地址、GPIO、总线、电压、时序等板级事实的唯一出处，不写成共用代码里的常量 |
| XNU 内核（EL1，4 KiB 页） | `kernel/patches/<xnu 版本>/` | 每个改动一个按主题命名的补丁，顺序只看 `series` |
| 芯片通用驱动与共用设施 | `drivers/soc/`、`drivers/common/` | `drivers/soc/` 只依赖 SM8750 芯片；跨驱动共用的基础设施在 `drivers/common/` |
| 板级器件驱动 | `drivers/board/<板>/` | 只在这块板子上出现的器件驱动 |
| macOS 用户态与系统盘 | `userland/`、`image/` | 用户态工具、图形栈补丁、系统盘组装和项目映像 |
| 外部输入与主机工具 | `pins/`、`tools/` | 外部输入在 `pins/` 写明 URL、版本与 SHA-256；构建、安装与检查工具在 `tools/` |

驱动都是仓内直接维护的源码。从上游整树导入的目录在树根用 `ORIGIN.toml` 写明来源提交，可以用 `tools/upstream-diff` 对比上游的变化；metal2vulkan 和 Mesa 不收进仓库，本项目对它们的改动是 `userland/metal/patches/` 和 `userland/turnip/patches/` 下的补丁序列。硬件地址、时序与上电顺序以本机型的主线 Linux 驱动和设备树为参照。

## 各子系统的实现

| 子系统 | 参照 | 实现 | 代码所在 |
| --- | --- | --- | --- |
| CPU、内存与温度 | macOS: XNU、`IOPlatformExpert`；Linux: `scmi-cpufreq`、`tsens-v2`、`qcom-spmi-adc5-gen3` | 八个 CPU 核心启用；可用内存按开机时算出的内存表，16 GB 机型约 14.8 GiB（见[开机时生成内存表](#开机时生成内存表)）；Sm8750Thermal 读取硬件温度并按负载调频，保留温度保护 | `kernel/`、`boot/darwin/`、`drivers/soc/thermal/` |
| 系统根卷 | macOS: `IOBlockStorageDevice`；Linux: `ufs-qcom` | 从内部 UFS 读取 macOS 系统 | `drivers/soc/ufs/`、`drivers/common/ramblock/` |
| 显示与图形 | macOS: Metal；Linux: `drm/msm`、Turnip | Adreno 830 GPU 渲染（Turnip，跟随上游 Mesa，提交见 `pins/kernel-build.lock.toml` 的 `[mesa]`；含持久化 `ir3` 磁盘着色器缓存与预编译内置着色器包），原生四路混合 DPU 零拷贝翻转、`DMA4+DMA5` 硬件光标平面与中性色彩矩阵（PCC）；面板扫描频率实测约 119.876 Hz | `drivers/soc/gpu/`、`drivers/soc/display/`、`userland/turnip/`、`userland/metal/` |
| 应用 | macOS: XNU、AppKit | arm64 命令行程序与 AppKit 图形应用，包括 ad-hoc 签名应用 | `kernel/`、`image/` |
| 触屏 | macOS: `IOHIDDevice`；Linux: `nt36536` | 控制器初始化、固件通信、原生多点触控 HID 输入及 `erhai-osk` 自动屏幕键盘 | `drivers/board/erhai/touch/`、`userland/osk/` |
| 主动笔 | macOS: `IOHIDDevice`；Linux: `nt36536` | HID 笔输入、压感、倾斜与扫描开关 | `drivers/board/erhai/touch/`、`userland/stylus/` |
| 键盘盖 | macOS: `IOHIDDevice`；Linux: `oneplus-pogo-keyboard`、`hid-magicmouse` | 键盘、媒体键、Caps 状态同步、睡眠停机；每次控制会话打开盖子 MCU 的触控板开关；独立 HID 子设备以 MT2 USB 格式发送五槽绝对触点和机械点击，经 AppleMultitouchTrackpadHIDEventDriver 和 AppleMultitouchDevice 交给 WindowServer 识别手势 | `drivers/board/erhai/keyboard/` |
| Wi‑Fi | macOS: CoreWLAN；Linux: `ath12k` | Sm8750Wifi、WCN7860 固件、supplicant、桌面开关和 CoreWLAN 入网程序；5 GHz 开放、WPA2、WPA3 和企业（802.1X）网络，经系统接口关联，DHCP、DNS 与 HTTPS 访问 | `drivers/soc/wifi/`、`userland/wifi-services/` |
| 蓝牙 | macOS: `IOBluetooth`；Linux: `hci_qca` | WCN7860 固件从原厂 `bluetooth_a` 分区加载，经内核 POSIX H4 串口兼容垫片接入原版 `BlueTool` 与 `bluetoothd`（经典蓝牙与 BLE 发现、配对及 A2DP 音频传输） | `drivers/soc/bluetooth/`、`userland/bt-probe/` |
| 声音 | macOS: CoreAudio；Linux: `qdsp6`、`aw88261`、`wcd939x` | 系统原生音频输出、六路 AW88261 功放；ADSP 固件从原厂 `modem_a` 分区只读加载；WCD9390 双麦 48 kHz 双声道录音 | `drivers/soc/adsp/`、`drivers/soc/audio/`、`drivers/soc/audio-output/`、`drivers/soc/audio-input/` |
| 电池与充电 | macOS: `IOPMPowerSource`；Linux: `qcom_battmgr`、`sc8547a` | 系统电量、电源接入与净充放电状态；按来源选择充电通路：原装 SUPERVOOC 与 PPS 经两颗 SC8547A 电荷泵直充，标准 PD 与 QC 固定 9 V，失败时回到 5 V 并退避重试；电芯监督：判满与再充、按温度调整充电电压与电流、过压停充；系统设置的充电上限经 `ErhaiPower` 内的 AppleSMC 端点（只服务 `CHLS` 键）生效：到上限停充、由电源供电，低于上限 5% 后恢复；充电期间保持唤醒 | `drivers/soc/power/`、`drivers/soc/adsp/` |
| 背光 | Linux: `ktz8866` | 系统亮度调节、两颗 KTZ8868 双背光同步与显示熄屏/唤醒 | `drivers/board/erhai/backlight/` |
| 传感器（自动亮度与自动旋屏） | macOS: `IOHIDEventService` | 环境光传感器作为原生 HID 事件服务交给 CoreBrightness 自动调节亮度；加速度计驱动四方向自动旋转与触控坐标同步映射 | `drivers/soc/sensors/`、`drivers/soc/adsp/` |
| 低电量模式 | macOS: 低电量模式；Linux: 同机 Ubuntu 的 power-saver 档 | 系统设置里打开低电量模式后，Sm8750Policy 切到省电档：Sm8750Thermal 把两个 CPU 簇限到约 2.4 GHz（超大核按频点取约 2.25 GHz），Sm8750Gpu 把 GPU 限到 342 MHz，与同机 Ubuntu 的 power-saver 档相同 | `drivers/common/policy/`、`drivers/soc/thermal/`、`drivers/soc/gpu/` |
| 睡眠与唤醒 | macOS: `IOPMrootDomain`；Linux: `pm8941-pwrkey` | `s2idle` 系统深度睡眠（核心电源域断电），电源键唤醒、合上键盘盖熄屏、唤醒后 Wi‑Fi 自动重连；系统安排的定时唤醒暂不生效 | `kernel/`、`drivers/board/erhai/input/`、`drivers/soc/power/` |
| USB-C | macOS: `IOUSBHostFamily`；Linux: `ucsi_glink`、`dwc3` | Type-C UCSI 角色感知与 xHCI 主机控制器借还切换；默认含 CDC-NCM 网络与内核日志，USB 调试 shell、输入注入与 `erhai-bt-probe` 仅 `--development` 启用，见[安全说明](../SECURITY.md) | `drivers/soc/usb/`、`drivers/soc/power/`、`userland/usb-shell/` |
| 视频编解码 | macOS: VideoToolbox；Linux: `qcom/iris` | Iris VPU 3.5 驱动默认接入 VideoToolbox，支持 H.264、HEVC（8/10 位）、VP9、AV1 硬件解码与 H.264、HEVC（8/10 位）硬件编码；Chrome 158 及更早版本由软件解码 | `drivers/soc/video/`, `userland/video-service/` |
| 外接显示器 | Linux: `drm/msm/dp`、`phy-qcom-qmp-combo` | 已接入 USB-C 端口状态；尚无实际 DP 链路训练和外屏输出 | `drivers/soc/dp/` |
| 相机 | macOS: CoreMediaIO、AVFoundation；Linux: `qcom/camss`、`sc1300cs`、`sc820cs` | 前摄以 CoreMediaIO 扩展（`ErhaiCameraExtension`）注册为系统摄像头，任何应用可用，30 fps，抗 50/60 Hz 频闪；`ErhaiCamera.app` / `erhai-camera` 前后摄固定焦点 PNG 抓帧；后摄不进系统，不含自动对焦 | `drivers/soc/camera/`、`userland/camera/`、`userland/camera-extension/` |
| 手电筒 | Linux: `leds-qcom-flash` | 后置闪光灯第一组 LED 以额定的 500 mA 常亮（本机第二组 LED 硬件开路），开灯时按模块温度降额；`erhai-torch` 命令行控制 | `drivers/soc/torch/`、`userland/torch/` |

## 名字

一加平板 2 Pro 的代号是 `erhai`。SM8750 / Adreno 830 芯片通用的代码用 `Sm8750` / `sm8750-`（或 `Adreno830`）前缀，这台平板专属的模块和工具用 `Erhai` / `erhai-` 前缀，完整规则见[分层命名规范](../CONTRIBUTING.md#分层命名规范)。部分驱动最早来自同为 SM8750 平台的小米平板 8 Pro 移植 [UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)（代号 `piano`），来源与许可见 [NOTICE](../NOTICE)。
