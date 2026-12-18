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
what Qualcomm does not have was added.

## Ported from Xiaomi

- Platform: changes to the WALT scheduler, USB, haptics, flash LED, DMA heaps, remoteproc and debug drivers.
- Platform, Xiaomi's own drivers: fingerprint, IR, time of flight sensor, CS40L26 haptics, memory and kernel monitors,
  boot and crash logging.
- Camera: zoom, OIS, actuator and sensor changes, CSI PHY settings, `mi_cam`, `cameralog`, `cameramsger`.
- Display: `mi_disp` (panel features, local high brightness) and panel changes.
- Touch: `xiaomi_touch` and `synaptics_tcm2`.
- Audio: `tas25xx`, `aw882xx` and `sia91xx` amplifiers.
- Wi-Fi: P2P header compression, power saving and channel selection changes.

## Other changes

- `ufs-qcom` contains the UFS core. The bootloader disables the one in the kernel image.
- `btpower` and `cnss2` choose the Bluetooth radio and the Wi-Fi board file by the sales region of the phone.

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

1. Pack the kernel into `boot`, Google's modules into `system_dlkm` and the other modules, together with the stock ones,
   into `vendor_dlkm` and `vendor_boot`. `boot` and `system_dlkm` must come from the same build.
2. `fastboot reboot fastboot`, then flash `system_dlkm` and `vendor_dlkm`.
3. `fastboot reboot bootloader`, then flash `boot` and `vendor_boot`.

Keep the original images to go back.
