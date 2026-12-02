# FreeScope `storage/` 设计冻结文档（F1 Phase 0）

- **任务编号**：`GM-1`（F1 Phase 0–4）
- **状态**：Phase 0 设计冻结（纯主机/PC 仿真验证，Phase 0–4 严禁触碰硬件 Flash/SD）
- **依据**：`zynq/docs/FLASH_FS_BASELINE_PLAN.md`（v2）、`设计文档/10_任务编排/长基线任务编排.md`

---

## 1. Zynq-7020 A/B 双槽启动方案选型（Phase 0 冻结结论）

### 1.1 候选对比（核对 UG585 QSPI / BootROM 章节与 XAPP1079）

| 维度 | 方案 A：BootROM MultiBoot 偏移软复位 | **方案 B：金 FSBL 二级加载（选定）** |
|---|---|---|
| BootROM 24-bit 寻址（前 16 MiB） | 满足（偏移需 32 KiB 对齐） | 满足（`BOOT0`、`BOOTCTL`、`SLOT_A`、`SLOT_B`、`FACTORY` 全部在 `0x0000000–0x0FFFFFF` 内） |
| OTA 断电 100% 可启动 | 依赖 BootROM fallback 扫头，半写入镜像若头部先落盘可能误认 | **100% 确定性**：`BOOT0` 出厂只读永不改写；`BOOTCTL` 双 64 KiB 扇区交替日志写 + CRC32 + `confirmed` 标志，任意时刻断电必落回有效旧槽 |
| 槽位内容 | 完整 `BOOT.bin`（含冗余 FSBL） | 紧凑应用镜像包（Manifest+CRC32+SHA256 + PL `.bit` + CPU0 ELF + CPU1 ELF） |
| 回退控制 | 受限（BootROM 无尝试次数计数） | `BOOTCTL` 记录 `boot_attempts`（默认上限 3 次），应用健康自检后写 `confirmed=1`，否则自动切回另一槽 |

### 1.2 冻结结论
选定 **方案 B（金 FSBL 二级加载）**，且 `SLOT_A` (`0x0100000`) 与 `SLOT_B` (`0x0840000`) 仍然保持 **64 KiB & 32 KiB 双重对齐**并全部位于前 16 MiB，保留未来兼容 MultiBoot 的物理布局能力。

---

## 2. 实测 CJK 字体体积与 `FONTS` 分区定稿

在宿主环境使用 `fontTools` 对 **Noto Sans SC（SIL Open Font License 1.1）** `NotoSansSC-VF.ttf`（`17,773,244 B`，SHA-256 `763146584cf0710223441356b4395e279021b0806c196614377a7a0174ae074a`，实例化 `wght=400` 静态 TrueType `glyf/loca` 轮廓，同时服务 LVGL `tiny_ttf` 与 PDF `CIDFontType2 + Identity-H + ToUnicode`）实测结果如下：

| 字符集 | 请求码位数 | 原始 TTF 大小 | Deflate(9) 压缩大小 | 压缩比 |
|---|---:|---:|---:|---:|
| **GB2312 一级 + ASCII + 工程符号** (`Ω µ ° ± × ÷ ≤ ≥ Δ Σ ∞` 等) | 3,892 | **1,119,532 B (1.068 MiB)** | **733,914 B (0.700 MiB)** | 65.6% |
| **GB2312 一+二级 + ASCII + 工程符号** | 6,900 | **2,123,064 B (2.025 MiB)** | **1,363,064 B (1.300 MiB)** | 64.2% |

### 冻结结论
- **`FONTS` 分区由保守预算 4 MiB 精准收敛为 `2 MiB`（`0x1200000 .. 0x13FFFFF`）**：
  - 默认可存放 **Deflate(9) 压缩的完整 GB2312 一+二级 6,763 字**（`1.300 MiB < 2 MiB`，开机解压至 DDR 仅占 `2.025 MiB`），或无压缩存放 GB2312 一级 3,755 字（`1.068 MiB < 2 MiB`）。
  - 释放出的 `+2 MiB` 直接归入 `MEDIAFS`，32 MiB 芯片媒体区由 10 MiB 提升至 **12 MiB**（+20%），64 MiB 芯片媒体区为 **44 MiB**。
- 许可证：Noto Sans SC 为 **SIL OFL 1.1**，可商用；入库字体文件必须附带 `OFL-1.1.txt`。

---

## 3. 自动推导分区表（32 MiB / 64 MiB 同代码零改动）

| 分区 | 偏移 | 大小 | 区块特性 | 说明 |
|---|---:|---:|---|---|
| `BOOT0` | `0x0000000` | 0.5 MiB | 64 KiB 对齐，前 16 MiB | 金 FSBL（出厂只读，OTA 禁写） |
| `BOOTCTL` | `0x0080000` | 0.5 MiB | 双 64 KiB 扇区交替日志 | 布局表 + A/B 槽元数据 + 尝试计数 + CRC32 |
| `SLOT_A` | `0x0100000` | 7.25 MiB | 64 KiB & 32 KiB 对齐，前 16 MiB | 应用镜像槽 A |
| `SLOT_B` | `0x0840000` | 7.25 MiB | 64 KiB & 32 KiB 对齐，前 16 MiB | 应用镜像槽 B |
| `FACTORY` | `0x0F80000` | 0.5 MiB | 64 KiB 对齐，前 16 MiB | 出厂序列号 / MAC / 前端校准（运行时只读） |
| `SYSFS` | `0x1000000` | 2.0 MiB | littlefs 4 KiB 块 | 设置存档 v5、预设、用户校准、seq 计数、日志 |
| `FONTS` | `0x1200000` | 2.0 MiB | 只读整块（头部尾写+CRC32） | OFL 1.1 中文字体子集（原始或 Deflate） |
| `MEDIAFS` | `0x1400000` | `flash_size - 20 MiB` | littlefs 64 KiB 块 | 32 MiB 芯片 **12 MiB**；64 MiB 芯片 **44 MiB**（`/shots`、`/pdf`） |

