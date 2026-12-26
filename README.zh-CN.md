# macOS-ForUke（小米平板 7 / POCO Pad X1 · `uke`, SM7675）

> **当前主推版本：原生 16 KiB 页内核（`exp16k-r81b`，2026-12-26）** —— 全部主力特性、性能突破与日常适配均已全面切换至 **原生 16 KiB ARM64 页（`hw.pagesize = 16384`）**，4 KiB 仅保留作兼容参考。

[English](README.md)

基于 **UniXNU**（format-2 设备仓架构）在 **Xiaomi Pad 7 / POCO Pad X1（`uke`，骁龙 7+ Gen 3 / SM7675，Adreno 732，8 GiB RAM，11.2 英寸 3200×2136 144 Hz LCD）** 上通过 UEFI 原生运行 **macOS 27.3（`26C5035r`，profile `macos-27.3-uke`）** 的板级仓库。

---

## 硬件实证状态（2026-12-26 · 原生 16 KiB 主推版 `exp16k-r81b`）

| 模块 | 状态 | 真机实证摘要 |
| --- | --- | --- |
| **原生 16 KiB 内核 + 三簇调度 + 硬件加密** | ✅ **CPU `1,302` / `3,925`** | `hw.pagesize = 16384`（32 KiB 核栈）+ 原生 **`1P (Cortex-X4 2.8 GHz) + 4M (A720) + 3E (A520)`** 三级异构调度（`csw_needed` / `thread_select` 双闸门 X4 升迁）+ 官方 EL0 `SSBS=1` + ARMv8 `AES/SHA1/SHA256/PMULL` 硬件加密；Geekbench 6.7.3 **单核 `1,302`（+56.5%）/ 多核 `3,925`（+54.1%，达原厂安卓 ~80.9%）** |
| **内存（7.19 GiB）与 Swap 策略** | ✅ 真机实证 | 8 GiB 整机可用 **7.19 GiB**（`7,717,634,048 B`）+ 合齐官方 8/8 内存/Swap 优化（2.5 GiB 压缩池封顶、`vm.swapin_iotier_boost=1` 前台换入 `TIER0` UFS 提权、`macos-jetsam-swap-policy`、UFS 4.0 加密 APFS Swap） |
| **Adreno 732 GPU、`NativeMetal V2` 二期特化 & `Adreno740@f24b2ab`** | ✅ **Metal `10,516`** | Adreno 732 (`0x43030b00`) 运行 **`TongHuaQWQ/NativeMetal@211c5f8`**（`feat/uke-a732-v2-perf`：脏域 GMEM preamble、A732 省去 tile-end WFI、Compute `TILE6_3`/Heap UBWC、`has_early_preamble`、`8×1 MiB` LRZ、短 present、小渲染目标 SYSMEM + 上游 `#111`/`#124`/`#126`）+ **`Adreno740@f24b2ab`**（默认 `owned_coherent=1` + IFPC/SMMU/UBW0 修复）+ 3.2 MiB LLCC + 9 档 DCVS；**Geekbench 6 Metal `10,516`**（`F0` 零错，`34.9°C`） |
| **DPU 9.x 3 层硬件叠加、真硬件 VSync、原彩 & 自动亮度** | ✅ 真机实证 | 官方 `GopFramebuffer@379eaa8` + `#30` **3 层硬件叠加**（`VIG0/VIG1` UBWC 4.0 + `DMA0` 硬件光标、`kPlanSlots=256`、`Swap Queue` 零积压）+ **`INTID 115` 真硬件 VSync IRQ**（三连降级根治，`disp_rej rej=0`、`ubwc_diag errs=0`）+ 原生 `CoreBrightness` 双半屏 `DSPP0/1` PCC 4.0 原彩/夜览 + `STK3BCX` 自动亮度 + 800-nit 背光 + 7 档 VFP `30–144 Hz` & 四向自动旋转 |
| **SM7675 Iris 3.0 VPU (`QcomIris@3944d59`)** | ✅ **444 MHz VPU** | 开机实证 `UKE Iris: PAS and HFI startup and shutdown passed (mvs0=444 MHz)`、`kern.vt_paravirt=2`、`VTIsHardwareDecodeSupported(avc1=True, hvc1=True, av01=False)`（严格按 SM7675 规格钳位 4K / `34,560 MB` 且默认关闭 AV1 避免无硬件误报、`UBWC_HBB=15`、10-bit 256 对齐） |
| **存储（UFSHCI 4.0 MCQ）** | ✅ **3.22 GB/s 读** | 原生 8 队列无锁 UFSHCI 4.0 MCQ（`ShengUfs#21` 16K 页对齐修复，顺序读 **3.22 GB/s**、写 **2.85 GB/s**、4K 随机读 **80k IOPS**） |
| **四扬声器音频与内建麦克风** | ✅ 真机实证 | 4×FS19xx 内建四扬声器（`LPAIF_VA` 4ch TDM）+ WCD939x SoundWire 内建麦（`48 kHz`，低延迟 ~30 ms） |
| **Wi-Fi、AWDL (`awdl0`) 与蓝牙** | ✅ 真机实证 | WCN6750（`ath11k` AHB，WB-IS 一致性 DMA，`Ath12kWifi#18` 数据面）+ `awdl0`（`wifip2pd`/`sharingd` 在线）+ `QcaBluetooth`（3 Mbaud 蓝牙音频） |
| **磁吸键盘套、触控板与电源管理** | ✅ 真机实证 | `nanosic,803` / `WN8030`（`devauth` TA 迁入 `__UNIXNU_RO,__firmware` 零掉线）+ 原生 `AppleMultitouchDriver` 120 Hz 触控板 + 真深度休眠 / 磁吸合盖唤醒 + 正常重启与拔线关机 |
| **图形化授权与 SEP（`MinimalAppleACM` / `MinimalAppleSEP`）** | ✅ 真机实证 | Fail-Closed `AppleCredentialManager`（`acm=3`，300 s 单调 TTL）+ `MinimalAppleSEP`（`sep=3`，只读 `QTEE + UFS RPMB backend=3`）+ 上游 **`AppleKeyStoreState@2051df3`** + OpenDirectory PBKDF2 自动同步守护（`tools/sep/`） |
| **Gunyah EL2 硬件虚拟化（`uke-vmm`）** | ✅ 真机实证 | SM7675 Gunyah EL2 控制面（`UkeGunyahService` ABI v2，`gunyah-cma-mb=2048`，多核 vCPU SMP、Doorbell 中断），在 16 KiB macOS 终端内秒启 4 KiB ARM64 Alpine Linux 6.12 |

