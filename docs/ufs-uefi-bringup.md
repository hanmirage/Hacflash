# 在 Xiaomi Mi 10 Ultra (`cas`) 的 Mu-Silicium UEFI 中接入 UFS 驱动的完整复盘

本文记录我们在把高通 `UFSDxe`（UEFI 存储驱动）接入 `cas`（小米10至尊纪念版，SM8250）UEFI 固件时遇到的真实问题、根因和解决代码，供同样在做 ARM64 UEFI 存储移植的同学参考。

## 1. 固件卷结构（cas-fd-fixed.fd）

原始固件大小为 `0x300000`（3 MB），位于内存 `0x9fc00000`：
- 外层 FV 从偏移 `0` 开始（签名 `_FVH` 在 `+40`），SEC FFS 在 `0x48`；
- `FVMAIN_COMPACT` FFS 在 `0xe000`，`0xe018` 是 24 字节的 LZMA section header（GUID `ee4e5898-3914-4259-9d6e-dc7bd79403cf`）；
- LZMA 流从 `0xe030` 开始：解压后前 4 字节是一个空 RAW section `04 00 00 19`，偏移 `8` 起是内层 FV（FV_IMAGE section）。

## 2. 四个踩坑点

### 2.1 LZMA 头部 uncompressed size 不能写 `-1`
Python `lzma.compress(..., format=lzma.FORMAT_ALONE)` 默认把 `usize`（第 5–12 字节）写成 `0xFFFFFFFFFFFFFFFF`。
edk2 PrePi 解压前会**按这个字段去 AllocatePages**——写 `-1` 会被当成 4GB 分配导致内存不足直接挂死。
**解决**：压缩完成后 `struct.pack_into('<Q', comp, 5, len(new_dec))`，并设 `dict_size = 1 << 24`、preset 9（`lc=3, lp=0, pb=2`）。

### 2.2 FV / FFS 校验和规则不同
- **FFS 文件头校验和**：8 位无符号求和（`sum8(header) - State - File == 0`，其中 `State` 偏移 23，`File` 偏移 17 通常填 `0xAA`）。
- **FV 头校验和**：**16 位无符号字求和**（`CalculateSum16` 对 `HeaderLength` 范围求和为 `0`），不是字节求和！
- 更新内层 `FvLength` 后要同步更新 BlockMap（例如 `(num_blocks, 0x1000)`）、外层 `FV_IMAGE` section 的 24 位长度、外层压缩流大小和 FFS 大小。

### 2.3 “文件在列表里但从不被加载”：IsValidSectionStream 拒绝尾部填充
这是耗时最久的一个坑。把驱动塞进 FFS 后，DXE Core 的文件遍历（`GetNextFile`）能看到它（文件总数从 93 变成 95），但分发器从不执行它的入口。
**原因**：DXE Core `CoreSectionExtraction.c` 中的 `IsValidSectionStream` 要求：从第 0 个 section 开始按 4 字节对齐推进，声明的各 section 长度之和必须**恰好等于 FFS 数据区末尾**。

错误的写法：每个 section 都补齐到 4 字节，**最后一个 section 后面也跟着补齐填充字节**，而 FFS 文件总大小把这些尾部 padding 也包进去了 → 循环结束后 `Offset < TotalSize` → 返回 `FALSE` → `ReadSection` 报 `EFI_INVALID_PARAMETER`，驱动永远不被加载。

**正确写法**（`tools/inject_ufs.py` 中 `section_stream_valid` 已做离线验证）：
- **只在两个 section 之间插入对齐填充**；
- FFS 数据区大小在最后 一个 section 的自然末尾结束；
- 外部按 8 字节对齐补齐的 `0xFF` 由分区遍历器跳过，**不计入** FFS `Size` 字段。

### 2.4 不要在 DXE 调度阶段直接跑第三方 UFS 驱动（先延迟调度）
即便解决了 section 加载问题，直接把第三方 UFS 驱动放进调度器自动跑，仍然会因为下面的第 3 节问题把 DXE 阶段卡死（Loader 还没启动 USB 看门狗处于裸奔状态，只能手动拔电池）。

