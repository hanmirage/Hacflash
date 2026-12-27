# Hacflash

> **极限支持 iOS 27 · 硬件性能释放优先 · 原生完整体验优先（不做阉割删减版）**
> *Goal: Push iOS 27 to its limits on non-Apple hardware — full hardware performance and uncompromised native experience.*

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

## 项目愿景 (Vision)

Hacflash 致力于在非苹果硬件（当前主力探索平台：**Xiaomi Mi 10 Ultra `cas` / 小米10至尊纪念版，骁龙 SM8250，8GB RAM，Adreno 650，UFS 3.0**）上，把 **iOS 27** 跑成真正可用、流畅、硬件释放充分的日常系统。

我们不追求“为了跑起来而胡乱删减”：
- **原生体验优先**：保留完整的系统组件与原生 Metal / 动效体验，靠正确的驱动适配与调度去解决卡顿、白屏与功能缺失。
- **硬件性能释放优先**：充分发挥 UFS 3.0 存储、Adreno 650 GPU 与 CPU 多核调度的能力。
- **安全测试边界**：默认只做 **RAM 内存级测试（`fastboot boot`，不落盘）**，任何涉及分区表/存储分区的写入都必须先备份并由机主明确确认。


> ## ✅ 验证状态说明（诚实声明）
> - **已完成离线验证**：本仓库的 `tools/inject_ufs.py` 已在真实固件 `cas-fd-fixed.fd` 上端到端跑通并通过全部校验（解压大小字段、FV/FFS 校验和、95 个文件完整枚举、`section_stream_valid` 全部通过）。
> - **已完成源码干净树编译验证**：`loader-patches/patch_loader.py` 已在无本地私有备份文件的纯净 Loader 源码树副本上实测套用并成功编译出 `loader.efi`（源码构建与设备实测存在固件差异时请以你手上的板子实测为准）。
> - **已完成真机验证（内存测试 `fastboot boot`，不落盘）**：注入 `defer` 依赖的 UFSDxe 经 Loader 内 **16 字节 PlatformInfo 包装器**拉起后正常返回 `EFI_SUCCESS`、识别三星 UFS 并枚举出 6 个 LUN，4 MB 块读取实测约 943 MB/s。
> - **尚未完成验证**：**iOS 从 UFS 分区直接启动（切根 `root_apfs=ufs_darwin`）全流程尚未验证成功**（我们在向手机写入新的 GPT 分区表做实验时损坏了 GPT 表头签名，手机正在用 9008 工程线恢复中）。请切勿把当前 `loader-patches` 当作“完整的 iOS 闪存安装器”直接使用——本阶段开源的是**已验证的 UFS 驱动适配方法与诊断工具链**。

---

## 当前已完成的关键技术突破 (Breakthroughs)

在把 UFS 闪存引入 Mu-Silicium UEFI 固件、让 Loader 能够直接使用高速 UFS 存储的过程中，我们解决了一系列在公开资料中极少被完整记录的底层问题：

1. **固件卷（FV）注入驱动的“隐形拒载”根因**：
   - 压缩包 LZMA 头的解压大小字段必须是真实大小（填 `-1` 会导致 PrePi 分配 4GB 内存直接失败）；
   - **FFS 文件末尾绝不能带超出最后一节自然长度的对齐填充**，否则 DXE Core 的 `IsValidSectionStream` 判定非法并静默拒绝加载（`EFI_INVALID_PARAMETER`）。
2. **高通闭源 `UFSDxe` 在跨固件调用时崩溃的真正根因**（本次最重要的发现）：
   - 表面现象是“一启动 UFS 驱动就卡死/黑屏”，实际是**栈缓冲区溢出导致的同步数据异常（Synchronous Data Abort）**；
   - 经反汇编与协议探针定位：cas 原生固件的 **`PlatformInfoDxe` 协议（GUID `157a5c45-...`）的 `GetPlatformInfo` 会向调用者写入 24 字节**，而我们使用的 `UFSDxe` 二进制（kebab 固件提取）在其栈帧中只预留了 **16 字节**。多写出的 8 字节精确覆盖了函数保存的寄存器 `x19`，导致后续访问 `ldrb w11, [x19, #0x412]`（地址 `0x412`）异常，或等待时进入死循环/触发看门狗。
   - **解法**：在 Loader 内通过一个 **16 字节代理包装器（shim wrapper）** 替换 `PlatformInfo` 接口槽 `[1]` 后再拉起驱动——驱动瞬间恢复正常并返回 `EFI_SUCCESS`，识别出三星 UFS（`SAMSUNG KLUEG8UHDB-C2D1`），挂载 6 个逻辑单元（LUN）。
3. **实测 UFS 3.0 吞吐量（UEFI BlockIo，4KB 块）**：
   - 4 MB 连续读：**~943 MB/s**
   - 64 KB 连续读：**~573 MB/s**
   - 4 KB 随机读：**~62 µs / 次（约 1.6 万 IOPS）**
   - 同时修复了上游 Loader 在 GPT fallback 枚举中重复扣减计数导致漏掉 10 个分区（包括 `boot` 分区）的 bug。

---

## 仓库结构 (Repository Layout)

