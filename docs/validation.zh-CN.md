# GPU 验证记录

[English](validation.en.md) · [返回项目说明](../README.md)

截至 **2026-12-17**，红米本当前运行 **候选 32 `VTrimZeroFloor`**（Tahoe GPU 二进制 SHA-256 `f393f9d094f3457cb27a9f1a3453eb92e0457dccc3aaaf64ecfe079be462ed0b`），系统为 macOS Tahoe **26.7.2 / 25G332**、`MacPro7,1`。当前目标已改为 **4K 视频播放**；4K 播放正常，8K 压力尚未解决。本文区分“实机已观察”“离线构建/专项检查”和“未验证范围”。

## 当前实测环境

| 项目 | 环境 |
|---|---|
| 设备 | RedmiBook Pro 14 2022，Ryzen 7 6800H / Radeon 680M |
| 系统 | macOS Tahoe 26.7.2 / 25G332 |
| SMBIOS | MacPro7,1 |
| 显存 | P1111 BIOS 的 UMA 菜单设为 2 GiB；此前 512 MiB 时代的检查见历史记录 |
| 内屏 | 2560 × 1600，1280 × 800 HiDPI，120 Hz |
| Wi-Fi | 原生 AirPort_RTW89 0.7.1（独立于本仓库） |
| 候选 32 | `-rmbmmadm -rmbvcn -rmbshared8g`，保留 `-rmbcmdstaging`、`-rmballoclow`、`-rmballocboth` 等；`vtrim` 压力下限 0 MB |
| 视频 | 硬件解码启用；4K 播放正常；系统 AV1 插件独立安装，不在本仓库 |

120 Hz 是显示模式，不代表桌面稳定达到 120 FPS。睡眠/唤醒（尤其电池供电）、外接显示、8K 压力、H.264 长时编码和其他 680M 机型未验收。

## 候选 32 的源码与构建检查

数据见 [candidate32-20261216.json](../evidence/candidate32-20261216.json)。相对 2026-11-27 基线与候选 31，公开快照包含 7 个修改文件（`disklog.cpp`、`display.cpp`、`firmware.cpp`、`kern_start.cpp`、`probe.cpp`、`rmb.hpp`、`smu.cpp`）和 3 个新增源文件（`sentinel.cpp`、`vcnctl.cpp`、`vtrim.cpp`），以及 `M8-PROVENANCE.md` 和 `shared_budget.hpp` 等。生成头文件 `command_staging.hpp` 由本机 Apple 函数字节生成，不随仓库发布。

| 检查 | 结果 |
|---|---|
| 公开源码导出 | 33 个文件与 `source-lock.json` 一致；`evidence/verify.py` 同时核对这些文件 hash |
| 独立编译与链接 | `scripts/build_rembrandt.py` 编译 19 个 C++ 单元（含 `sentinel`、`vcnctl`、`vtrim`）、`info.c`、`fw.s` 和 `plugin_start.cpp`，链接 x86_64 kext |
| 二进制 | SHA-256 `f393f9d0…`，Mach-O UUID `E684FE0C-57E8-3281-9A8A-04BD6D06BF0E` |
| 专项测试 | `test_vcn_vm.cpp` 在 ASan/UBSan 下通过（完整表、三个基址、布局诊断、context2/engine6、越界和不匹配拒绝） |
| 内核导入 | 相对上游基线新增 9 个导入、无移除，全部存在于 25G332 导出表（`imports_not_exported` 为空） |
| 配置校验 | `ocvalidate` 与上游 1.0.5 配置一致，仅有既有的 3 条 `HideVerbose` schema 提示 |
| 变更文件 | EFI 中仅 `RembrandtGfx-Tahoe.kext/Contents/MacOS/RembrandtGfx` 改变（87 文件清单），`config.plist` 与上游配置一致；未包含在本次公开源码构建内 |

## 候选 32 实机只读结果

- 2026-12-17 应用时逐文件 SHA-256 校验 EFI 87/87 通过，保持 25G332、未写内置 ESP、未重置 NVRAM。启动日志确认哨兵、VCN on/hooks、`vtrim`、`pressure floor 0 MB` 与 allocstats 标记生效；`recoveryCount` 和 `evictionWait` 为 0。
- 启动后短时合成负载与 Metal 功能探针通过；240 轮显存 churn 探针无分配/命令/回读失败，`recoveryCount=0`。
- 2026-12-17 10:31 的只读健康检查（4K 播放中）：load 0.53/0.91/2.14，无新 panic/诊断；`allocstats` 最近 60 秒大分配 15 次、0 失败；`recovery 0 / wait 0`；`en0` 正常联网。
- 这些是短时/只读观察，未测桌面 FPS，不能证明主观卡顿已完全解决；锁屏空中壁纸等高压场景未包含在当前 4K 使用目标内。

