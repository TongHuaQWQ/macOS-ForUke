# UniXNU-uke-macOS

> **Primary Recommended Target: Native 16 KiB Pages (`exp16k-r81b`, 2026-12-26)** — Bare-metal native **macOS 27.3 ("Golden Gate", `26C5035r`)** on **Xiaomi Pad 7 / POCO Pad X1 (`uke`, Qualcomm SM7675 / Snapdragon 7+ Gen 3, Adreno 732, 8 GiB RAM)** via UEFI & [UniXNU](https://github.com/UniXNU/UniXNU). **Not an emulator or remote desktop** — macOS boots and runs natively on the Snapdragon silicon with **16 KiB ARM64 pages (`hw.pagesize = 16384`)**.

[中文文档 (README.zh-CN.md)](README.zh-CN.md) · [UniXNU Official Building Guide](https://unixnu.com/building) · [Device Repository Spec](https://unixnu.com/porting/device-repository)

> [!IMPORTANT]
> **No Proprietary Assets Distributed:** This repository contains **only** board configuration, device trees, open-source drivers/probes, build scripts, and patches. Apple IPSW / KDK / trust cache / Data seed and Qualcomm signed firmware binaries (`gen71100`, modem, ADSP, WCN6750, sensors) must be supplied locally from your own device/Apple downloads and are never committed to any repository.

---

## 1. Hardware-Verified Status (2026-12-26 · Native 16 KiB `exp16k-r81b`)

| Area | Status | Hardware Evidence (`exp16k-r1`–`r81b`) |
| --- | --- | --- |
| **Native 16 KiB Kernel, 3-Cluster AMP & HW Crypto** | ✅ **CPU `1,302` / `3,925`** | Native ARM64 **16 KiB** pages (`hw.pagesize=16384`, `TG0=2/TG1=1`, `T0SZ=T1SZ=17`, 32 KiB kernel stacks) + native **`1P (Cortex-X4 2.8 GHz) + 4M (A720) + 3E (A520)`** 3-cluster scheduling (`csw_needed` / `thread_select` dual-gate X4 up-migration) + official EL0 `SSBS=1` + ARMv8 `AES/SHA1/SHA256/PMULL` crypto + **7.19 GiB RAM** (`7,717,634,048 B`) & encrypted UFS swap policy. Geekbench 6.7.3: **Single-Core `1,302` (+56.5%), Multi-Core `3,925` (+54.1%, ~80.9% of stock Android)** |
| **Adreno 732 GPU, `NativeMetal V2` A732 v2 & `Adreno740@f24b2ab`** | ✅ **Metal `10,516`** | Adreno 732 (`0x43030b00` / FD735) running **`TongHuaQWQ/NativeMetal@211c5f8`** (`feat/uke-a732-v2-perf`: dirty-domain GMEM preamble, omit per-tile WFI on A732, Compute `TILE6_3`/Heap UBWC, `has_early_preamble`, `8×1 MiB` LRZ, short present, small FB-fetch SYSMEM + upstream `#111`/`#124`/`#126`) + **`Adreno740@f24b2ab`** (default `owned_coherent=1`, IFPC/SMMU/UBW0 fixes) + **3.2 MiB GPU LLCC** + 9-step DCVS (`500↔950 MHz`). Geekbench 6 Metal: **`10,516`** (`UKE GPU1: F0`, `temp=34.9°C`) |
| **SM7675 DPU 9.x 3-Layer, HW VSync, True Tone & Auto-Brightness** | ✅ **Hardware-verified** | Official `GopFramebuffer@379eaa8` + `#30` **3-layer hardware composition** (`VIG0/VIG1` UBWC 4.0 + `DMA0` hardware cursor, `kPlanSlots=256`, zero `Swap Queue` stalls) + **INTID 115 HW VSync IRQ** (3-part compositing fix: `disp_rej rej=0`, `ubwc_diag errs=0`) + native `CoreBrightness` dual-half `DSPP0/1` PCC 4.0 True Tone & Night Shift + `STK3BCX` auto-brightness + 800-nit linear backlight + 7-tier VFP `30–144 Hz` & 4-way auto-rotation |
| **SM7675 Iris 3.0 VPU (`QcomIris@3944d59`)** | ✅ **444 MHz VPU** | Hardware-verified `UKE Iris: PAS and HFI startup and shutdown passed (mvs0=444 MHz)`, `kern.vt_paravirt=2`, `VTIsHardwareDecodeSupported(avc1=True, hvc1=True, av01=False)` — strictly clamped to SM7675 specs (`4096×4096` / `34,560 MB`, AV1 disabled to match silicon, `UBWC_HBB=15`, 10-bit `256`-byte alignment) |
| **Storage (UFSHCI 4.0 MCQ)** | ✅ **3.22 GB/s read** | Native 8-queue lock-free UFSHCI 4.0 MCQ engine (`drivers/ShengUfs/UfsMcq.h`, `gear=5/5 lanes=2/2 ver=0x400 mcq=1 wb=1/6144`) + `ShengUfs#21` 16 KiB `PAGE_SIZE` alignment: `SEQ 1M QD=24` read **3215.5 MB/s**, `QD=16` write **2845.7 MB/s**, 4K random read **80,298 IOPS** |
| **Audio, Mic, Wi-Fi, AWDL & BT** | ✅ **Hardware-verified** | 4×FS19xx quad speakers (`LPAIF_VA` 4ch TDM) + WCD939x SoundWire mic (`48 kHz`, ~30 ms latency) + WCN6750 (`ath11k` AHB WB-IS coherent DMA, `awdl0` active) + `QcaBluetooth` (3 Mbaud BT audio) |
| **Keyboard Cover, Trackpad & Sleep** | ✅ **Hardware-verified** | `nanosic,803` / `WN8030` + stock QTEE `devauth` TA (`__UNIXNU_RO,__firmware`, zero 60 s disconnects) + `UkeMagicTrackpad` (`120.0 Hz` native `AppleMultitouchDriver`) + true deep sleep (`CPU 1->0`), magnetic lid sleep/wake, clean reboot & power-off |
| **GUI Auth, SEP & Gunyah EL2 VMM** | ✅ **Hardware-verified** | Fail-Closed `MinimalAppleACM` (`acm=3`) + `MinimalAppleSEP` (`sep=3`, read-only QTEE + UFS RPMB) + `AppleKeyStoreState@2051df3` + `UkeGunyahService` ABI v2 (`gunyah-probe=1`, 16K host → 4K ARM64 Linux SMP) |

---

## 2. Build & Flash Guide (UniXNU Official Format-2 Workflow)

Follows the official [UniXNU Building Guide](https://unixnu.com/building). Native **16 KiB (`exp16k`)** is the primary target.

### 2.1 Prerequisites

1. **Host OS**: macOS (Apple Silicon recommended, Xcode CLT installed) or Linux with the UniXNU cross-toolchain (`scripts/linux/setup-toolchain.py`; note `seed-data-grow` / `hdiutil` steps require macOS).
2. **Unlocked Xiaomi Pad 7 / POCO Pad X1 (`uke`)** with a **full partition backup** (especially stock `boot_a.img` and `vendor_boot_a.img` for recovery).
3. **Local Private Inputs** (configured in ignored `UniXNU/unixnu.local.toml` and `UniXNU-uke-macOS/local.toml`, never committed):
   - Apple macOS 27.3 (`26C5035r`) IPSW / decompressed `kernelcache` & stock trust cache
   - Owner Data seed & device `unique-chip-id`
   - Extracted stock `uke` firmware per `proprietary-files.txt` (`gen71100` GPU/GMU, `vpu30_2v.mbn`, ADSP, WCN6750, BT, sensors)

### 2.2 Clone Repositories

```sh
mkdir -p ~/unixnu-work && cd ~/unixnu-work

# 1. UniXNU core build system
git clone https://github.com/UniXNU/UniXNU.git

# 2. This device repository (Primary Native 16K macOS for uke)
git clone https://github.com/TongHuaQWQ/UniXNU-uke-macOS.git

# 3. UEFI firmware (Mu-Silicium uke + 32 MiB-aligned DarwinBoot for 16K)
git clone -b uke https://github.com/TongHuaQWQ/uefi-uke.git
```

### 2.3 Extract Device Firmware & Prepare Apple Inputs

All proprietary files stay local under `.cache/firmware/` (gitignored) and are verified by SHA-256 against [`proprietary-files.txt`](proprietary-files.txt):

1. **Extract Qualcomm / Board Firmware from Your `uke` Stock ROM or Backup**:
   - Pull `boot_a.img`, `vendor_boot_a.img`, `vendor_a.img`, `odm_a.img`, `modem_a.img`, `bluetooth_a.img`, and `dsp_a.img` from your own tablet (via TWRP / root `adb`) or an official Xiaomi Pad 7 (`uke`) Fastboot ROM (`payload-dumper-go` / `7z` / `mount -o loop` / `fsck.erofs --extract`).
   - Place the required blobs per [`proprietary-files.txt`](proprietary-files.txt) (GPU triplet `gen71100_gmu.bin` / `gen71100_sqe.fw` / `gen71100_zap.mbn` from `/vendor/firmware` & `/odm/firmware`, Novatek touch firmware `novatek_nt36532_o82_fw_{csot,tm}.bin`, Iris VPU `vpu30_2v.mbn`, WCN6750 Wi-Fi, BT `msbtfw12.*`/`msnv12.bin`, and `/vendor/etc/sensors/config` + `/odm/etc/sensors/config`), or run UniXNU's `scripts/extract-files.py`.
2. **Prepare Apple macOS 27.3 (`26C5035r`) Inputs**:
   - Follow the [UniXNU Official Building Guide](https://unixnu.com/building) to obtain the matching IPSW, extract the decompressed `kernelcache` & `static-trustcache.bin`, prepare your owner Data seed on a macOS host, and record your board's `unique-chip-id`.
3. **Using an AI Coding Assistant (Agent) to Set Up**:
   - If you use an AI assistant (Claude Code, Codex, Cursor, Antigravity, etc.) to assist with extraction and building, ask it to read `AGENTS.md`, `proprietary-files.txt`, `board.toml`, `local.toml.example`, and [unixnu.com/building](https://unixnu.com/building) first. It can automate extracting blobs from your local stock ROM/backup, verify every SHA-256 against `proprietary-files.txt`, and populate your local `local.toml` — while keeping all proprietary binaries strictly outside Git.

### 2.4 Configure & Fetch Feeds

```sh
cd ~/unixnu-work/UniXNU

# Copy and fill machine-local paths (IPSW, trust cache, firmware, unique-chip-id)
cp ../UniXNU-uke-macOS/local.toml.example ../UniXNU-uke-macOS/local.toml
# Edit ../UniXNU-uke-macOS/local.toml with your local paths

# Fetch pinned SoC & driver feeds declared in feeds.toml
./unixnu fetch -D ../UniXNU-uke-macOS
```

### 2.5 Build Kernel, Payload & `vendor_boot`

```sh
cd ~/unixnu-work/UniXNU

# 1. Build 16 KiB XNU kernel & board driver archives
./unixnu build kernel -D ../UniXNU-uke-macOS

# 2. Prelink kernelcache, build ADT & pack 80 MiB FAT payload
./unixnu build payload -D ../UniXNU-uke-macOS \
  --kernel-arg gpu-metal=2 \
  --kernel-arg dpu-ubwc=2 \
  --kernel-arg acm=3 \
  --kernel-arg sep=3 \
  --kernel-arg gunyah-probe=1 \
  --kernel-arg gunyah-cma-mb=2048

# 3. Wrap payload into vendor_boot.img (must stay <= 96 MiB)
./unixnu vendor_boot -D ../UniXNU-uke-macOS \
  --stock /path/to/stock/vendor_boot_a.img \
  --ramdisk out/uke/macos-27.3-uke/uke-macos/payload/payload.img \
  -o out/vendor_boot-uke-16k.img
```

> **NativeMetal A732 v2 Frontend**: Build from [`TongHuaQWQ/NativeMetal`](https://github.com/TongHuaQWQ/NativeMetal) branch `feat/uke-a732-v2-perf` (`211c5f8`), sign with 4 KiB CodeDirectory, append its CDHash into your local trust cache, and pack into `gpuaddon` before running `build payload`.

### 2.6 Build Paired UEFI `boot.img` (32 MiB-Aligned for 16K)

```sh
cd ~/unixnu-work/UniXNU

# Build DEBUG SILICIUM_UEFI.fd (keep TARGET=DEBUG and PcdUkeUsbHandoff=1)
./unixnu build firmware -D ../UniXNU-uke-macOS --uefi ../uefi-uke

# Pack boot.img (empty ramdisk; payload lives in vendor_boot)
./unixnu bootimg -D ../UniXNU-uke-macOS \
  --uefi ../uefi-uke \
  --ramdisk none \
  -o out/boot-uke-16k.img
```

### 2.7 Flash & Return to Android

Always flash **paired** `boot` (UEFI) and `vendor_boot` (payload). **Do not wipe `userdata`** unless initializing the macOS root/Data image for the first time:

```sh
# Flash macOS 16K (paired boot + vendor_boot)
fastboot flash boot_a out/boot-uke-16k.img
fastboot flash vendor_boot_a out/vendor_boot-uke-16k.img
fastboot set_active a
fastboot reboot
```

**Return to stock Android** (restore stock `boot_a` & `vendor_boot_a` from your backup):
```sh
fastboot flash boot_a /path/to/stock/boot_a.img
fastboot flash vendor_boot_a /path/to/stock/vendor_boot_a.img
fastboot reboot
```

---

## 3. Post-Install Setup & Troubleshooting

### 3.1 Changing Login Password / Fixing `AKS Code: 0xe00002c7`

On macOS 27.3, a freshly provisioned admin user (`unixnu`) has no SecureToken yet. Run once on the tablet so **System Settings → Change Password** and `passwd` update ShadowHash directly:

```sh
sudo dscl . -append /Users/unixnu AuthenticationAuthority ";DisabledTags;SecureToken"
```

### 3.2 `MinimalAppleACM` + `MinimalAppleSEP` Password Auto-Sync (`acm=3 sep=3`)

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

### 3.3 4-Way Auto-Rotation (`uke-rotationsync`) & Gunyah EL2 Linux (`uke-vmm`)

```sh
# Auto-rotation daemon
clang -O2 -fobjc-arc -framework Foundation -framework IOKit -framework CoreGraphics \
  tools/rotationsync/uke-rotationsync.m -o /usr/local/bin/uke-rotationsync
sudo codesign -s - -f /usr/local/bin/uke-rotationsync

# Gunyah EL2 4K ARM64 Linux VMM
clang -O2 -Wall -Wextra -pthread -framework IOKit -framework CoreFoundation \
  -Ipackage tools/gunyah/uke-vmm.c -o /usr/local/bin/uke-vmm
sudo codesign -s - -f /usr/local/bin/uke-vmm
/usr/local/bin/uke-vmm info && /usr/local/bin/uke-vmm selftest
```

### 3.4 Live Kernel Diagnostics (`sysctl`)

```sh
sysctl hw.pagesize hw.memsize \
       hw.unixnu_dpu_ubwc_scanout kern.unixnu_dpu9_ubwc_diag \
       kern.unixnu_disp_rej kern.unixnu_dpu9_dma_diag \
       kern.unixnu_gpu_dcvs kern.unixnu_cpu_sched kern.vt_paravirt \
       vm.swapusage vm.swapin_iotier_boost
```

---

## 4. Repository Structure & Related Repositories

| Path | Contents |
| --- | --- |
| `board.toml` | OS profile (`macos-27.3-uke`), memory map, ADT & kernel boot arguments |
| `feeds.toml` | Pinned SoC, driver and platform source revisions |
| `dts/uke.dts` | SM7675 / `uke` device tree (`dram_base = 0x80000000`, full 7.19 GiB adoption) |
| `package/` | Board-side drivers & probes (`UkeDpu9Backend`, `UkeDpu9Sysctl`, `UkeGunyah*`, `UkeAudioProbe`, `GpuPowerProbe`, `CpuFreqProbe`, `WifiAth11k`, `WifiAwdl`, `KeyboardCover`, `AppleARMBacklight`, `UkeSleep`, `minimal-appleacm`, `minimal-applesep`) |
| `drivers/` | Board driver trees (`Adreno740`, `AppleKeyStoreState`, `GopFramebuffer`, `QcomIris`, `ShengUfs`, `ArmCpu`, `Ath12kWifi`, `QcaBluetooth`, `QcomDwc3`, etc.) |
| `patches/exp-16k/` | 16 KiB kernel, memory/swap & codesign patch series |
| `tools/` | macOS userland tools (`tools/sep/`, `tools/rotationsync/`, `tools/gunyah/`) |

| Layer | Repository | Branch / Role |
| --- | --- | --- |
| **Core** | [`UniXNU/UniXNU`](https://github.com/UniXNU/UniXNU) / [`TongHuaQWQ/UniXNU-upstream`](https://github.com/TongHuaQWQ/UniXNU-upstream) | Core builder, ARM64 support & upstream PRs |
| **Device (macOS 16K)** | [`TongHuaQWQ/UniXNU-uke-macOS`](https://github.com/TongHuaQWQ/UniXNU-uke-macOS) (this repo) | `main` — **Primary Native 16 KiB** macOS 27.3 `uke` device repository |
| **Device (Upstream Fork)** | [`Allenwdk/UniXNU-uke`](https://github.com/Allenwdk/UniXNU-uke) / [`TongHuaQWQ/UniXNU-uke`](https://github.com/TongHuaQWQ/UniXNU-uke) | Official upstream `uke` device repo & PR fork |
| **Metal Frontend** | [`TongHuaQWQ/NativeMetal`](https://github.com/TongHuaQWQ/NativeMetal) (fork of [`UniXNU/NativeMetal`](https://github.com/UniXNU/NativeMetal)) | `feat/uke-a732-v2-perf` (`211c5f8`) — Adreno 732 v2 specialization (Metal `10,516`) |
| **Bootloader** | [`TongHuaQWQ/DarwinBoot`](https://github.com/TongHuaQWQ/DarwinBoot) (fork of [`UniXNU/DarwinBoot`](https://github.com/UniXNU/DarwinBoot)) | `r16-uke` — `.lzma` loader + 32 MiB 16K alignment |
| **SoC** | [`Allenwdk/UniXNU-sm7675-common`](https://github.com/Allenwdk/UniXNU-sm7675-common) | SM7675 shared SoC platform layer |
