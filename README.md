# macOS-ForUke

Device repository for **Xiaomi Pad 7 / POCO Pad X1 (`uke`, Qualcomm SM7675 "Cliffs", Adreno 732, 8 GiB RAM)** running **macOS 27.3 (`26C5035r`, profile `macos-27.3-uke`)** through UEFI + UniXNU with a locally cross-built 4 KiB arm64e/PAC XNU kernel.

## Current Hardware-Verified Status (2026-12-06 · `bt202i`)

| Area | Status | Hardware Evidence (`bt200`–`bt202i`) |
| --- | --- | --- |
| **Memory (8 GiB Device)** | ✅ **7.20 GiB usable** | Upstream R16 dynamic memory reclaim (`DarwinBoot@59fcf5d` + `.lzma` + `BsData` high-window fix + low-bank outside memory adoption + `trust_ui_vm`/`oem_vm`/`mpss` reclaim): `hw.memsize = 7,734,411,264` B (**7.203 GiB / 7.73 GB**, 90.0% of 8 GiB RAM, +2.45 GiB over 4.75 GiB), desktop free memory **54%** |
| **Kernel & R16 Wave 1** | ✅ Hardware-verified | 4 KiB arm64e/PAC XNU (`stubbed=0`), synced all 13 upstream PR #348 VM/arm64e patches (`lazy-cow`, `idle-compressor` 4K fix, `pageout-balance`, `memorystatus-clean-warn`, `vm-stats-ratelimit`, 6× `arm64e` PIPT/pmap/TG patches, `window-outside-memory-adoption`), `kern.maxvnodes=32768` |
| **Desktop, Metal & OpenGL** | ✅ Hardware-verified | Full macOS 27.3 GUI (`WindowServer`), `UniXNU/AdrenoMetal@bfb49d4e` + `UniXNU/Adreno740` PR #36 (batch cache maintenance + `AppleMetalOpenGLRenderer` OpenGL-Over-Metal broker) + GPU DCVS (`500↔950 MHz fail=0`), Safari ready on boot |
| **Display, P3 & Backlight** | ✅ Hardware-verified | `UniXNU/GopFramebuffer` PR #14 (120 Hz latch-up escape + `relbufinfo`) + MDP hardware zero-copy direct scanout (`UKE DPU: flips=1781 maps=3 fail=0 slow=0`) + Display P3 chromaticity + dual KTZ8866 backlight (`15%–90%` macOS slider) |
| **Quad Speakers (Audio)** | ✅ Hardware-verified | 4×FS19xx amplifiers (`0x34–0x37`, QUP1 SE3 I2C) + AudioReach 4ch TDM (`LPAIF_VA`) + `ShengAudioService` + `ShengAudio.driver` (`Transport: Built-in`, `aud(st=5 fs=4 id=29002900)`, video playback & hardware volume keys working) |
| **CPU / L3 DVFS** | ✅ Hardware-verified | `CpuFreqProbe.cpp` (`cpufreq=4`) + `UniXNU/ArmCpu` PR #8 + `zzye-sheng-cpu-idle.patch`: SM7675 A520 (`1900 MHz`) / A720 (`2611 MHz`) / X4 (`1651↔2803 MHz`) + L3 (`1593 MHz`) + Touch Boost |
| **Wi-Fi, Bluetooth & SSH** | ✅ Hardware-verified | WCN6750 Wi-Fi (`Ath12kWifi`, `en0` DHCP + passwordless root SSH) + `QcaBluetooth` (3 Mbaud, IBS sleep disabled + TX FIFO drain, continuous Bluetooth audio without drops) |
| **Touch, Buttons & USB** | ✅ Hardware-verified | NT36532 native macOS multi-touch (`touch-hid=1`), `ButtonProbe` (`0x0C` Consumer volume keys), `QcomDwc3` USB OTG (`usb=1`), ADSP `battmgr` battery/charging telemetry |
| **Persistent Logs** | ✅ Hardware-verified | `userdata` tail 32 MiB ring buffer (`sheng-log=1`) + periodic `UKE CPUFREQ` / `UKE DPU` / `UKE GPU` / `UKE MEM` telemetry |
| **Keyboard Cover** | 🟡 Compiled & PAC-audited | `nanosic,803` / `WN8030` + awake polarity/edge-FIFO + stock QTEE `devauth` TA auth; 74-slot PAC vtable verified (awaiting hardware delivery) |

