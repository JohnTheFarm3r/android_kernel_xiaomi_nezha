# Kernel for the Xiaomi 17 Ultra (nezha, SM8850)

Linux 6.12.92, Android 16 GKI (KMI 6), with the Qualcomm and Xiaomi drivers for this phone in `techpack/`.

## Sources

| Part | Source | Version |
| --- | --- | --- |
| Kernel | Google, `android16-6.12-2026-09` | b2cdfe5a0a81, unmodified |
| Platform drivers, `techpack/soc` | Qualcomm | KERNEL.PLATFORM.5.0.r47-03700-kernel.0 |
| Camera | Qualcomm | CAMERA.LA.6.0.r1-15800-kaanapali.0 |
| Display | Qualcomm | DISPLAY.LA.6.11.r2-01100-kaanapali.0 |
| Video | Qualcomm | VIDEO_HANDSET.LA.1.0.r10-00300-kaanapali.0 |
| Graphics | Qualcomm | GRAPHICS.LA.16.1.r10-00300-kaanapali.0 |
| Audio | Qualcomm | AUDIO_IOT.LNX.1.0.r2-00300-kaanapali.0 |
| Wi-Fi | Qualcomm | WLAN.LA.2.0.r3-11100-kaanapali.0 |
| Xiaomi drivers and changes | Xiaomi, MiCode | `*-w-oss` branches |

The commit that adds a part names its repository and exact commit. Qualcomm's code is the base. From Xiaomi's code only
what Qualcomm does not have was added. Drivers that Xiaomi has not published are listed under "Drivers without published
source".

## Ported from Xiaomi

- Platform: changes to the WALT scheduler, USB, haptics, flash LED, DMA heaps, remoteproc and debug drivers.
- Platform, Xiaomi's own drivers: fingerprint, IR, time of flight sensor, CS40L26 haptics, memory and kernel monitors,
  boot and crash logging.
- Camera: zoom, OIS, actuator and sensor changes, CSI PHY settings, `mi_cam`, `cameralog`, `cameramsger`.
- Display: `mi_disp` (panel features, local high brightness) and panel changes.
- Touch: `xiaomi_touch` and `synaptics_tcm2`.
- Audio: `tas25xx`, `aw882xx` and `sia91xx` amplifiers.
- Wi-Fi: P2P header compression, power saving and channel selection changes.

## Drivers without published source

Xiaomi ships 116 modules for this phone as binaries only. 73 of them are written new in `techpack/soc` and replace the
stock modules. They keep the sysfs nodes, device tree bindings and exported symbols of the stock modules that are in
use.

- Charging: the `mca` framework (42 modules: charger, battery and fuel gauge logic, PD and QC protocols, charge pump,
  wireless and reverse wireless charging, protection monitors), `charger_partition`, `qcom_adsp_pd_protocol`.
- Charging chips: `bq27z561` fuel gauge, `sc8581` charge pump, `sc96281` wireless charger, `hl7603` boost converter.
- Satellite modem: `gpio-tiantong-dxs702`, `hl7603-regulator`, `et5907mv-regulator`.
- Other hardware: `focus_ring_bridge` (camera ring), `stm_st54se_gpio` (secure element), `gpio-mi-t1`, `jtag-io`.
- Secure VM: `mitee_dlkm`.
- Platform: `hwid`, `miev`, `mi-power`, `mi_thermal_interface`, `bootinfo`, `hardwareinfo`, `powersave`.
- Memory: `mi_reclaim`, `mi_mempool`, `mi_wmark`, `unfairmem`, `scene_swappiness`, `dynamic_readahead`, `mi_proc_exit`,
  `rss_monitor`, `mi_wq_dynamic_priority`.
- Network: `miicmpfilter`.

Still stock: `sc7601`, `sc8531` and `nuvolta_1671`. My phone is the Chinese version and does not have these chips, so I
could not test them. The stock modules are packed unchanged.

Left out: the other 40 modules. Only HyperOS uses them (process freezer, scheduler and game tuning, telemetry, network
acceleration), or no device on this phone binds to them.

## Other changes

- `ufs-qcom` contains the UFS core. The bootloader disables the one in the kernel image.
- `btpower` and `cnss2` choose the Bluetooth radio and the Wi-Fi board file by the sales region of the phone.
- `mitee_dlkm` carries its own copy of the TEE core, because the GKI kernel is built without `CONFIG_TEE`.
- `sc96281` loads the receiver firmware with `request_firmware()`. The firmware is not included, without it no update
  is done.
- The camera drivers wait for the request manager device before they bind.
- DisplayPort uses Qualcomm's altmode handling, without Xiaomi's retry loop and EDID reconnect.
- `perf_limit` is new: it limits the lowest and highest CPU frequency of each cluster and the highest GPU frequency,
  set in `/sys/kernel/perf_limit`.
- `mca_strategy_buckchg` takes up to 3 A at 5 V from a PPS charger while the charge limit holds charging, so the charger
  can power the phone alone.

## Build

Needs `repo` and an x86_64 Linux host.

```
mkdir nezha && cd nezha
repo init --depth=1 -u https://git.codelinaro.org/clo/la/kernelplatform/manifest.git \
    -b refs/tags/KERNEL.PLATFORM.5.0.r47-03700-kernel.0 -m KERNEL.PLATFORM.5.0.r47-03700-kernel.0.xml
mkdir .repo/local_manifests
cp <this repository>/techpack/nezha.xml .repo/local_manifests/
repo sync -c --no-tags
cd kernel_platform
tools/bazel run --config=stamp //common/techpack:nezha_dist -- --destdir=out/nezha
```

The kernel image, the driver modules and an archive with Google's signed modules are in `out/nezha`.

## Boot

The bootloader must be unlocked. `fastboot boot` is not supported, the images must be flashed.

1. Pack the kernel into `boot`, Google's modules into `system_dlkm` and the other modules, together with the three stock
   ones, into `vendor_dlkm` and `vendor_boot`. `boot` and `system_dlkm` must come from the same build. `modules.load`,
   `modules.load.recovery` and `modules.dep` must name only modules that are packed: first stage init stops the boot
   when a listed module does not load.
2. `fastboot reboot fastboot`, then flash `system_dlkm` and `vendor_dlkm`.
3. `fastboot reboot bootloader`, then flash `boot` and `vendor_boot`.

Keep the original images to go back.
