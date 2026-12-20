#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reproduce the two unsigned Pong device-tree inputs used on LineageOS 290.

The adjacent binaries are the reference inputs. The readable DTS dumps
in this directory can change byte strings when recompiled. In particular
the WCD938x microphone-bias property must remain two 32-bit cells.
"""

import argparse
import hashlib
from pathlib import Path
import struct

import libfdt


HERE = Path(__file__).resolve().parent
BASE = "9d964c67d4aa8231da05973107fdfbb959a390ba21d0159f95cc646281d22189"
OVERLAY = "9c8843e6888aee45d45b10e8795133ed1293a1d64215db946bb0ffb2e34b4ed7"
PONG_DTB = "2365bf9e4a617c6531cc72d252424dce07341a882538369f898286bc704cc34f"
PONG_DTBO = "f869dbf7023c76409c6725e81d8e96ef80b64525d8d8719d2e84339dc1236746"


def checked(data, expected):
    digest = hashlib.sha256(data).hexdigest()
    if digest != expected:
        raise ValueError(f"Unexpected SHA-256 {digest}, expected {expected}")
    return data


def update_base(data):
    tree = libfdt.Fdt(data)
    tree.resize(len(data) + 1024)

    # Reproduce the topology of the existing 6.18 lab image.
    root = "/cpus/cpu-map/"
    handles = []
    for cluster, count in enumerate((4, 3, 1)):
        for core in range(count):
            node = tree.path_offset(f"{root}cluster{cluster}/core{core}")
            handles.append(tree.getprop(node, "cpu").as_uint32())
    for name in ("cluster1", "cluster2"):
        tree.del_node(tree.path_offset(root + name))
    cluster0 = tree.path_offset(root + "cluster0")
    for number in range(4):
        tree.del_node(tree.path_offset(f"{root}cluster0/core{number}"))
    # libfdt inserts a subnode before the existing siblings.
    for number in reversed(range(len(handles))):
        node = tree.add_subnode(cluster0, f"core{number}")
        tree.setprop_u32(node, "cpu", handles[number])

    cvp = tree.path_offset("/soc/qcom,cvp@ab00000")
    tree.setprop_u32(cvp, "#address-cells", 1)
    tree.setprop_u32(cvp, "#size-cells", 1)
    tree.setprop(cvp, "ranges", b"")
    tree.setprop(cvp, "dma-ranges", b"")

    # IPA mailbox from blazerpaul15, qcom/cape.dtsi
    # https://github.com/paulblazer15/kernel_nothing_sm8475-devicetrees/commit/460188cec87ee1d6b4c90d98e8df5137f7e1bbc0
    aop = tree.get_phandle(tree.path_offset("/soc/qcom,qmp-aop"))
    ipa = tree.path_offset("/soc/qcom,ipa@3e00000")
    tree.setprop(ipa, "mboxes", struct.pack(">II", aop, 0))
    tree.pack()
    return bytes(tree.as_bytearray())


def build_base(data):
    checked(data, BASE)
    result = bytearray()
    for _ in range(3):
        length = struct.unpack_from(">I", data, 4)[0]
        result.extend(update_base(data[:length]))
        data = data[length:]
    if data:
        raise ValueError("Unexpected trailing DTB data")
    return checked(bytes(result), PONG_DTB)


def build_overlay(data):
    checked(data, OVERLAY)
    size, offset = struct.unpack_from(">II", data, 32)
    tree = libfdt.Fdt(data[offset:offset + size])
    tree.resize(size + 256)
    # This status already exists on the pre-280 LineageOS input.
    pmr = tree.path_offset("/fragment@10/__overlay__/qcom,pmr735b@5")
    tree.setprop_str(pmr, "status", "disabled")
    nt = tree.path_offset("/fragment@81/__overlay__/"
                          "qcom,mdss_dsi_nt37705_visionox_amoled_120hz_cmd")
    tree.setprop_u32(nt, "qcom,mdss-brightness-default-level", 1638)
    tree.pack()
    overlay = bytes(tree.as_bytearray())
    header = bytearray(data[:offset])
    struct.pack_into(">I", header, 4, offset + len(overlay))
    struct.pack_into(">I", header, 32, len(overlay))
    image = (bytes(header) + overlay).ljust(len(data), b"\0")
    return checked(image, PONG_DTBO)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path, help="new directory for unsigned inputs")
    args = parser.parse_args()
    base = build_base((HERE / "vendor_boot.dtb").read_bytes())
    overlay = build_overlay((HERE / "dtbo.img").read_bytes())
    args.out.mkdir()
    (args.out / "dtb").mkdir()
    for relative, data in (("dtb/pong.dtb", base), ("dtbo.img", overlay)):
        with (args.out / relative).open("xb") as fp:
            fp.write(data)
        print(hashlib.sha256(data).hexdigest(), relative)


if __name__ == "__main__":
    main()