```text
tools/                   # 固件卷（FV）注入与静态分析工具（纯 Python，无第三方依赖）
  inject_ufs.py          # 将 UFSDxe / PartitionDxe 注入 Mu-Silicium FD 并重建 LZMA/FV/FFS/APRIORI
  fv_extract.py          # 按文件 GUID 从固件卷中提取驱动 PE32（用于从你自己拥有的固件提取驱动）
  fv_find_guid.py        # 查找某协议 GUID 由固件中哪个文件引用
loader-patches/          # Loader (xnuloader) 侧补丁：延迟拉起 UFS、16 字节代理包装器、串口日志钩子、采样器
  hook_helpers.c         # 核心：PI 16-byte wrapper、shim SerialPort 日志钩子、定时 PC 采样、异常上报
  drvs_cmd.c             # "oem ufs start" 等诊断命令实现
  sio_hook_cmd.c         # "oem sio hook" 命令（钩住高通 shim 的 SerialPort Lib 以捕获驱动调试输出）
  patch_loader.py        # 将上述代码以非破坏方式补丁到 Loader 源码（构建后自动恢复原文件）
docs/
  ufs-uefi-bringup.md    # 完整排坑复盘与根因分析（含具体偏移、反汇编地址、GUID）
  safety-lessons.md      # 分区表写入安全边界与真实事故复盘（重要！给想动真盘的人看的血泪教训）
```

> **重要声明**：本仓库**不包含**任何苹果版权文件（IPSW、`.apfs` 系统镜像、dyld 缓存、DeviceTree 等）、也不包含高通/小米闭源固件二进制或 `.fd` 整包。使用 `inject_ufs.py` 时，请**从你自己合法拥有的设备固件或你自行编译的固件中提取驱动**（可使用 `tools/fv_extract.py`）。`UEFI` 启动镜像的打包与运行请结合上游 [HakiOS / Mu-Silicium] 项目说明。

## 快速上手示例 (Quick Example)

从你自己的 `cas` Mu-Silicium 固件 `cas-fd-fixed.fd` 注入 UFS 驱动，并使用**延迟加载**（推荐：让驱动在 Loader 阶段受看门狗保护拉起，而非在 DXE 阶段裸跑）：

```bash
# 准备你自己的 UFSDxe.efi / PartitionDxe.efi（来自你有权的固件）
mkdir -p uefi-drivers
# （可选）从已有固件卷里按 GUID 提取驱动，而不是下载第三方二进制：
python3 tools/fv_extract.py my_firmware_volume.fd 0d35cd8e-97ea-4f9a-96af-0f0d89f76567 uefi-drivers/UFSDxe.efi
python3 tools/fv_extract.py my_firmware_volume.fd 1fa1f39e-feff-4aae-bd7b-38a070a3b609 uefi-drivers/PartitionDxe.efi

# 注入固件（--depex defer 使调度器不自动执行，交给 Loader 手动启动）
python3 tools/inject_ufs.py --src cas-fd-fixed.fd --out cas-fd-ufs-defer.fd \
    --drv uefi-drivers --depex defer
```

Loader 侧使用 `loader-patches/` 补丁构建后，启动 `cas-fd-ufs-defer.fd` 打包的内存镜像，Loader 会在进入 USB 命令循环前自动用 16 字节包装器拉起 UFS 驱动。

## ⚠️ 安全警示 (Safety Warning)

**永远不要在没有充分校验回读的前提下修改手机分区表（GPT）！**
项目早期的一次测试里，下载通道中的一个补丁把写入缓冲的前 4 字节清零，导致 GPT 主表头 `EFI PART` 签名损坏，引导器无法枚举 LUN 0 上的任何分区（包括 `devinfo` 与 `super`），进而出现**误报 BL 未解锁、`The system has been destroyed` 红三角**。
我们在 [docs/safety-lessons.md](docs/safety-lessons.md) 中详细记录了这次事故的原理、恢复思路（9008 EDL 工程线恢复原始 GPT）以及必须遵守的铁律。

---

## 致谢 (Acknowledgements) — 感谢各位大佬 🙏

这个项目的每一步进展都站在巨人的肩膀上，衷心感谢以下社区、项目和各位大佬的无私分享与探索：

- **[HakiOS](https://github.com/) 及其贡献者们**：开源了在非苹果硬件上运行 Darwin / iOS 的整套 XNU 移植、`xnuloader`、Metal 驱动层与用户空间适配工具链，是本项目一切实践的基石（本仓库 `loader-patches` 基于其 Loader 结构开发，遵循上游许可证规范）。
- **Mu-Silicium 项目与 [Project Mu / edk2](https://github.com/tianocore/edk2)**：为骁龙平台提供了开放、可研究的 UEFI 固件实现与 DXE 核心源码（`IsValidSectionStream`、PI 规范 FFS/FV 结构都源于此）。
- **Mi-Silicium / 高通 SM8250 (cas / alioth) UEFI 移植社区的大佬们**：早期把 SM8250 平台的 UEFI 移植到小米机型上，让我们今天能站在他们的成果上研究 UFS 接入。
- **kebab 固件的构建者与分享者**：我们从其固件中提取的 `UFSDxe` / `PartitionDxe` 二进制（遵循该固件自身的版权条款，本仓库不分发其二进制）提供了可行的 UFS 驱动实现，也正是分析它帮我们定位了 `PlatformInfo` 24 字节 ABI 不匹配的问题。
- **各位分享刷机、救砖与 UFS 底层经验的酷安 / B站 / GitHub 社区大佬**：包括公开 UFS 分区结构（LUN0–LUN5）验证、9008 工程线救砖原理（`OSS W232` 触发机制）以及排障思路的每一位前辈。

---

## 许可证 (License)

- 本仓库中 `tools/` 下原创脚本与文档：MIT License（见 [LICENSE](LICENSE)）。
- `loader-patches/` 下与上游 Loader（`xnuloader`）交互的代码片段：遵循上游 Loader 的许可证体系（上游基于 **Apple Public Source License 2.0 (APSL-2.0)**），并保留相关版权归属。