---

## 1. Repository Architecture

This repository is the **device** layer for `uke` in the UniXNU format-2 layout (`schema_version = 2`):

- `board.toml`: OS profile (`macos-27.3-uke`), component selection, dynamic memory window / outside-memory exclusion map, payload & ADT configuration, kernel boot arguments.
- `dts/uke.dts`: SM7675 / `uke` device tree (`dram_base = 0x80000000`, `dram_size = 0x80000000` for full low+high bank outside-memory adoption).
- `package/`: board-side kernel probes & drivers (`UkeAudioProbe.cpp`, `ShengAudioReach.{c,h}`, `ShengAudioService.cpp`, `AppleARMBacklight.cpp`, `BacklightProbe.cpp`, `ButtonProbe.cpp`, `CpuFreqProbe.cpp`, `GpuPowerProbe.cpp`, `LegacyDisplayProbe.cpp`, `TouchProbe.cpp`, `WifiProbe.cpp`, `BluetoothProbe.cpp`, `UkeUsbBoard.cpp`, `UkeLastLog.c`, etc.).
- `drivers/`: board-side driver trees (`Adreno740`, `ArmCpu`, `Ath12kWifi`, `NativeUfs`, `NativeNovatekTouch`, etc.).
- `scripts/` & `.github/workflows/`: Linux cross-build & macOS CI helper scripts (accelerator, legacy display, Bluetooth, GPU addon).

### Related Repositories

