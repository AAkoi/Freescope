# FSRPC：Zynq ↔ STM32 文件服务协议规格（v1 草案）

- **归属**：`GM-1`（与 `GM-2` 的 `link/` 通道复用头对齐）
- **字节序**：所有多字节整数字段均为 **小端序（Little-Endian）**
- **参考实现**：`storage/fsrpc/`（纯 C99/C11，零动态分配，Zynq 客户端与 STM32 服务端共用）

---

## 1. 公共链路帧头（对齐 `link/` 与 `zynq/net/scope_proto.h`）

```c
#define FREESCOPE_LINK_MAGIC      0x46534C4Bu /* "FSLK" LE */
#define FREESCOPE_LINK_VERSION    1u
#define FREESCOPE_CH_CONTROL      0u          /* 前端 / ADC / 按键配置 */
#define FREESCOPE_CH_EVENT        1u          /* 按键 / 旋钮 / 触摸 / 异步状态事件 */
#define FREESCOPE_CH_FSRPC        2u          /* SD 卡文件服务通道 (FSRPC) */

typedef struct {
    uint32_t magic;       /* 0x46534C4B */
    uint8_t  version;     /* 1 */
    uint8_t  channel;     /* 2 = FSRPC */
    uint16_t seq;         /* 递增序列号（请求与应答匹配） */
    uint16_t cmd;         /* 命令码 / 应答码 */
    uint16_t flags;       /* bit0=RESPONSE, bit1=ERROR, bit2=MORE */
    uint32_t session_id;  /* STM32 每次上电随机/单调生成，变化则作废句柄 */
    uint32_t payload_len; /* 载荷字节数 (0 .. 32768 + 64 协议封包余量) */
    uint32_t header_crc;  /* 前 20 字节的 IEEE CRC32 */
    uint32_t payload_crc; /* payload 的 IEEE CRC32 (len==0 时为 0) */
} FreescopeLinkHeader;    /* 固定 28 字节 */
```

---

## 2. FSRPC 命令集（`channel == 2`）

| 命令码 | 名称 | 请求载荷 | 应答载荷 | 说明 |
|---:|---|---|---|---|
| `0x0001` | `HELLO` | `client_ver(u16), max_chunk(u32)` | `server_ver(u16), max_chunk(u32), caps(u32)` | 协商块大小（默认 4 KiB，上限 32 KiB）并获取 `session_id` |
| `0x0002` | `STATFS` | 无 | `total_bytes(u64), free_bytes(u64), card_state(u8), ro(u8)` | 查询 SD 卡状态、容量、只读标志 |
| `0x0003` | `LIST` | `cursor(u32), max_entries(u16), path_len(u16), path(UTF-8)` | `next_cursor(u32), eof(u8), count(u16), entries[]` | 分页列目录（支持 ≥10,000 文件不爆 RAM） |
| `0x0004` | `STAT` | `path_len(u16), path(UTF-8)` | `size(u64), mtime(u32), is_dir(u8), ro(u8)` | 单文件/目录元信息 |
| `0x0005` | `OPEN` | `mode(u8: R/W/CREATE/TRUNC), path_len(u16), path(UTF-8)` | `handle(u32), size(u64)` | 打开文件返回句柄 |
| `0x0006` | `READ` | `handle(u32), offset(u64), req_len(u32)` | `eof(u8), data_len(u32), data[]` | 随机偏移分块读（支持 46 MiB 手册流式下载） |
| `0x0007` | `WRITE` | `handle(u32), offset(u64), data_len(u32), data[]` | `written(u32)` | 分块写（受沙箱写权限控制） |
| `0x0008` | `CLOSE` | `handle(u32)` | 无 | 关闭句柄并刷盘 |
| `0x0009` | `RENAME` | `old_len(u16), new_len(u16), old_path, new_path` | 无 | 同卷原子重命名 |
| `0x000A` | `REMOVE` | `path_len(u16), path(UTF-8)` | 无 | 删除文件或空目录 |
| `0x000B` | `MKDIR` | `path_len(u16), path(UTF-8)` | 无 | 创建目录 |
| `0x000C` | `SETTIME` | `unix_utc_sec(u64)` | 无 | 下发 PC 同步时间给 STM32 写 FAT 时间戳 |
| `0x00F0` | `EVENT` | — | `event_type(u8: INSERT/REMOVE/RO/ERR), detail(u32)` | STM32 异步上报插拔/写保护事件 |

---

## 3. 错误码、背压与安全规则

- **状态码**（置 `flags |= ERROR` 时载荷前 8 字节为 `int32_t err_code; uint32_t retry_after_ms;`）：
  - `0 = OK`, `-1 = IO_ERR`, `-2 = NO_CARD`, `-3 = NOT_FOUND`, `-4 = EXISTS`, `-5 = NO_SPACE`, `-6 = READ_ONLY`, `-7 = INVALID_PATH`, `-8 = BAD_HANDLE`, `-9 = SESSION_EXPIRED`, `-10 = BUSY`（带 `retry_after_ms`，Zynq 异步退避不得阻塞 UI）, `-11 = CRC_ERR`, `-12 = TOO_LARGE`。
- **会话一致性**：STM32 复位或拔卡重插会递增/重随机 `session_id`；Zynq 检测到变化后立即作废全部本地打开句柄并向上层报告离线/重置。
- **沙箱与路径安全**：STM32 服务端强制校验 UTF-8、`..` 逃逸、FAT 非法字符与保留名（复用 `storage/src/name_rules` 规则）；默认整卡可读，仅 `/Freescope` 子树可写。
- **物理传输无关**：上层仅依赖 `LinkTransport`（`send_frame / recv_frame`），SPI 20–50 MHz 与 I²C 均复用同一帧格式。
