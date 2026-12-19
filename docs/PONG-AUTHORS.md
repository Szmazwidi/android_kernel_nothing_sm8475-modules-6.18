# Pong co-development record

[Szmazwidi](https://github.com/Szmazwidi) and OpenAI Codex jointly developed
the local Nothing Phone (2) port. This record credits Szmazwidi for
driver integration, testing on Pong and regression checks.
The table links the shared integration work to the historical commits
whose original Git author lists did not include that contribution.

This record preserves the historical commit objects. Authors of the
underlying Android, Linux and vendor changes retain their credit.
Original notices, references and sign-offs remain in the linked revisions.

The Glyph work credits Omkar Chandorkar for the upstream brightness
locking patch. The NXP revision timing change credits nobodyknowsmyname.
See the exact donor references in the linked commit messages.

| Commit | Original Git author | Integration work |
| --- | --- | --- |
| [83460d1fc029](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/83460d1fc0293bd809459790c0035000b652886b) | OpenAI Codex | usb: repeater: allow the Pong NXP revision register to settle |
| [58eb98dd3723](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/58eb98dd3723f58ea670f1d0cbe91d4a9ddafe47) | OpenAI Codex | usb: repeater: validate eUSB2 overrides and stop on I2C failure |
| [976ccaa084cc](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/976ccaa084ccb8d66f450712fd567d002abee925) | OpenAI Codex | aw20036: serialize Pong Glyph frame writes and page selection |
| [8abea91ab40d](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/8abea91ab40dfdd454626b09681589e574b043b8) | OpenAI Codex | pong618: Bound Glyph hardware identifier writes |
| [cbb7f3ab66a8](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/cbb7f3ab66a8aa96b7cdcff63632aec4559f39c9) | OpenAI Codex | Pong: harden the Glyph frame and sysfs parser |
| [df2990ee6b72](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/df2990ee6b72bcdc7ba5592291c7217e2dbb8ae4) | OpenAI Codex | Pong: fix panel TE IRQ lifetime and retain scanout traces |
| [15f2886e9a19](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/15f2886e9a19071ffeb2e66dc41b764ea040184d) | OpenAI Codex | pong618: Isolate reserved heap and VIDC cleanup fixes |
| [a93e08a633ab](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/a93e08a633ab1052604f1f3036394601d0f86889) | OpenAI Codex | pong618: Harden Goodix allocation and UCSI message bounds |
| [cf41edd10596](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/cf41edd10596d97db2d073cf3a7b02c381aeaa68) | OpenAI Codex | wifi: let the closed Pong WLAN pass the outer suspend gate |
| [7da7c86c53ed](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/7da7c86c53edf7c52681b83cfd4579427b3ac9a8) | OpenAI Codex | fastrpc: connect legacy ADSP and SLPI to remoteproc restart events |
| [a2fce8048c34](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/a2fce8048c344a096adb2851a31e3961b1c8adb9) | OpenAI Codex | fastrpc: remove the unused legacy CDSP crash buffer |
| [b9f4f00eebd1](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/b9f4f00eebd14b31c6e234dddf4884983d8e7cb4) | OpenAI Codex | Merge the locally qualified 6.18.63 IR and VIDC source cohort |
| [9fe4ea00ac29](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/9fe4ea00ac29b39a463ec3838c820baafa49949f) | OpenAI Codex | build: pin the 6.18.63 IR and VIDC source cohort |
| [3f116057f4b0](https://github.com/Szmazwidi/android_kernel_nothing_sm8475-modules-6.18/commit/3f116057f4b05c18b89d0799525d9996379dd053) | OpenAI Codex | Pong: retain V4L2 control type in msm_video queries |
