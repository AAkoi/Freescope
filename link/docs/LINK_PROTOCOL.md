# Zynq ↔ STM32 链路协议 v1 (`link/`)

## 1. 统一 28 字节帧头（与 GM-1 `storage/fsrpc/fsrpc_proto.h` 逐字节一致）

所有字段采用小端字节序（Little-Endian），CRC32 采用 IEEE 802.3（多项式 `0xEDB88320`）。

| 偏移 | 大小 | 字段 | 说明 |
|---|---:|---|---|
| `0..3` | 4 B | `magic` | 固定 `0x46534C4B`（线序 `4B 4C 53 46`，ASCII `"FSLK"` 小端） |
| `4` | 1 B | `version` | 协议版本 `1` |
| `5` | 1 B | `channel` | 通道复用：`0 = Control`、`1 = Event`、`2 = FSRPC`（GM-1 共享） |
| `6..7` | 2 B | `seq` | 16-bit 单调序号 |
| `8..9` | 2 B | `cmd` | 命令号（通道内命名空间） |
| `10..11` | 2 B | `flags` | `bit0=RESPONSE`、`bit1=ERROR`、`bit2=MORE`、`bit3=ACK_REQ` |
| `12..15` | 4 B | `session_id` | STM32 每次启动生成的非零会话号，用于复位检测与全量重同步 |
| `16..19` | 4 B | `payload_len` | 载荷长度（上限 `32768 + 64 = 32832 B`，与 GM-1 `FREESCOPE_FSRPC_MAX_PAYLOAD` 一致） |
| `20..23` | 4 B | `header_crc` | 字节 `[0..19]` 的 IEEE CRC32 |
| `24..27` | 4 B | `payload_crc` | 载荷 IEEE CRC32（`payload_len == 0` 时固定为 `0`） |

### 独立黄金线序向量（与 GM-1 `storage_phase3_tests.cpp` 完全一致）
`ch=2 (FSRPC), seq=0x002A, cmd=0x0006 (READ), flags=0, session_id=0x12345678, payload={0x01, 0x02, 0x03, 0x04}`：
```text
4B 4C 53 46 01 02 2A 00 06 00 00 00 78 56 34 12
04 00 00 00 4F 18 DD E2 CD FB 3C B6 01 02 03 04
```

## 2. 字节流成帧与重同步（`FsLinkStreamRx`）
- 零动态分配字节流解析器，支持从任意噪声、伪 `"FSLK"` 前导、截断帧或载荷 CRC 错误中按字节滑窗恢复，直至锁定下一合法帧头（`magic + version + header_crc + payload_len <= max`）并完成 `payload_crc` 校验。

## 3. 通道、前端三态与重试退避
- **Control (`ch=0`)**：`PING (0x0001)`、`SET_FRONTEND (0x0010)`、`GET_FRONTEND_ALL (0x0011)`、`SYNC_SNAPSHOT (0x0020)`。
- **前端三态闭环**：每通道独立维护 `desired / in_flight / applied` 与超时计时；同步应用直接回 `APPLIED (1)`，异步接受回 `ACCEPTED (0)` 并在完成或超时后通过 `FRONTEND_STATUS (0x0104)` 异步事件通知 Zynq 更新 `applied` 或保留旧值并上报 `FAILED (2)`。
- **Event (`ch=1`)**：`KEY_EVENT (0x0101)`、`KNOB_EVENT (0x0102)`、`TOUCH_EVENT (0x0103)`、`FRONTEND_STATUS (0x0104)`；Zynq 侧提供 `fslink_event_to_ui_cmd` / `fslink_client_handle_event` 转译为 `UI:KEY / UI:KNOB / UI:TOUCH` 命令并更新前端状态。
- **重试退避与幂等去重**：Zynq 侧在发送失败 / 超时 / CRC 错时执行指数退避（`base_backoff_ms << attempt`，上限 `max_backoff_ms`）并分别统计 `send_errors / timeouts / crc_errors / total_backoff_ms`；STM32 侧按完整请求指纹 `(session_id, channel, seq, cmd, payload_len, payload_crc)` 做幂等缓存，避免序号复用误返旧结果。

## 4. `FsLinkTransport` 双形态抽象
- 提供 SPI+IRQ 字节流仿真传输（`FsLinkSpiIrqSim`，底层经 `FsLinkStreamRx`）与 I²C 事务仿真传输（`FsLinkI2cSim`），上层协议与客户端零改动切换。
