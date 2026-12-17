# Radeon 680M Hackintosh

中文 | [English](README.en.md)

Radeon 680M 的 RembrandtGfx 源码、兼容补丁和测试工具。目前在 RedmiBook Pro 14 2022（Ryzen 7 6800H、680M revision `02`）上运行 macOS Tahoe **26.7.2 / 25G332**，通过 P1111 BIOS 的 UMA 菜单使用 **2 GiB 显存**，机型 `MacPro7,1`。当前目标是 **4K 视频播放**；原生 Wi-Fi（AirPort_RTW89 0.7.1）、电池、Metal 与 4K 播放正常，8K 压力尚未解决。

这里发布的是本机 **候选 32（`VTrimZeroFloor`）** 的源码快照，可以从源码构建。驱动基于 [GPD Win Max 2 项目的 RembrandtGfx](https://github.com/caoshiyuan0211-blip/winmax2-2022-6800u-hackintosh/tree/a114bdef1d48ecf7a4672d29097af3d91eb3ff80)，保留原作者声明，并包含本机适配、社区 PCI revision 通用规范化以及 M8 视频内存访问修复（见 `src/RembrandtGfx/M8-PROVENANCE.md`）。其他 680M 机器尚未测试。

## 怎么用

- **想在红米本上使用**：先看 [RedmiBook 机型仓库](https://github.com/wzh4869/RedmiBook-Pro14-2022-Ryzen-Hackintosh)，EFI 配置和整机装配步骤在那边。
- **想构建或修改显卡驱动**：看 [源码构建步骤](docs/build.zh-CN.md)。需要自己的 25G332 系统文件和匹配的 AMD 固件；构建脚本会下载固定版本的 SDK 和 Lilu。
- **想检查当前 Metal 是否正常**：看 [测试工具](tools/README.md)。可以单独运行，不需要先构建驱动。

## 相对 2026-11-11 候选 23 的更新

| 改动 | 本机结果 |
|---|---|
| UMA 2 GiB 与硬件解码链路 | BIOS UMA 菜单改为 2G；启用 `-rmbmmadm`、`-rmbvcn`、`-rmbshared8g`，4K 播放正常；系统 AV1 插件独立安装，不在本仓库 |
| 可靠性与启动守卫 | NVRAM 安全启动哨兵、VCN 在线控制与 `-rmbvcnguard`、孤立显存回收 `vtrim`、SMU mailbox 加固、`doGPUPanic` 屏蔽和 disklog 尾部备份 |
| 显存压力与回收 | 提前回收、跳过无望重试、`allocstats` 诊断、`VTrimPressureFloor` 与 `VTrimZeroFloor`；压力下限可设为 0 MB，4K 只读检查时 GPU 恢复和回收等待为 0 |
| 既有基础 | PCI revision 规范化、Tahoe 图形入口、绘图命令暂存、两区合用分配 |

实机范围与限制见 [验证记录](docs/validation.zh-CN.md)，实验数据在 [evidence](evidence/README.md)。当前不是 8K 方案：YouTube 8K 压力下仍观察到 49.8 MB 解码缓冲分配失败/无望重试，可选的 64 KiB 碎片化 4 KiB 重试候选（候选 34）尚未应用到实机。睡眠/唤醒尚未验收，外接显示暂不在范围内，H.264 长时编码也尚未验收。这些检查不代表所有应用或长期负载已通过。

## 文件在哪里

| 路径 | 内容 |
|---|---|
| [src/RembrandtGfx](src/RembrandtGfx) | 候选 32 驱动源码，版本保持 0.1.0，含 `M8-PROVENANCE.md` |
| [patches](patches) | `candidate32-from-upstream.patch`，相对固定上游提交的补丁 |
| [scripts](scripts) | 本机输入提取、命令暂存生成和构建 |
| [source-lock.json](source-lock.json) | 上游、依赖、源码与输入哈希 |
| [tools](tools/README.md) | Metal 计算、绘图和大纹理回读工具 |

构建输出留在本地 `build/`。仓库不包含 Apple 原函数、生成代码页（`command_staging.hpp`）、固件、VBIOS 或预编译 kext。

## 许可证

本项目按 [GPL-2.0](LICENSE) 发布；派生源码保留上游许可和版权声明。M8 参考实现见 `src/RembrandtGfx/M8-PROVENANCE.md`。SDK、Lilu、固件及其他第三方材料遵守各自许可证。
