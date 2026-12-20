# LineageOS 24.0 on Pong

With Python 3 and the libfdt Python bindings, run this from the repository
root with a new output directory.

```sh
python3 tools/images/pong618/dt/build-lineage-dt.py pong-dt
```

The two inputs stay unchanged. The new directory contains unsigned
build inputs only. The tool checks all four SHA-256 values and refuses
an existing output directory. Pack and sign with the standard Android
build. Do not flash these intermediate files.

| Output | SHA-256 |
| --- | --- |
| dtb/pong.dtb | `2365bf9e4a617c6531cc72d252424dce07341a882538369f898286bc704cc34f` |
| dtbo.img | `f869dbf7023c76409c6725e81d8e96ef80b64525d8d8719d2e84339dc1236746` |

Both files match the unsigned inputs from build 290 byte for byte.
The base includes the lab CPU map, CVP address ranges and
[blazerpaul15's IPA mailbox](https://github.com/paulblazer15/kernel_nothing_sm8475-devicetrees/commit/460188cec87ee1d6b4c90d98e8df5137f7e1bbc0).
The two overlay differences from image 734 are the PMR735B state already
present on the Goodix195 build and a default of 1638/4095 for NT37705.
They were checked after applying the overlay to all three base trees.

Keep the DTS dumps for inspection. Recompiling the old overlay dump
changes the 8-byte WCD938x microphone-bias property to 6 bytes on the
tested dtc. The transformation works directly on the original FDT and
retains both 32-bit cells.

## Historical inputs from image 734

These are the device tree blobs the 6.18 kernel runs with on the development phone (image 734).
They are binaries: there is no DTS source tree for them in this repository.

| File | What |
|---|---|
| `vendor_boot.dtb` | The DTB section of `vendor_boot`: three concatenated DTBs, in this order: Cape LTE Only (`qcom,msm-id` 0x21c), Cape (0x212), CapeP (0x213). The bootloader picks the one matching the SoC. |
| `dtbo.img` | The `dtbo` image without its AVB footer: one overlay, `model = "Nothing Phone (2)"`, `qcom,board-id = <0x1000b 0x00>`. Its original AVB footer carried the fingerprint of an AOSPA `phone2` build (`CQ2A.260827.001`), i.e. the device tree of the 6.6 kernel for this phone. |
| `cape-lte.dts`, `cape.dts`, `capep.dts`, `dtbo-pong.dts` | The same blobs decompiled with `dtc -I dtb -O dts`, for reading and diffing only. |

## Where they come from

The DTBs started from the 6.6 device tree of the porting base and were adjusted in the lab for
the 6.18 drivers. Compared with that base, the three DTBs differ in exactly these properties:

| Node | Change |
|---|---|
| `/soc/clock-controller@ade0000` (camcc) | `clocks`/`clock-names` become `iface`, `bi_tcxo`, `bi_tcxo_ao`, `sleep_clk` |
| `/soc/qcom,gdsc@adf31dc` | adds `qcom,support-cfg-gdscr`; `reg` size 0x4 → 0xc |
| `/soc/pcie@1c00000` | adds the `conf` region `0x60100000 0x100000` |
| `/soc/interrupt-controller@17100000` | explicit `#address-cells = <1>`, `#size-cells = <1>` |
| `/soc/qcom,cam_smmu` | explicit `#address-cells = <1>`, `#size-cells = <1>` |
| `/soc/spf_core_platform` | explicit `#address-cells = <1>`, `#size-cells = <1>` |

They were made in the lab while bringing up, on 6.18, the camera clock controller and its GDSC,
the PCIe controller of the Wi-Fi chip, and the child nodes of the GIC ITS, the camera SMMU and
the SPF core platform.

The earlier history of these blobs is not reconstructed here.

SHA-256:

```
9d964c67d4aa8231da05973107fdfbb959a390ba21d0159f95cc646281d22189  vendor_boot.dtb
9c8843e6888aee45d45b10e8795133ed1293a1d64215db946bb0ffb2e34b4ed7  dtbo.img
```
