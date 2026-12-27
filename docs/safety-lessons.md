# 分区表写入安全红线与真实事故复盘

这是一篇写给所有想给手机“上真闪存/改分区表”的折腾者的**警示文档**。我们在项目中犯过一个代价很大的错误，把它公开出来，希望大家不要再踩同一个坑。

## 发生了什么

在成功让 UFS 驱动正常工作后，我们希望为 iOS 创建一个独立的 `darwin` 分区用于存放 4.5 GB 的系统镜像，于是规划了“把 `userdata` 尾部缩小、在 LUN 0 末尾新建一个 64 GiB 的 `darwin` 分区”的方案。

在第一次测试写入新 GPT（通过 USB 下载到内存缓冲区，然后调用 UEFI BlockIo `WriteBlocks` 写盘）时：
1. 此前 Loader 原有的下载通道代码里有一行 `((struct payload_header *)PAYLOAD_BASE)->magic = 0;`（本意是把 payload 区的 magic 清掉防止误运行），由于我们的存储写入下载也落在了这块缓冲区，并且写入了前 4 个字节为 0，结果**每次写入存储的第 0–3 字节都被写成了 `00 00 00 00`**。
2. 这直接把 **LUN 0 的主 GPT 头（LBA 1）和备份 GPT 头（最后一个 LBA）开头的 `EFI PART` 签名**改成了 `\x00\x00\x00\x00PART`！
3. 后续的读取比对如果只看“大部分字节一致”或者检查 CRC 偏移位置（错误地把偏移 4 的字段当成签名对比），极易误判或困惑——**必须对完整缓冲区做逐字节相等比对（`memcmp == 0`）**，任何 1 个字节差异都必须先停手找根因。

## 引发的连锁现象（为什么看起来像“BL 被回锁了”）

GPT 表头签名损坏后，引导器（ABL）的行为非常有误导性：
- LUN 4（存放 `boot`、`xbl`、`abl`、`tz` 的逻辑盘）分区表完好，因此 `getvar:partition-size:boot` 正常返回；
- LUN 0 上的分区（`super`、`userdata`、`metadata`、`devinfo`）**全部**返回 `GetVar Variable Not found`；
- 由于 BL 解锁标志存储在 `devinfo` 分区里，引导器找不到 `devinfo` 时默认报 `unlocked=no`；
- 引导器进入“Lock State”，拒绝一切 `fastboot flash`、`fastboot boot`、`oem edl`；同时软件命令 `reboot-edl` 需要往 `misc` 分区（也在 LUN 0 上！）写标志位，写不进去，重启后依然跳回红三角；
- 官方 Mi Unlock 解锁工具此时也无法获取 token（`getvar:token` 不存在），报错“参数异常”。

## 铁律（Hacflash 项目必须遵守）

1. **绝不未经机主确认就写盘**。内存测试（`fastboot boot`）永远不会把分区表搞坏。任何写盘行为必须先提交完整布局变更方案并征得机主明确确认。
2. **写入前必须备份原始 GPT（主表头和备表头完整读取并离线验证 CRC 与 `EFI PART` 签名）**。
3. **任何写入工具必须在非关键空闲块先做一次写入+回读自检**，验证“写进去的字节 == 读出来的字节，且第一个字节完全相等”，确认 Loader 没有把 magic/标志位误写进数据区。
4. **永远不要选 MiFlash 的「全部删除并 lock」**，也绝不运行 `flash_all_lock.sh/bat` 或手动 `fastboot oem lock`。在分区表损坏期间回锁会真正覆盖 `devinfo` 解锁位，造成不可逆的二次伤害。
5. **改分区表不会自动清除分区里的数据**。只要分区起始 LBA 没被覆盖、没有格式化 `userdata`，数据就还在闪存里；恢复 GPT 表头后解锁状态和数据都能回来。
6. **救砖兜底工具**：对于国行高通机型（SM8250），当分区表损坏导致软件 `reboot-edl` 失效、BL 显示 `Lock State` 时，唯一可靠的底层恢复通道是 **9008 EDL 工程线（如 OSS W232 深刷线）** 或主板 Test Point 短接进入 9008。务必选择**不回锁 BL**的写入方式，只把原始 GPT 写回 LBA 1 和磁盘末尾备表位置。
