# M8 视频内存访问修复

基于本地已验证的候选23源 `RembrandtGfx-AllocCombined`。仅新增MMHUB初始化与解码命令构建后的控制位设置，保留原显存分配、绘图命令、固件与电源实现。

参考 Youngmin Koo 的 [m8-hackintosh 固定提交](https://github.com/youngminz/m8-hackintosh/tree/2587cb21243c5866f93a2f03ff80034e6b353bbf)，其中 `kext/vcn.cpp` 的 `vcnMmHubAdm` 和解码提交后的调用。派生代码遵循该目录与上游 RembrandtGfx 的 GPL-2.0；许可证见 LICENSE。

Linux v6.17 `mmhub_v2_3.c` 的 `mmhub_v2_3_init_tlb_regs` 同样开启 `ENABLE_ADVANCED_DRIVER_MODEL`。本地已核对寄存器offset `0x8f3`、MMHUB基址 `0x1a000`、mask `0x40`。

启用条件为Darwin25、已有 `-rmbvcnprep` 与新增 `-rmbmmadm`。移除新增参数不安装这两个钩子。使用25G332实际ABI调用原函数，再在真实MMIO上设置bit6，其余位保留；不访问M8的私有VCN结构或改写解码命令。

首轮候选24不带 `-rmbvcn`，保留硬件视频能力隐藏。尚未由本机证明此位是候选18编码冻结的原因；本次不加入完成轮询、升频、AV1插件或编码改动。独立解码验收通过后才能讨论继续启用。