**解法**：给注入的 `UFSDxe` 写一个**永不满足的 DEPEX**（比如注入一个不存在的 Protocol GUID，如 `DEFER_GUID = 6a7f1c2e-...`），让调度器永远不自动运行它；`PartitionDxe` 则可以正常自动调度。
然后改由 Loader 从 FV2 协议读取该驱动的 PE32、拼出 `[FV handle device path + FvFile node (4,6,20) + End node]`，用 `LoadImage` + `StartImage` **在 Loader 里手动拉起**（Loader 阶段超时有 hypervisor WDT 30 秒自动冷复位兜底）。

## 3. UFSDxe “挂死”的真正根因：PlatformInfo ABI 不兼容

手动 `StartImage` 拉起 kebab 的 `UFSDxe` 后仍然无响应。我们通过三种手段在 Loader 里抓现场：
1. 钩住 shim HOB（GUID `bedaeabc-5e70-4d66-9733-213d072b9d04`）加载的 `"SerialPort Lib"` 的 `Write` 指针（cas 固件叫 `SerialPort Lib`，无空格），实时把驱动打印发到 USB；
2. 安装 CPU 同步异常处理器（`CpuArch` 协议 `register_interrupt_handler`），异常时把 `ELR`、`ESR`、`FAR` 通过 USB 发出来再冷复位；
3. 安装周期 Timer，在 notify 中读取中断保存栈帧里的 PC，定时采样驱动卡在哪里（本例中一次都没触发采样，因为根本没进循环）。

抓到的异常如下：
```text
UEFI EXCEPTION type=0 elr=... (+d7e4 in the driver) esr=96000007 far=412
```
反汇编 `UFSDxe` RVA `0xd7e4` 附近（见 `hook_helpers.c` 对应实现）：
```asm
d7dc: add x0, x19, #0x48
d7e0: bl  0x14094        ; 调用 PlatformInfo 查询函数
d7e4: ldrb w11, [x19, #0x412]  ; 崩在这里，x19 被改成了 0！
```
而 `0x14094` 函数内部：
1. `LocateProtocol` GUID `157a5c45-21b2-43c5-ba7c-822fee5fe599`（高通 PlatformInfo 协议）；
2. 调用协议结构体 `+0x08` 的函数指针 `[1]`（`GetPlatformInfo`），并直接把栈上 `x19 + 0x48` 的地址传给它作输出缓冲区。

而栈帧 `sub sp, sp, #0x80` / 保存 `x20..x19` 的布局显示，`[x19, #0x48]` 往上的 16 字节恰好是保存的寄存器槽位！
我们随后用 Loader 里的探针命令实测了 `cas` 原生 `PlatformInfoDxe` 的 `fns[1]`（用 `0xAA` 填充缓冲区测量写入长度）：**它固定写入 24 字节**（`29`, `0x90000`, `0`, `1`, `0`, `0`）。
前 16 字节是结构体预期字段，**第 17–24 字节直接把保存的 `x19` 覆盖成了 `0x0000000000000001` 之外的值**（实测覆盖后 `x19` 变成异常指针 `0` 或无效值），于是 `ldrb [x19, #0x412]` 访问物理地址 `0x412` 触发数据异常（`FAR = 0x412`）。这也解释了为什么在 DXE 阶段它表现为“挂死”：异常处理或早期死循环把引导拖死。

### 修复：16 字节包装器
在调用 `StartImage` 之前临时替换 `pi_iface[1]`：

```c
static efi_status EFIAPI pi_get_wrapped(void *self, void *out) {
    uint8_t room[0x80];
    memset(room, 0, sizeof(room));
    efi_status st = pi_orig(self, room);   // 在安全的 0x80 字节缓冲区里让它随便写 24 字节
    if (out != NULL) memcpy(out, room, 16); // 只复制驱动预期的 16 字节
    return st;
}
```

替换后 `StartImage` 立即正常返回 `0`（`EFI_SUCCESS`），串口输出：
```text
UFS INQUIRY ID: SAMSUNG KLUEG8UHDB-C2D1 1302
UFS Boot LUN: 1
start_image: status 0
block io handles after: 6
```
随后 BlockIo 分区读取、GPT 枚举全部正常（并顺带发现上游 Loader 的 GPT fallback 循环条件 `block_shared.parts + parts + 1 + ...` 把已添加的分区数重复算了两次，导致第 48 个之后的分区（包括 `boot`）被丢弃——改为只统计 `block_shared.parts` 后即完整枚举出 116 个分区）。
