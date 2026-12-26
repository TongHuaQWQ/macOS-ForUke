# UniXNU-uke-macOS（小米平板 7 / POCO Pad X1 · `uke`, SM7675）

> **当前主推版本：原生 16 KiB 页内核（`exp16k-r81b`，2026-12-26）** —— 基于 [UniXNU](https://github.com/UniXNU/UniXNU) 在 **Xiaomi Pad 7 / POCO Pad X1（`uke`，骁龙 7+ Gen 3 / SM7675，Adreno 732，8 GiB RAM）** 上通过 UEFI **裸机原生运行 macOS 27.3（`26C5035r`）**。**非模拟器、非远程桌面**，全部主力特性与性能突破均基于 **原生 16 KiB ARM64 页（`hw.pagesize = 16384`）**，4 KiB 仅保留作兼容参考。

[English (README.md)](README.md) · [UniXNU 官方构建文档](https://unixnu.com/zh/building) · [设备仓规范](https://unixnu.com/zh/porting/device-repository)

> [!IMPORTANT]
> **不分发任何私有二进制资产**：本仓库仅包含开源板级配置、设备树、驱动/探针代码、构建脚本与补丁。Apple IPSW / KDK / trust cache / Data seed 以及高通签名固件（`gen71100`、modem、ADSP、WCN6750、蓝牙、传感器配置）必须由用户自行从设备或官方渠道本地提取，绝不提交至仓库。

---

## 1. 硬件实证状态（2026-12-26 · 原生 16 KiB 主推版 `exp16k-r81b`）

| 模块 | 状态 | 真机实证摘要 |
| --- | --- | --- |
| **原生 16 KiB 内核 + 三簇调度 + 硬件加密** | ✅ **CPU `1,302` / `3,925`** | `hw.pagesize = 16384`（32 KiB 核栈）+ 原生 **`1P (Cortex-X4 2.8 GHz) + 4M (A720) + 3E (A520)`** 三级异构调度（`csw_needed` / `thread_select` 双闸门 X4 升迁）+ 官方 EL0 `SSBS=1` + ARMv8 `AES/SHA1/SHA256/PMULL` 硬件加密；Geekbench 6.7.3 **单核 `1,302`（+56.5%）/ 多核 `3,925`（+54.1%，达原厂安卓 ~80.9%）** |
| **内存（7.19 GiB）与 Swap 策略** | ✅ 真机实证 | 8 GiB 整机可用 **7.19 GiB**（`7,717,634,048 B`）+ 合齐官方 8/8 内存/Swap 优化（2.5 GiB 压缩池封顶、`vm.swapin_iotier_boost=1` 前台换入 `TIER0` UFS 提权、`macos-jetsam-swap-policy`、UFS 4.0 加密 APFS Swap） |
| **Adreno 732 GPU、`NativeMetal V2` 二期特化 & `Adreno740@f24b2ab`** | ✅ **Metal `10,516`** | Adreno 732 (`0x43030b00`) 运行 **`TongHuaQWQ/NativeMetal@211c5f8`**（`feat/uke-a732-v2-perf`：脏域 GMEM preamble、A732 省去 tile-end WFI、Compute `TILE6_3`/Heap UBWC、`has_early_preamble`、`8×1 MiB` LRZ、短 present、小渲染目标 SYSMEM + 上游 `#111`/`#124`/`#126`）+ **`Adreno740@f24b2ab`**（默认 `owned_coherent=1` + IFPC/SMMU/UBW0 修复）+ 3.2 MiB LLCC + 9 档 DCVS；**Geekbench 6 Metal `10,516`**（`F0` 零错，`34.9°C`） |
| **DPU 9.x 3 层硬件叠加、真硬件 VSync、原彩 & 自动亮度** | ✅ 真机实证 | 官方 `GopFramebuffer@379eaa8` + `#30` **3 层硬件叠加**（`VIG0/VIG1` UBWC 4.0 + `DMA0` 硬件光标、`kPlanSlots=256`、`Swap Queue` 零积压）+ **`INTID 115` 真硬件 VSync IRQ**（三连降级根治，`disp_rej rej=0`、`ubwc_diag errs=0`）+ 原生 `CoreBrightness` 双半屏 `DSPP0/1` PCC 4.0 原彩/夜览 + `STK3BCX` 自动亮度 + 800-nit 背光 + 7 档 VFP `30–144 Hz` & 四向自动旋转 |
| **SM7675 Iris 3.0 VPU (`QcomIris@3944d59`)** | ✅ **444 MHz VPU** | 开机实证 `UKE Iris: PAS and HFI startup and shutdown passed (mvs0=444 MHz)`、`kern.vt_paravirt=2`、`VTIsHardwareDecodeSupported(avc1=True, hvc1=True, av01=False)`（严格按 SM7675 规格钳位 4K / `34,560 MB` 且默认关闭 AV1 避免无硬件误报、`UBWC_HBB=15`、10-bit 256 对齐） |
| **存储（UFSHCI 4.0 MCQ）** | ✅ **3.22 GB/s 读** | 原生 8 队列无锁 UFSHCI 4.0 MCQ（`ShengUfs#21` 16K 页对齐修复，顺序读 **3.22 GB/s**、写 **2.85 GB/s**、4K 随机读 **80k IOPS**） |
| **音频、Wi-Fi、AWDL 与蓝牙** | ✅ 真机实证 | 4×FS19xx 内建四扬声器（`LPAIF_VA` 4ch TDM）+ WCD939x SoundWire 内建麦（`48 kHz`，~30 ms 低延迟）+ WCN6750（`ath11k` AHB WB-IS 一致性 DMA，`awdl0` 在线）+ `QcaBluetooth`（3 Mbaud 蓝牙音频） |
| **磁吸键盘套、触控板与电源管理** | ✅ 真机实证 | `nanosic,803` / `WN8030`（`devauth` TA 迁入 `__UNIXNU_RO,__firmware` 零掉线）+ 原生 `AppleMultitouchDriver` 120 Hz 触控板 + 真深度休眠 / 磁吸合盖唤醒 + 正常重启与拔线关机 |
| **图形化授权、SEP 与 Gunyah EL2 虚拟化** | ✅ 真机实证 | Fail-Closed `MinimalAppleACM`（`acm=3`）+ `MinimalAppleSEP`（`sep=3`，只读 QTEE + UFS RPMB）+ `AppleKeyStoreState@2051df3` + `UkeGunyahService` ABI v2（`gunyah-probe=1`，16K macOS 内直启 4K ARM64 Linux SMP） |

---

## 2. 编译与刷写教程（基于 UniXNU 官方 Format-2 流程）

以 [UniXNU 官方构建指南](https://unixnu.com/zh/building) 为准，主推构建 **原生 16 KiB (`exp16k`)** 镜像。

### 2.1 环境与前提准备

1. **宿主机**：macOS（推荐 Apple Silicon，已装 Xcode CLT）或 Linux（配合 UniXNU 交叉工具链 `scripts/linux/setup-toolchain.py`；首次生成/扩容根镜像 `seed-data-grow` 需在 macOS 上使用 `hdiutil`）。
2. **已解 BL 锁的小米平板 7 / POCO Pad X1 (`uke`)**，并**提前完整备份原厂分区**（至少保留原厂 `boot_a.img` 与 `vendor_boot_a.img` 用于救砖与回退 Android）。
3. **本机私有输入**（写入 `.gitignore` 忽略的 `UniXNU/unixnu.local.toml` 和 `UniXNU-uke-macOS/local.toml`）：
   - macOS 27.3 (`26C5035r`) IPSW / 解压后的 `kernelcache` 与系统 trust cache
   - 本机 Data seed 与 `unique-chip-id`
   - 按 `proprietary-files.txt` 从本机原厂分区提取的高通固件（`gen71100` GPU/GMU、`vpu30_2v.mbn`、ADSP、WCN6750、蓝牙、传感器配置）

### 2.2 拉取仓库

```sh
mkdir -p ~/unixnu-work && cd ~/unixnu-work

# 1. UniXNU 核心构建框架
git clone https://github.com/UniXNU/UniXNU.git

# 2. 本设备仓（uke 原生 16K macOS 27.3 主推仓）
git clone https://github.com/TongHuaQWQ/UniXNU-uke-macOS.git

# 3. UEFI 固件仓（Mu-Silicium uke + 16K 所需的 32 MiB 对齐 DarwinBoot）
git clone -b uke https://github.com/TongHuaQWQ/uefi-uke.git
```

### 2.3 提取设备固件与准备 Apple 系统输入

所有私有文件均保存在本地被 `.gitignore` 忽略的目录（如 `.cache/firmware/`），并按 [`proprietary-files.txt`](proprietary-files.txt) 中的 SHA-256 清单校验：

1. **从本机原厂分区备份或小米官方线刷包提取高通 / 板级固件**：
   - 从你自己的小米平板 7 (`uke`) 备份（TWRP / root `adb`）或官方 Fastboot 线刷包中解出 `boot_a.img`、`vendor_boot_a.img`、`vendor_a.img`、`odm_a.img`、`modem_a.img`、`bluetooth_a.img`、`dsp_a.img`（可用 `payload-dumper-go`、`7z`、`mount -o loop` 或 `fsck.erofs --extract` 解包）。
   - 对照 [`proprietary-files.txt`](proprietary-files.txt) 放置固件（`/vendor/firmware` 与 `/odm/firmware` 下的 GPU 三件套 `gen71100_gmu.bin` / `gen71100_sqe.fw` / `gen71100_zap.mbn`、触控固件 `novatek_nt36532_o82_fw_{csot,tm}.bin`、Iris VPU `vpu30_2v.mbn`、WCN6750 Wi-Fi、蓝牙 `msbtfw12.*`/`msnv12.bin` 以及 `/vendor/etc/sensors/config` + `/odm/etc/sensors/config`），或使用 UniXNU 自带的 `scripts/extract-files.py`。
2. **准备 Apple macOS 27.3 (`26C5035r`) 输入**：
   - 按 [UniXNU 官方构建指南](https://unixnu.com/zh/building) 获取对应版本的官方 IPSW，解出解压后的 `kernelcache` 与 `static-trustcache.bin`，在 macOS 宿主机生成 Data seed 并记录本机 `unique-chip-id`。
3. **配合 AI 编程助手（Agent）快速搭建**：
   - 如果你使用 AI 助手（Claude Code、Codex、Cursor、Antigravity 等）辅助编译，可直接让 AI 先阅读本仓的 `AGENTS.md`、`proprietary-files.txt`、`board.toml`、`local.toml.example` 以及 [UniXNU 官方构建文档](https://unixnu.com/zh/building)，再指向你本地的原厂线刷包/备份目录，让 AI 自动完成固件解包、SHA-256 核验与 `local.toml` 路径填写（切勿让 AI 将任何私有二进制提交进 Git）。

### 2.4 配置本机路径与拉取 Feeds

```sh
cd ~/unixnu-work/UniXNU

# 复制本机覆盖模板并填入你的 IPSW、trust cache、固件与 unique-chip-id 路径
cp ../UniXNU-uke-macOS/local.toml.example ../UniXNU-uke-macOS/local.toml

# 按 feeds.toml 拉取锁定的 SoC 与驱动源码
./unixnu fetch -D ../UniXNU-uke-macOS
```

### 2.5 编译内核、打包 Payload 与 `vendor_boot`

```sh
cd ~/unixnu-work/UniXNU

# 1. 编译 16 KiB XNU 内核与板级驱动归档
./unixnu build kernel -D ../UniXNU-uke-macOS

# 2. Prelink 内核、生成 ADT 并打包 80 MiB FAT payload
./unixnu build payload -D ../UniXNU-uke-macOS \
  --kernel-arg gpu-metal=2 \
  --kernel-arg dpu-ubwc=2 \
  --kernel-arg acm=3 \
  --kernel-arg sep=3 \
  --kernel-arg gunyah-probe=1 \
  --kernel-arg gunyah-cma-mb=2048

# 3. 封装为可刷写的 vendor_boot.img（体积须 <= 96 MiB）
./unixnu vendor_boot -D ../UniXNU-uke-macOS \
  --stock /path/to/stock/vendor_boot_a.img \
  --ramdisk out/uke/macos-27.3-uke/uke-macos/payload/payload.img \
  -o out/vendor_boot-uke-16k.img
```

> **NativeMetal A732 二期特化前端**：可从 [`TongHuaQWQ/NativeMetal`](https://github.com/TongHuaQWQ/NativeMetal) 的 `feat/uke-a732-v2-perf`（`211c5f8`）分支编译，按 4 KiB CodeDirectory 签名后将其 CDHash 追加进本地 trust cache 并打入 `gpuaddon`，再执行 `build payload`。

### 2.6 编译配套 UEFI `boot.img`（16K 32 MiB 对齐）

```sh
cd ~/unixnu-work/UniXNU

# 编译 DEBUG 版 SILICIUM_UEFI.fd（注意保持 TARGET=DEBUG 且 PcdUkeUsbHandoff=1）
./unixnu build firmware -D ../UniXNU-uke-macOS --uefi ../uefi-uke

# 打包 boot.img（ramdisk 置空，payload 放在 vendor_boot）
./unixnu bootimg -D ../UniXNU-uke-macOS \
  --uefi ../uefi-uke \
  --ramdisk none \
  -o out/boot-uke-16k.img
```

### 2.7 刷入与回退 Android

`boot.img`（UEFI）与 `vendor_boot`（payload）必须**成对刷写**；日常升级**切勿擦除 `userdata`**：

```sh
# 刷入 16K macOS（成对刷 boot_a + vendor_boot_a）
fastboot flash boot_a out/boot-uke-16k.img
fastboot flash vendor_boot_a out/vendor_boot-uke-16k.img
fastboot set_active a
fastboot reboot
```

**回退原厂 Android**（从你的原厂备份恢复 `boot_a` 与 `vendor_boot_a`）：
```sh
fastboot flash boot_a /path/to/stock/boot_a.img
fastboot flash vendor_boot_a /path/to/stock/vendor_boot_a.img
fastboot reboot
```

---

## 3. 刷机后必看配置与常见问题

### 3.1 解决修改登录密码失败（`passwd` / 系统设置改密报 `AKS Code: e00002c7`）

在平板 macOS 终端执行一次即可恢复 **系统设置 → 更改登录密码** 与 `passwd`：
```sh
sudo dscl . -append /Users/unixnu AuthenticationAuthority ";DisabledTags;SecureToken"
```

### 3.2 启用 `MinimalAppleACM` + `MinimalAppleSEP` 密码自动同步（`acm=3 sep=3`）

```sh
clang -O2 -Wall -Wextra -Ipackage/minimal-applesep \
  -framework IOKit -framework CoreFoundation \
  tools/sep/uke_sep_tool.c -o /usr/local/bin/uke-sep-tool
sudo codesign -s - -f /usr/local/bin/uke-sep-tool

sudo cp tools/sep/com.uke.sep-sync.plist /Library/LaunchDaemons/
sudo chown root:wheel /Library/LaunchDaemons/com.uke.sep-sync.plist
sudo chmod 644 /Library/LaunchDaemons/com.uke.sep-sync.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/com.uke.sep-sync.plist
sudo /usr/local/bin/uke-sep-tool status
```

### 3.3 四向自动旋转（`uke-rotationsync`）与 Gunyah EL2 Linux（`uke-vmm`）

```sh
# 自动旋转守护
clang -O2 -fobjc-arc -framework Foundation -framework IOKit -framework CoreGraphics \
  tools/rotationsync/uke-rotationsync.m -o /usr/local/bin/uke-rotationsync
sudo codesign -s - -f /usr/local/bin/uke-rotationsync

# Gunyah EL2 4K ARM64 Linux 虚拟化
clang -O2 -Wall -Wextra -pthread -framework IOKit -framework CoreFoundation \
  -Ipackage tools/gunyah/uke-vmm.c -o /usr/local/bin/uke-vmm
sudo codesign -s - -f /usr/local/bin/uke-vmm
/usr/local/bin/uke-vmm info && /usr/local/bin/uke-vmm selftest
```

### 3.4 常用内核实时遥测（`sysctl`）

```sh
sysctl hw.pagesize hw.memsize \
       hw.unixnu_dpu_ubwc_scanout kern.unixnu_dpu9_ubwc_diag \
       kern.unixnu_disp_rej kern.unixnu_dpu9_dma_diag \
       kern.unixnu_gpu_dcvs kern.unixnu_cpu_sched kern.vt_paravirt \
       vm.swapusage vm.swapin_iotier_boost
```

---

## 4. 相关仓库

| 层级 | 仓库 | 分支 / 角色 |
| --- | --- | --- |
| **核心构建器** | [`UniXNU/UniXNU`](https://github.com/UniXNU/UniXNU) / [`TongHuaQWQ/UniXNU-upstream`](https://github.com/TongHuaQWQ/UniXNU-upstream) | 核心构建框架、ARM64 支撑与上游 PR |
| **设备仓（macOS 16K）** | [`TongHuaQWQ/UniXNU-uke-macOS`](https://github.com/TongHuaQWQ/UniXNU-uke-macOS)（本仓库） | `main` — **原生 16 KiB 主推版** `uke` macOS 27.3 设备仓 |
| **设备仓（官方上游）** | [`Allenwdk/UniXNU-uke`](https://github.com/Allenwdk/UniXNU-uke) / [`TongHuaQWQ/UniXNU-uke`](https://github.com/TongHuaQWQ/UniXNU-uke) | 官方上游 `uke` 设备仓与 PR fork |
| **Metal 图形前端** | [`TongHuaQWQ/NativeMetal`](https://github.com/TongHuaQWQ/NativeMetal)（fork 自 [`UniXNU/NativeMetal`](https://github.com/UniXNU/NativeMetal)） | `feat/uke-a732-v2-perf`（`211c5f8`）— Adreno 732 二期特化（Metal `10,516`） |
| **引导器** | [`TongHuaQWQ/DarwinBoot`](https://github.com/TongHuaQWQ/DarwinBoot)（fork 自 [`UniXNU/DarwinBoot`](https://github.com/UniXNU/DarwinBoot)） | `r16-uke` — `.lzma` 加载器 + 16K 32 MiB 对齐 |
| **共享 SoC 层** | [`Allenwdk/UniXNU-sm7675-common`](https://github.com/Allenwdk/UniXNU-sm7675-common) | SM7675 共享 SoC 平台层 |