---

## 1. 刷机后必看配置与常见问题（重要！）

### 一、解决修改登录密码失败（`passwd` / 系统设置改密报 `AKS Code: e00002c7`）

新刷入的 macOS 27.3 `unixnu` 管理员账号默认被 `opendirectoryd` 判定为可启用 **SecureToken**，改密时会强行请求创建全机首个硬件 SecureToken/LocalPolicy AKS verifier，而当前 `AppleKeyStore` 不支持该调用并直接返回 `0xe00002c7 (kIOReturnUnsupported)`，导致系统设置改密和 `passwd` 均报 `ODErrorCredentialsOperationFailed`。

**解决方法（在平板 macOS 终端执行一次即可）：**
```sh
sudo dscl . -append /Users/unixnu AuthenticationAuthority ";DisabledTags;SecureToken"
```
执行后，**系统设置 → 更改登录密码** 以及终端 `passwd` 都会直接恢复正常，无需手动改写 `ShadowHashData`。

### 二、启用 `MinimalAppleACM` + `MinimalAppleSEP` 密码自动同步（`acm=3 sep=3`）

如果你在启动参数中启用了 `acm=3 sep=3`（图形化密码授权与 `keybag 3` 校验），建议安装配套的用户态 OpenDirectory 同步守护（`tools/sep/`），这样你在系统设置改密后会在 ~45 ms 内自动热更新 `MinimalAppleSEP` 中的 PBKDF2-SHA512 校验哈希（全程不落明文）：