> 所有 `>= 0x1000000`（16 MiB 以上）访问在硬件驱动层强制使用 **4 字节地址专用指令（0x6C/0x12/0x21/0xDC）**，严禁切换器件进入 4B 模式（`0xB7`），防止软复位后 BootROM 3 字节寻址异常。

---

## 4. littlefs v2.9.3 参数与掉电语义

- **版本**：vendored `littlefs v2.9.3`（BSD-3-Clause，位于 `storage/third_party/littlefs/`）：
  - `lfs.c` (`195,174 B`): `4a221443c1936be4d41d8f400cd2fd055695196acadef35fcb227eb7e90f6db5`
  - `lfs.h` (`26,439 B`): `37cefbc6983f19ada481bda913199d917cbb8c82d53a43dca369d62f669c64e6`
  - `lfs_util.c` (`988 B`): `f2fbde533670560434bd9f5a547174cc7c5a4670a02c47b4bd85180dced8b2ec`
  - `lfs_util.h` (`7,499 B`): `03e912a6e9894c9d10c61f5da22b89ebe0bb778af67972d7b67a5f160731bf72`
  - `LICENSE.md` (`1,523 B`): `0cb4ff1daf5fdc1359c6a6ee3116092f08fc100c9d58b1b77ab17bfd801f856d`
- **静态零分配配置**：`LFS_NO_MALLOC` + `LFS_NO_DEBUG` + `LFS_NO_WARN` + `LFS_NO_ERROR`，全静态 `read_buffer / prog_buffer / lookahead_buffer`。
- **`SYSFS`（2 MiB）**：`block_size=4096`、`block_count=512`、`read_size=16`、`prog_size=256`、`cache_size=512`、`lookahead_size=64`、`block_cycles=500`、`name_max=255`。
- **`MEDIAFS`（12 / 44 MiB）**：`block_size=65536`、`block_count=192 (32M) / 704 (64M)`、`read_size=16`、`prog_size=256`、`cache_size=4096`、`lookahead_size=128`、`block_cycles=500`、`name_max=255`。
- **首启格式化守卫**：挂载失败时仅在验证块 0 与块 1 全为 `0xFF`（空白出厂分区）时允许自动 `lfs_format`；若已有数据或读取异常，拒绝格式化并返回 `CorruptNeedsManualFormat`。
- **掉电安全写流程**：禁止用户直接写入或重命名为 `*.tmp`；写入走 `<name>.tmp` → `lfs_file_sync` → 校验已落盘字节数 → 原子 `lfs_rename` 覆盖目标名；挂载时以零动态分配 DFS 游标递归清理根目录及全部子目录残留 `*.tmp`（支持任意宽度兄弟目录，超深/超长路径显式报错而不静默跳过）。
- **配额**：保留比例夹紧在 `[10%, 50%]`（默认 `10%`），覆盖写入文件与创建目录；空间不足默认拒绝并返回 `NoSpace`，自动删最旧为可选策略（默认关闭）。

---

## 5. Phase 2 实测文件体积与容量预算回填

基于 `storage_phase2_tests` 在 `2160×1080` RGB565 示波器画面上的实测数据（PNG Sub 过滤 + 零分配固定哈夫曼 LZ77，PDF 复用同一 zlib 流 + `14.0 KiB` Noto Sans SC TrueType 子集，已通过 Pillow 逐像素与 `pypdf` / `PyMuPDF` 中文复制校验）：

| 文件类型 | 实测大小 | littlefs 64 KiB 块占用 | 32 MiB (`MEDIAFS` 12 MiB / 90% 可用) | 64 MiB (`MEDIAFS` 44 MiB / 90% 可用) | PC 编码耗时（A9 估算） |
|---|---:|---:|---:|---:|---|
| 4 通道常规 2160×1080 PNG | `83,383 B` (`81.4 KiB`) | `128 KiB` (2 块) | **~86 张** | **~316 张** | PC `286 ms`（A9 估算 `~1.2–1.8 s`） |
| 高噪/重余晖 2160×1080 PNG | `241,786 B` (`236.1 KiB`) | `256 KiB` (4 块) | **~43 张** | **~158 张** | PC `289 ms`（A9 估算 `~1.3–1.9 s`） |
| 单页中文 PDF（含 2160×1080 图） | `103,150 B` (`100.7 KiB`) | `128 KiB` (2 块) | **~86 份** | **~316 份** | 复用 zlib，PDF 组装 PC `0.2 ms` |
| 双页中文 PDF（含 2160×1080 图） | `115,021 B` (`112.3 KiB`) | `128 KiB` (2 块) | **~86 份** | **~316 份** | 复用 zlib，PDF 组装 PC `< 0.5 ms` |

---

## 6. 待用户确认的外部硬件决策（不阻塞 Phase 0–4）

1. STM32 ↔ Zynq 物理总线（推荐 SPI ≥ 20 MHz + IRQ，I²C 仅作控制）及主从关系；
2. 64 MiB Flash 具体器件型号（核对是否双 Die 与 4B 指令集）；
3. Phase 5 前需书面解除 QSPI 写擦红线（并限定仅 `>= 0x1000000` 区域）及确认新板 IO0/IO1 修正状态。
