# CH32H417 USB 3.0 协议 v3 与深存储导出规范 (`ch32/`)

## 1. 概述与兼容性原则
- 实时波形流采用与网口完全同源的 `FreescopeWaveHeader`（`magic = 0x46535746`，小端 `"FWFS"` / 线序 `46 57 53 46`）与统一解析器 `wave_protocol.{hpp,cpp}`。
- **版本兼容**：
  - `v1 (32 B)` 与 `v2 (96 B)` 保持原样不变；
  - `v3` 在 `96 B` 基础头之后追加 **4 字节对齐的 TLV 扩展区**（`headerBytes = 96 + tlvBytes <= 512 B`），允许逐通道精细元数据与未来向后兼容扩展。

## 2. 波形帧 v3 TLV 扩展（紧跟 96 B v2 头之后）
每条 TLV 条目格式（小端，4 字节对齐）：
| 偏移 | 大小 | 字段 | 说明 |
|---|---:|---|---|
| `0..1` | 2 B | `tag` | 扩展标签 |
| `2..3` | 2 B | `length` | 值字节数（按 4 B 向上对齐填充 `0x00`） |
| `4..` | `length` B | `value` | 字段载荷 |

已定义标签：
| Tag | 名称 | 长度 | 含义 |
|---|---|---:|---|
| `0x0001` | `TLV_CH_SAMPLE_RATE_HZ` | `32 B` (`4 × uint64`) | 各通道有效采样率（Hz） |
| `0x0002` | `TLV_CH_VOLTS_PER_CODE_NV` | `32 B` (`4 × uint64`) | 各通道每 LSB 码值对应电压（nV，精确校准系数） |
| `0x0003` | `TLV_CH_OFFSET_UV` | `16 B` (`4 × int32`) | 各通道精确偏置（µV） |
| `0x0004` | `TLV_TRIGGER_OFFSET_PS` | `8 B` (`int64`) | 亚采样触发精确偏移（ps） |
| `0x0005` | `TLV_ACQ_SUBMODE` | `4 B` (`uint8 mode, uint8 avg_cnt, uint16 rsv`) | `0=Normal, 1=PeakDetect, 2=HighRes, 3=Average, 4=Roll` |
| `0x00FF` | `TLV_HEADER_CRC32` | `4 B` (`uint32`) | 字节 `[0 .. tlv_crc_offset-1]` 的 IEEE CRC32（可选但推荐） |

- 解析器遇到未知 `tag` 时按 `aligned_len = (length + 3) & ~3` 跳过，保证前向兼容；若长度越界或 `TLV_HEADER_CRC32` 不匹配则整帧拒收并递增 `crcErrors`。

## 3. 深存储分块导出协议（`FSDX`，支持 10 Mpts + 断点续传 + 背压）
导出运行于 Bulk OUT（请求/ACK）与 Bulk IN（分块数据）之上，采用 32 字节固定头：

| 偏移 | 大小 | 字段 | 说明 |
|---|---:|---|---|
| `0..3` | 4 B | `magic` | `0x58445346`（`"FSDX"` LE） |
| `4` | 1 B | `version` | `1` |
| `5` | 1 B | `msg_type` | `1=DEEP_REQ`, `2=DEEP_CHUNK`, `3=DEEP_ACK`, `4=DEEP_NACK`, `5=DEEP_CANCEL` |
| `6..7` | 2 B | `flags` | `bit0=MORE`, `bit1=EOF`, `bit2=RESUMED` |
| `8..11` | 4 B | `transfer_id` | 本次导出会话号 |
| `12..15` | 4 B | `channel_mask` | 通道掩码（低 4 位）与采样格式（bit8: `0=int8, 1=int16 Q8.8`） |
| `16..19` | 4 B | `offset_points` | 当前分块/续传起始样本偏移（按每通道点数计） |
| `20..23` | 4 B | `count_points` | 请求总点数（`DEEP_REQ`）或本块点数（`DEEP_CHUNK`） |
| `24..27` | 4 B | `payload_bytes` | 本包有效载荷字节数（`DEEP_CHUNK`）或信用窗口块数（`DEEP_ACK`） |
| `28..31` | 4 B | `chunk_crc32` | 载荷 IEEE CRC32（无载荷时为 `0`），末块含全量 `total_crc32` 校验 |

### 断点续传与背压流程
1. 主机发送 `DEEP_REQ(transfer_id, start_offset_points, remaining_points, credit_window)`；
2. 设备按 `credit_window` 连续发送最多 `credit_window` 个 `DEEP_CHUNK`（默认每块 `65,536` 点），每块自带 `chunk_crc32`；
3. 主机校验通过后回发 `DEEP_ACK(next_offset_points, grant_credits)` 推进滑动窗口；若检测到 CRC 错或断链重插，主机重新发起 `DEEP_REQ(offset_points = already_verified_points, flags = RESUMED)` 从断点精确续传，不重复传输已校验数据；
4. 全部点数接收完成后，比对整次传输的累计 IEEE CRC32，一致方可落盘 CSV/原始二进制文件。

## 4. 热插拔与慢消费者流控
- 底层 Bulk 后端报告 `DEVICE_REMOVED` 时，`Usb3Transport` 立即转入 `Reconnecting` 并周期探测重连；重插后自动重建 Bulk 队列并恢复流式采集，不崩溃、不泄漏线程/句柄。
- 实时波形流采用有界无锁 SPSC 环缓冲；当消费端（UI）慢于采集端时，按**完整帧**丢弃最旧帧并精确累加 `droppedFrames`，绝不产生半帧撕裂。