| Layer | Repository | Branch / Role |
| --- | --- | --- |
| **Core** | [`TongHuaQWQ/UniXNU`](https://github.com/TongHuaQWQ/UniXNU) (fork of [`UniXNU/UniXNU`](https://github.com/UniXNU/UniXNU)) | `macos` — `./unixnu` build driver, `macos-27.3-uke` XNU patch series (including R16 Wave 1) |
| **Device** | [`TongHuaQWQ/macOS-ForUke`](https://github.com/TongHuaQWQ/macOS-ForUke) (this repo) | `main` / `bluetooth-on-macos` — `uke` board config, DTS, drivers & probes |
| **Bootloader** | [`TongHuaQWQ/DarwinBoot`](https://github.com/TongHuaQWQ/DarwinBoot) (fork of [`UniXNU/DarwinBoot`](https://github.com/UniXNU/DarwinBoot)) | `r16-uke` — `DarwinBoot@59fcf5d` + `.lzma` kernel loader + `BsData` high-window sizing fix |
| **SoC** | [`Allenwdk/UniXNU-sm7675-common`](https://github.com/Allenwdk/UniXNU-sm7675-common) | SM7675 shared SoC platform layer |
| **UEFI** | [`Allenwdk/uefi-uke`](https://github.com/Allenwdk/uefi-uke) (Mu-Silicium fork) | `uke` UEFI firmware (`SILICIUM_UEFI.fd` + `MemoryMapLib.c` reclaiming `trust_ui_vm`/`oem_vm`/`mpss`) |

---

## 2. 8 GiB Physical Memory Map & 7.20 GiB Reclaim Summary

On SM7675 `uke` (8 GiB RAM), DRAM is split across a 30 GiB hole into a 2 GiB low bank (`0x80000000–0x100000000`) and a 6 GiB high bank (`0x880000000–0xA00000000`):

- **High bank (`0x880000000–0xA00000000`, 6 GiB)**: XNU primary window (`owned_memory_excluded_ranges = 16`, `loader_inputs = true`), plus `DarwinDynamicHighWindowSize` counting `EfiBootServicesData` (+136 MiB).
- **Low bank (`0x80000000–0x100000000`, 2 GiB)**: Adopted via `window-outside-memory-adoption` (`owned_memory_outside_ranges = 64`), plus UEFI `MemoryMapLib.c` reclaiming stock-reusable `trust_ui_vm_region` (68 MiB) / `oem_vm_region` (76 MiB) and stock-disabled `mpss_region` (204 MiB body with 1 MiB top guard).
- **Explicitly protected low-bank carveouts in `board.toml` (`owned_memory_outside_reserved`)**:
  - `0xa7000000:0x010c0000` (UEFI FD / Stack / HLOS)
  - `0xae000000:0x0a000000` (loader initrd + UEFI RtData + ABL initrd)
  - `0xc8000000:0x02000000` (GPU GMU Pool)
  - `0xd0000000:0x00010000` (`UkeAudioProbe` ADSP DMA buffer)
  - `0xe5400000:0x01040000` (`splash_region` tail)
- **Result**: `hw.memsize = 7,734,411,264` B (**7.203 GiB / 7.73 GB**, 90.0% of physical 8 GiB RAM), leaving ~674 MiB of irreducible hardware/firmware carveouts (HYP/SMEM/QTEE/ADSP/WPSS/GOP/GMU/pram) and ~120 MiB of low-ROI/risky tail.

---

## 3. Build & Flash Overview

### Kernel & Payload Build

- **Local Linux cross-build** (recommended, ~3–5 min incremental): uses `UniXNU` + clang-23/cctools-port Linux XNU toolchain with `XNU_NATIVE_ADRENO=1 UNIXNU_XNU_TARGET=macosx`.
- **GitHub Actions CI**: `.github/workflows/build-kernel-min.yml`, `build-macos27-gpu-addon.yml`, `build-macos27-bt-helpers.yml`.
- **Firmware & Payload**:
  ```sh
  ./unixnu build payload -D ../macOS-ForUke --kernel <kernel.macho>
  ./unixnu build firmware --uefi ../uefi-uke -D ../macOS-ForUke \
      --local-module driver:DarwinBoot=../DarwinBoot
  ./unixnu bootimg -D ../macOS-ForUke --uefi ../uefi-uke --dtb <firmware.dtb>
  ./unixnu vendor_boot -D ../macOS-ForUke --ramdisk <payload.img>
  ```

### Flashing (Paired Images)

`boot_a` (UEFI + `DarwinBoot`) and `vendor_boot_a` (kernel + payload) must always be flashed as a matched pair:

```sh
fastboot --set-active=a
fastboot flash boot_a        boot-round-<tag>.img
fastboot flash vendor_boot_a vendor_boot_round-<tag>.img
fastboot reboot
```

To restore stock Android / TWRP:

```sh
fastboot flash boot_a        stock-boot_a.img
fastboot flash vendor_boot_a stock-vendor_boot_a.img
fastboot reboot
```

---

## 4. Known Gaps & Next Steps

1. **Microphone input & speaker EQ**: Add AudioReach microphone capture graph and fine-tune quad-speaker balance.
2. **HiDPI multi-scale resolutions**: `NativeLegacyDisplay` currently operates on a fixed `3200×2136` source canvas; multi-scale HiDPI requires source layer scaling in `DpuProbe` / `NativeLegacyDisplay`.
3. **Keyboard cover hardware test**: Validate `nanosic,803` / `WN8030` once physical hardware arrives.
4. **Upstream PRs**: Upstream `uke` quad-speaker audio, `DarwinBoot` `.lzma` + `BsData` fix, and R16 memory config to `Allenwdk/UniXNU-uke` / `UniXNU`.

---

## 5. Compliance & Disclaimer

This repository follows [UniXNU](https://github.com/UniXNU/UniXNU) open-source compliance rules and **never distributes proprietary Apple or Qualcomm binaries** (IPSW, KDK, trust cache, Data seed, vendor firmware, or device backups).
