# Nothing Phone (2) · 6.18.66 modules · LineageOS 24.0

[Szmazwidi](https://github.com/Szmazwidi) and OpenAI Codex co-develop this port. See the [commit-by-commit credits](docs/PONG-AUTHORS.md).

The [inventory](docs/pong-618-inputs.json) identifies 41 module source
overrides for the Android modules, three Goodix SPI inputs and
nine common-kernel overrides. The kernel source is pinned at
[c3520594](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-6.18/tree/c3520594aa3bd0c0ea1bb37a20e61e204aaf222c).
A full clean build of the combined public repositories remains unverified.

**Goodix SPI names.** Pong reports `spi:brl-d` on SPI0. The SPI ID table
now includes `brl-a`, `brl-b`, `brl-d` and `nottingham`, and retains
`gtx8_spi`. The driver checks the device tree match before changing bus
settings. Keep the SPI resume ordering from
[97408ca8](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/97408ca88283025e643ffc8e4b16c5d51b3d60ee).

In isolated QEMU boots with the 6.18.66 kernel, the module in build 326
loaded by all five aliases using each of the three Android lookup tables.
In build 311 the SPI name failed and the explicit module name worked.
An unrelated name failed in all 18 boots. The test covered name lookup,
dependency loading and registration. Physical input and wake after deep
sleep still require testing on Pong.

**Split BTF after relinking Linux 6.18.66.** Keep the matching `vmlinux`
beside the arm64 `Image` for both freeze and final signing. The preparation
step checks each module with BTF against that type table using `bpftool`.
A valid module signature and matching symbol versions alone did not catch
the missing type data for zram, zsmalloc, rfkill and tipc on build 311.

For the Pong in-tree modules, pass `--btf-unstripped DIR` to
`tools/prepare-modules.py freeze` when reusing objects from an earlier
link. DIR contains the corresponding unstripped GKI files. Use the same
kernel tools as Kbuild (pahole 1.31, resolve_btfids, llvm-objcopy and
llvm-strip). Override their paths with `PAHOLE`, `RESOLVE_BTFIDS`,
`LLVM_OBJCOPY` and `LLVM_STRIP`. A different layout or any change outside
`.BTF` requires a module rebuild. Use a fresh output directory. Review the
new payload hashes before applying the existing policy and signing steps.

**Mobile data on 6.18.66.** The [IPA and RMNET source list](docs/mobile-61866.json)
records the three modules changed for control traffic and suspend.
Their .text sections at 4a900036 match the modules in build 311.
The subsequent GSI and RNDIS change avoids false IPC errors when
CONFIG_IPC_LOGGING is disabled. A build with logging enabled still
reports a failed allocation. In an arm64 QEMU guest the two messages
from build 311 disappeared and 210 modules loaded in both runs.
These new objects still need a boot on Pong.
Keep the 64-byte IPA header expected by the matching ipacm. The measured
strides are 120 bytes for ipa_hdr_add and 108 bytes for ipa_ioc_copy_hdr.

The per-port powersave change adapts
[genie1997's patch](https://github.com/suvojeet-sengupta/redwood-6.12-kernel/commit/66b042de7d5456c4d04823d2013b11a1b120a26d).
The port retains the 5.10 IPA header limit from redducc. Control queue
lifetime and idle sampling changes are local to Pong. A natural modem
restart and a full off-cable battery comparison remain unverified.

**Bluetooth and Wi-Fi on 6.18.66.** Build the [six radio inputs](docs/radio-61866.json)
together. Pair `btCLS33:btCLS33` with `cnssCLS32:wireless407`. Select
`btpower.ko` from the first target. The second target also emits a module
with that name. Only the first exports the shared guard used by `cnss2.ko`.
The two BT_EN patches in the device archive are already applied here.

Kleaf reproduced the code, data, symbol tables and relocations of both
modules in build 311. Their GNU build IDs differ from the original build.
The shared guard defers GPIO deassertion during a Bluetooth transition,
while Bluetooth owns the line or while a HAL vote remains active.
Warm Bluetooth restart and sleep transitions still need hardware tests.

**USB and PMIC on 6.18.66.** Use the [four driver sources and module
identities](docs/usb-pmic-61866.json) together. The retained object rebuilds
match the unsigned originals byte for byte. All four build IDs and 261
symbol version entries match the modules in build 311. The PMIC files
extend the [redducc base](https://github.com/redducc/kernel_nothing_pong/tree/db9180ccc252da74c82b876e3cbed2e080dc4f7c).
The UCSI port retains the Linux Foundation and Linaro credits. The
peripheral glue uses definitions and sequencing from ACK dwc3-qcom.

The USB role is peripheral. The [telemetry filter](subsystems407/drivers/power/supply/pong417-telemetry.h)
rejects USB SET (0x33) before dispatch to GLINK, including a request to
set scenario_fcc. Treat an Android charging log as an attempted limit.
The controller's effective current and the units of the property still
need independent confirmation. Keep the existing firmware and policy.

**UFS on 6.18.66.** The [monitor](ufs-reboot39/drivers/ufs/host/ufs-qcom-pong-perf.h)
uses the Pong V7 change at all four scheduling sites. It reads the window
once per decision and waits at least one tick. With the default 30 ms
setting at 250 Hz, measured start intervals on build 311 were about 36 ms
under load. Both CPU groups released their latency requests after I/O.
The zero-window case was checked on the host only.

Keep the [submitter CPU selection](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/15c36d6eded1c80115db48917a248cbb7e4e0c1d).
Compare [redducc's UFS implementation](https://github.com/redducc-stuff/kernel_nothing_pong/blob/9abfbb2a2c26cb44ca0750c9ad4a157e6484f26c/drivers/ufs/host/ufs-qcom.c#L2944-L3027).
A read issued on CPU 0 after insertion on CPU 5 kept the 44 µs vote on
CPUs 4–7. The trace covers group selection, with no energy or throughput
claim. The device entered HIBERN8 through the well-known LUN while the
host runtime PM counter stayed at zero.

**Direct sensor channels on ARM64.** Build `frpc-legacy-sdsp.ko` from
[this source](frpcLegacyCLS10/src/adsprpc.c) for the sensor DSP. Keep the
existing module signing identity, access policy and load lists. The matching
device tree expects this file in `modules/` and delivers it in `vendor_dlkm`.

On build 296 the controller rejected the legacy buffer mapping. Build 302
uses process group methods 4 and 5 for SDSP with a byte count for the page
list. The controller accepted both operations in the accelerometer trace.
All 14 advertised sensor and rate combinations opened, delivered records
and stopped. One had a timestamp error. In three of eight follow-up runs
of the uncalibrated gyroscope at `RATE_VERY_FAST`, the fourth sample's
timestamp went backwards by about 14 seconds.

This is a local adaptation of the existing driver. The
[LineageOS driver](https://github.com/LineageOS/android_kernel_nothing_sm8475/tree/4ec5491f6b5fd8776207a2a453d6b98b1928de7a)
and [arter97's tree](https://github.com/arter97/android_kernel_nothing_sm8475/tree/906ca150c6ae88737b629521205fa3c445238c99)
provided the reference for the protocol on this device. The native CDSP
driver and other DSP domains keep their previous behavior.

**Display on 6.18.66.** Use this tree for the Android display module.
The recovery and charger path uses the older PANEL178 module from
[d5970779](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/tree/d59707796d6d73906b74aeeef8ea75fc7a949e0e).
The split matters because both modes share vendor_boot. Preserve the
module load lists in the companion device tree. Do not mix module signing
keys. See the [device tree build](tools/images/pong618/dt/README.md)
for the two inputs used on the current lab build.

The Android target now includes the NT37705 handoff used in build 311.
When inheriting the active 1080 × 2412 command-mode panel at 120 Hz,
the driver programs the command stream and sends its current DSC PPS
once, with synchronous completion. It does not replay the panel power-on
sequence. Keep the two 6.18 Android copies together and the separate
[recovery input](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/tree/d59707796d6d73906b74aeeef8ea75fc7a949e0e)
at the root of the early module directory.

The implementation is local to Pong. [baizhi958216's DMS handoff for
Motorola SM8550](https://github.com/moto-sm8550-Evo/kernel_motorola_sm8550-modules/commit/4d03e715cc3e2733cac692dfd414a0fa0c74bacc)
provided a reference for ordering. Build 311 booted and logged completion
of the PPS update. The owner observed a brief full-screen flash. This
remains open.

**Optional first-frame trial.** The driver in builds 314 and 326 waits
for the encoder's TX completion before applying the inherited default
brightness on NT37705. The normal update still runs on timeout. This
trial has host coverage only. In a separate modules checkout apply
[the change](docs/patches/nt37705-first-tx.patch) once. Run these
commands at the root of that checkout.

```sh
python3 tools/check-display.py android --source .
git apply --check docs/patches/nt37705-first-tx.patch
git apply docs/patches/nt37705-first-tx.patch
python3 tools/check-display.py first-tx --source .
```

Reverse the patch with `git apply -R docs/patches/nt37705-first-tx.patch`
before building the 311 profile again. Build the display target
`//devices/pong618/input381:display` in the matching Kleaf workspace.
Use separate output trees for these profiles.

The [reference manifest](docs/display-61866.json) covers the selected
display sources, the complete stripped and unstripped DDK objects and
their export table. The following comparisons use paths supplied by the
caller. Use the checker from this checkout for the older recovery tree.

```sh
python3 tools/check-display.py recovery --source "$MODULES_178"
python3 tools/check-display.py android --built "$DISPLAY_310"
python3 tools/check-display.py first-tx --built "$DISPLAY_313"
python3 tools/check-display.py recovery --built "$DISPLAY_178"
python3 tools/check-display.py android --target-files "$TARGET_FILES_311"
python3 tools/check-display.py first-tx --target-files "$TARGET_FILES_326"
```

The product check expects extracted target files with the exact signed
lab modules. Locally signed copies will differ. Use `--built` for pre-signing
comparisons. The checks cover source and artifact identity only. Confirm
panel behavior on hardware, including the first boot animation and the
first sleep and wake cycle. A successful wait return alone cannot establish
that an interrupt arrived.

Android builds 285 and 290 booted with the revised WR_PTR, RDPTR and
fingerprint dim-layer paths. Neither showed the previous RSC timeout in
the captured logs. Build 290 needed a second panel status read. The
visible glitch at boot and intermittent blackout remain open.
Build 302 used the same display module as 296. Its first panel status read
needed a retry. The log shows seven RSC vblank timeouts after switches to
60 Hz between seconds 31 and 51. The screen was not observed on this boot.

The Glyph merge preserves [the original locking change and credits](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/976ccaa084ccb8d66f450712fd567d002abee925).
The CDSP capability worker remains opt-in. Unsigned PD creation remains
outside the tested configuration.

Use the same branch in [kernel](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-6.18/tree/pong-a17-6.18.66-lineage)
and [device](https://github.com/Szmazwidi/android_device_nothing_Pong/tree/pong-a17-6.18.66-lineage).

## Earlier integration and credits


[Szmazwidi](https://github.com/Szmazwidi) maintains and co-develops the Pong
port with OpenAI Codex. Szmazwidi provided the integration baseline, operated
the test phone and checked display and USB behaviour across boots and cable
changes. This continues the [Pong contributor record](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/blob/f92956bf791a9cf12b7eae7e062fdbe9b46e3863/docs/pong-6.18.63-attribution.md).

Joint work on this line covers local integration and qualification of the
[panel changes](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/df2990ee6b)
and the [V4 USB patch](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/58eb98dd3723f58ea670f1d0cbe91d4a9ddafe47)
with the [Pong NXP adaptation](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/83460d1fc0293bd809459790c0035000b652886b).
The settling delay and read retry draw on [nobodyknowsmyname's SM8450 work](https://github.com/MagicNeko-NEXT/android_kernel_oneplus_sm8450/commit/67e436e77e3e20d3a8f87986253adbd919209090).
The combined driver completed 30 observed resume sequences and ADB returned
after reconnection. Initial USB addressing needed a retry. The panel blackout
remains open. The older build instructions below describe the CLG43 snapshot.

## Nothing Phone (2), Android 17 and Linux 6.18.60

This source candidate selects **293 modules**, comprising 209 vendor modules
and 84 GKI modules, with 100 modules in the first-stage vendor ramdisk.
It contains the CLG43 source cohort. OTG/UCSI and FSA4480 development remains
on separate branches.

The kernel and module repositories preserve ACK, stable and vendor history.
Existing source notices, donor commits and local adaptation scope are documented
in [provenance](docs/provenance-guide.md). The kernel release is an Android
port with device support changes.

## Build the community candidate

Install the normal Android kernel host dependencies, `repo` and AArch64 system
QEMU. Keep the support clone outside the Kleaf workspace.

```sh
git clone --branch pong-a17-6.18.60-community-clg43 --single-branch \
  https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18.git pong-source
mkdir pong-workspace && cd pong-workspace
repo init -u https://android.googlesource.com/kernel/manifest -b common-android17-6.18
cp ../pong-source/docs/manifest/pong618-6.18.60-community.xml .repo/manifests/pong618.xml
repo init -m pong618.xml
repo sync -c -j4
PONG_REFERENCE=devices/pong618/docs/build-reference-6.18.60-community.json \
PONG_QEMU=/absolute/path/to/qemu-system-aarch64 \
PONG_OUT=out/pong-community \
bash devices/pong618/tools/build-release.sh
```

`PONG_BUILD_JOBS`, `PONG_BUILD_MEMORY_MIB`, `PONG_QEMU_DATA` and `PONG_CLANG`
select host resources and emulator/compiler paths. The build creates the kernel,
all selected vendor targets, a frozen module bank, final signatures and diskless
VM tests. Actual selected ELF exports and the kernel symvers must satisfy every
import and CRC. Stale DDK provider metadata cannot satisfy a missing module.

No prebuilt `.ko`, private signing key, phone connection or maintainer working
directory is required as an input. A fresh build generates its own module key.
The `kernel-final`, `signed` and `frozen` output directories are the input to the
companion Pong-kernel importer, with the same reference and exact startup lists.

## Community and LAB profiles

The community reference builds with `CONFIG_PONG_LAB_GUARDS` disabled. Standard
Linux module signature admission remains enforced through
`CONFIG_MODULE_SIG_FORCE=y` and SHA-256. The VM checks trusted modules and rejects
unsigned modules, unknown keys and damaged signatures.

The default wrappers retain the explicit LAB profile and
`docs/build-reference-6.18.60-CLG43.json`. LAB keeps the fixed-UFS write/mount
guards and immutable module payload admission for the development handset.
Its two-pass build freezes the payloads, rebuilds the exact admission list and
re-signs the bank. A trusted signature on a different payload is still rejected
in LAB. Both profiles have positive and negative VM test expectations.

See [Community CLG43](docs/COMMUNITY-CLG43.md) for the profile selection and
packaging requirements. Preserve the generated module key outside Git when
retaining a build. ROM APK/APEX/OTA/AVB signing identities are separate from
the kernel module certificate.

## Runtime and ROM qualification

The development CLG43 kernel combines the DISPCC recovery and PowerStats record
fix with the tested clock handoff and USB reset changes. A separate LAB CLG42
cohort reached CX shutdown and completed an overnight test. Those observations
belong to their recorded image hashes, module parameters and boot IDs.

The community source candidate requires its own complete ROM boot, checkpoint,
data-preserving update and hardware qualification. Host build and VM reports
record those limits. Match the device sources, DTB/DTBO, firmware prerequisites,
module options and init load ordering when packaging a ROM. WLAN calibration
and DRV options must match the qualified companion prebuilt.

The source wrappers perform host builds and tests. Flashing is a separate
operation. Qualify supported RAM/UFS variants and the recovery path before
claiming a general flashable release. Private user data and proprietary
userspace/DSP firmware are not provided by this repository.

Historical source recipes and qualification remain in `docs/rom/`,
`docs/build-evidence/`, `docs/CLG277.md` and
`docs/runtime-regression-6.18.60.md`. These preserve earlier failures and build
inputs. Their older module counts and manifests refer to those checkpoints.

## Authorship and licenses

Upstream ACK/stable history, vendor notices, original licenses and commit
trailers remain intact. Full donor history is retained where imported. Other
package imports retain exact donor mappings in `docs/provenance.json` and
[the provenance guide](docs/provenance-guide.md). Unmapped sources are labelled
explicitly. Source and build adaptation was prepared by Szmazwidi with OpenAI
Codex and Anthropic Claude assistance.

Per-file SPDX and copyright notices take precedence. `LICENSES/` and `COPYING`
retain the kernel license inventory. No private signing keys, personal backups
or private runtime logs belong in these source repositories.