## 候选 32 的机制

- **M8 视频内存访问**：`-rmbmmadm` 在 Darwin 25 且已有 `-rmbvcnprep` 时，在 MMHUB 初始化后和解码命令后设置 ADM 控制位，参考 youngminz/m8-hackintosh 固定提交，保留 GPL-2.0 归属（见 `src/RembrandtGfx/M8-PROVENANCE.md`）。
- **可靠性**：NVRAM 启动哨兵 `rmbgfx-safe`（60 秒后清零）用于异常启动后安全回退；VCN 在线模式与 `-rmbvcnguard` 守卫；SMU mailbox 加固与 VCN/JPEG 电源钩子；`doGPUPanic` 屏蔽；disklog 32 MB 截断前保存尾部备份。
- **显存回收 `vtrim`**：回收已经退出图形视图但仍被占用的孤立显存；候选 32 把压力下限设为 0 MB，并在压力期允许 `orphan` 降至 0，日志记录 pass、回收量、持锁时间、busy/skipped 等计数。早期候选 27–31 分别验证了提前启动、跳过无望重试、`allocstats` 诊断和压力下限；最终实机基线是候选 32。
- **共享预算（`-rmbshared8g`）**：配合 M8 与 2 GiB UMA 路径，将系统内存可用预算与显存回收策略配合；不属于本仓库的 Apple 插件代码。

## 限制与未验证范围

- **8K**：YouTube 8K 压力仍出现 VTDecoder 请求 49.8 MB（7680×4320 NV12 输出缓冲）分配失败及 `hopeless` 记录；当前 UMA 2 GiB 下压力显著缓解，但未解决 8K。可选的候选 34（对 64 KiB 碎片化失败做 4 KiB 重试）仅本地离线准备，未应用。
- **编码**：历史上候选 18 的 H.264 1080p 编码导致 GPU 恢复/桌面冻结并撤回；后续加入 M8/电源钩子后短时硬解/编码探针通过，但长时、4K 编码仍未验收。
- **睡眠/唤醒**：AC 与电池睡眠策略已设置（AC `sleep=0`、电池 `sleep=1`），电池睡眠/唤醒联网尚未实机验收；外接显示不在当前目标内。
- **AV1 插件**：系统挂载的 `AV1AMDDecoder` 为独立部署；可选的引用回收版本仅本地离线评估，未应用，也不在本仓库内。

## 历史：候选 23（2026-11-11）

候选 23 完成于 512 MiB 固定显存时期：PCI revision 规范化、Tahoe 入口适配、绘图命令暂存与两区合用分配通过基础计算、绘图、纹理样本和窗口操作检查（1,024 项计算、1,024 个绘图像素、480 个大纹理样本）。当时硬件视频关闭；候选 18 的 H.264 1080p 编码失败撤回记录仍保留在 [vcn-withdrawn-20261110.json](../evidence/vcn-withdrawn-20261110.json)。候选 23 的脱敏数据见 [candidate23-20261111.json](../evidence/candidate23-20261111.json)，绘图命令暂存数据见 [render-command-staging-20261110.json](../evidence/render-command-staging-20261110.json)。详细窗口与微基准说明已归档在上游提交历史中；后续候选 26 及之后重新启用硬件解码并转移到 UMA 2 GiB，不再声称“硬件视频始终关闭”。

## 构建、专项与公开范围

`tests/check_export.py` 核对 33 个公开文件与 [source-lock.json](../source-lock.json)，并在提供 `--generated-header` 时核对生成头文件；`python3 evidence/verify.py` 核对历史算术、候选 32 公开源码 hash 与工具源码 hash。公开工具与 Apple M4 控制端记录见 [tool-control-20261111.json](../evidence/tool-control-20261111.json) 和 [tool-source-provenance.json](../evidence/tool-source-provenance.json)。

原始 Apple 函数字节、完整代码页、固件、VBIOS、私人 SMBIOS 和原始日志不作为仓库内容上传。本仓库公开的是源码、补丁、构建入口和脱敏结果；公开数据可用 `evidence/verify.py` 核对。