```sh
# 在平板端编译并安装（需已安装 Xcode CLT / clang）：
clang -O2 -Wall -framework IOKit -framework CoreFoundation \
    tools/sep/uke-sep-tool.c -o /usr/local/bin/uke-sep-tool
sudo codesign -s - -f /usr/local/bin/uke-sep-tool

sudo cp tools/sep/com.uke.sep-sync.plist /Library/LaunchDaemons/
sudo chown root:wheel /Library/LaunchDaemons/com.uke.sep-sync.plist
sudo chmod 644 /Library/LaunchDaemons/com.uke.sep-sync.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/com.uke.sep-sync.plist

# 查看同步与 keybag 3 状态
sudo /usr/local/bin/uke-sep-tool status
```

### 三、在 macOS 终端内通过 Gunyah EL2 启动 ARM64 Linux（`uke-vmm`）

启动参数加入 `gunyah-probe=1`（开机早期预留 64 MiB 连续物理池，可用 `gunyah-pool-mb=<N>` 调整或 `gunyah-pool-mb=0` 关闭），在平板端编译 `uke-vmm`：

```sh
clang -O2 -Wall -Wextra -pthread -framework IOKit -framework CoreFoundation \
    tools/gunyah/uke-vmm.c -o /usr/local/bin/uke-vmm
sudo codesign -s - -f /usr/local/bin/uke-vmm

# 查看虚拟化能力与运行内置 EL1 自检
/usr/local/bin/uke-vmm info
/usr/local/bin/uke-vmm selftest

# 启动双核 ARM64 Alpine Linux（退出可输入 poweroff -f 或按 Ctrl-A 再按 X）
/usr/local/bin/uke-vmm linux /Users/Shared/linux/Image \
    --initrd /Users/Shared/linux/initramfs.cpio.gz \
    --mem-mb 64 --cpus 2
```

### 四、常用启动参数与实时遥测

- **推荐额外启动参数**：`gpu-metal=2 dpu-ubwc=2 acm=3 sep=3 gunyah-probe=1`
- **实时遥测命令**：
  ```sh
  sysctl hw.pagesize hw.memsize hw.unixnu_dpu_ubwc_scanout \
         kern.unixnu_dpu9_ubwc_diag kern.unixnu_gpu_dcvs kern.unixnu_cpu_sched \
         vm.swapusage vm.swapin_iotier_boost vm.swapin_iotier_grants
  ```

---

## 2. 仓库结构与关联项目

- `board.toml` / `feeds.toml` / `dts/uke.dts`：板级配置、组件钉版本、SM7675 设备树与动态内存回收映射。
- `package/`：板级内核驱动与探针（`UkeDpu9Backend.cpp`、`UkeGunyah*`、`GpuPowerProbe.cpp`、`CpuFreqProbe.cpp`、`UkeAudioProbe.cpp`、`WifiAth11k.cpp`、`WifiAwdl.{cpp,h}`、`KeyboardCover.cpp`、`AppleARMBacklight.cpp`、`UkeSleep.cpp`、`minimal-appleacm/`、`minimal-applesep/` 等）。
- `drivers/`：板级驱动树（`Adreno740`、`GopFramebuffer`、`ShengUfs`、`ArmCpu`、`Ath12kWifi`、`NativeNovatekTouch`、`QcaBluetooth`、`QcomDwc3`、`QcomIris` 等）。
- `patches/exp-16k/`：16 KiB macOS 专用 XNU/驱动补丁集。
- `tools/sep/` 与 `tools/gunyah/`：用户态配套工具（`uke-sep-tool`、`com.uke.sep-sync.plist`、`uke-vmm`、`uke_hv.h`、`virtio_blk.h`）。

---

## 3. 合规声明

本仓库严格遵守 [UniXNU](https://github.com/UniXNU/UniXNU) 开源合规准则，**绝不分发任何 Apple 或 Qualcomm 私有二进制资产**（IPSW、KDK、trust cache、Data seed、原厂固件或整机备份）。
