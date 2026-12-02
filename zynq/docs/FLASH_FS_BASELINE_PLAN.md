# F1 研发任务计划：Flash 小文件系统基线 + STM32 SD 卡扩展存储（固件 / 截图 / PDF）

- **任务编号**：`F1`
- **创建日期**：2026-12-02　**修订**：2026-12-02（v2，见 §9 修订记录）
- **任务状态**：**仅基线计划，暂不执行**（后续交给 Gemini 按 Phase 逐步实施）
- **适用硬件**：Zynq 板载 W25Q256（256 Mbit = **32 MiB**），后续换 **64 MiB**（512 Mbit 级，型号待定）；STM32 端外挂 **SD 卡**（容量不限，用户自配）
- **已确定的决策**（用户 2026-12-02 确认）：
  1. Zynq 端 **保留 A/B 双启动槽**；
  2. Zynq 端 Flash 文件系统用 **littlefs**；
  3. **必须支持中文**（文件名、PDF 内容、UI 文件列表显示）；
  4. STM32 端放 SD 卡扩展空间；**Zynq 读数据时要能看到 STM32 SD 卡上的文件**（统一文件视图）。
- **核心原则**：布局由 Flash 实际容量**自动推导**，32 → 64 MiB 不改业务代码；先在 PC 模拟器里用"文件模拟 NOR / 文件夹模拟 SD"跑通，再碰板子。

---

## 0. 必读：当前约束（Gemini 开工前先读，不得违反）

| # | 约束 | 来源 |
|---|---|---|
| 1 | **板载 W25Q256 的 IO0/IO1 与 MIO2/MIO3 反接，硬 QSPI 无法工作**；当前全部实板测试走 JTAG 易失性 RAM 运行 | `设计文档/02_软件接口/软件接口清单.md:23`、`zynq/docs/NET_SERVER_BASELINE_PLAN.md:56` |
| 2 | 项目既有红线：**严禁任何 QSPI/SD/EEPROM/eFuse 的擦除/写入**。F1 的 Phase 0–4 **全部不碰硬件**；碰硬件的 Phase 5 起必须先由用户**书面解除红线** | `NET_SERVER_BASELINE_PLAN.md:61` |
| 3 | Zynq BootROM 只能从 Flash **前 16 MiB** 加载启动镜像（24 位寻址）；>16 MiB 区域只能由 FSBL/应用自写驱动访问。**启动相关分区必须全部放在前 16 MiB 内** | UG585 QSPI 章节（实施时核对原文） |
| 4 | 存储核心（布局、命名、VFS、PNG/PDF、FSRPC 编解码）沿用 `dsp/` 纯度规范：**无 OS/硬件依赖**，仅通过 `FlashHal` / 传输接口与平台耦合 | `simulator/docs/ARCHITECTURE.md` |
| 5 | AMP：QSPI 控制器只能由**一个核**访问（建议 CPU1），CPU0 保持 UI 帧率 | `zynq/amp/cpu0/cpu0_linker.ld`、`PROJECT_STATUS.md` |
| 6 | **STM32 ↔ Zynq 物理总线（SPI 还是 I²C、谁是主）尚未决定**；STM32 固件工程目前**不在本仓库** | `设计文档/07_STM32固件/STM32固件设计.md` 待审核问题 1；`软件接口清单.md:19` |

---

## 1. 容量盘点（实测 + 估算）

### 1.1 固件体积（来自 `zynq/build/` 实际产物）

| 组件 | 大小 | 说明 |
|---|---:|---|
| `amp_cpu0_ui.bin` | 1,796,284 B | 含 1.1 MB Barlow 字体数据 |
| `amp_cpu1_net.bin` | 164,294 B | lwIP + HTTP/WS（Web 页 gzip 仅 16 KiB，已嵌入） |
| PL 比特流 | ≈ 4.05 MB | 7z020 未压缩 `.bit` 大小固定（估算；bootgen 可压缩到 ~1.5–3 MB） |
| FSBL | ≈ 0.15 MB | **估算**，待构建后实测 |
| **合计应用镜像** | **≈ 6.16 MB（5.87 MiB）** | 一个启动镜像 |

→ 每个启动槽 **7.25 MiB**，余量约 1.38 MiB（≈ 19%）。**中文字体不放进启动槽**（见 §3.4），避免挤占槽空间。

### 1.2 截图（PNG，2160×1080）

- 工程内现有 36 张完整 UI 截图：**中位 147 KB，P90 173 KB，最大 195 KB**（`simulator/shots`、`simulator/docs/screens`）。
- 这些是模拟器画面，**真实采集有噪声 + 64 级荧光余晖，压缩率会更差**。规划取 **最佳 150 KB / 典型 300 KB / 最差 500 KB**；Phase 2 用加噪合成图实测后修正。
- 原始 BMP 不作为存储格式（RGB565 4.67 MB，24 位 7 MB，32 位 9.3 MB）。PNG 无损，不破坏波形细节。

### 1.3 PDF（含中文）

- 内容 = 1 张嵌入截图 + 文本（测量表、标题、备注，含中文）。**截图直接复用 PNG 的 IDAT 作为 FlateDecode 图像流（`/Predictor 15`），不重新压缩**。
- 中文文本：**运行时对 CJK 字体做子集化后嵌入**（只嵌本页用到的字，通常几十到一二百个字 → **+60–100 KB/份，估算**）。
- 单页中文 PDF 规划 **≈ 420 KB**；多页报告规划 **≈ 1.1 MiB**。
- 仓库里 `MXO5_UserManual_en_15.pdf` = 48,634,590 B（46.4 MiB）：**Zynq Flash 无论 32 还是 64 MiB 都放不下**；但**可以放在 STM32 的 SD 卡上，由 Zynq 通过统一文件视图读取/下载**（这是 SD 扩展的典型用途）。

---

## 2. Zynq Flash 分区布局（容量自动推导）

### 2.1 固定部分（32/64 MiB 完全相同，启动相关全在前 16 MiB）

| 偏移 | 大小 | 名称 | 内容 |
|---|---:|---|---|
| `0x0000000` | 0.5 MiB | `BOOT0` | **金 FSBL 引导镜像**（BootROM 从偏移 0 加载；仅出厂/维修写入，OTA 不改）。负责读 `BOOTCTL`、选槽、失败回退 |
| `0x0080000` | 0.5 MiB | `BOOTCTL` | 布局表 + 槽位元数据（当前槽/版本/CRC/尝试计数/回退标志），**2 个 64 KiB 扇区交替日志写** |
| `0x0100000` | 7.25 MiB | `SLOT_A` | 应用镜像（比特流 + CPU0 + CPU1 ELF + manifest） |
| `0x0840000` | 7.25 MiB | `SLOT_B` | 另一份应用镜像（OTA 写入**非当前槽**） |
| `0x0F80000` | 0.5 MiB | `FACTORY` | 出厂数据：序列号、MAC、ADC/前端出厂校准。**写一次，运行时只读** |
| `0x1000000` | 2 MiB | `SYSFS` | littlefs（4 KiB 块）：设置、预设、用户校准、日志轮转 |
| `0x1200000` | 4 MiB | `FONTS` | **只读**中文字体分区（见 §3.4）；整体带版本 + CRC32，头部最后写入（写一半=无效） |

### 2.2 自动部分

```
MEDIAFS 起点 = 0x1600000 (22 MiB)
MEDIAFS 大小 = flash_size - 22 MiB   →  32 MiB 芯片: 10 MiB；64 MiB 芯片: 42 MiB
```

`MEDIAFS`：littlefs，**块大小默认 64 KiB**（理由见 §3.2），目录：`/shots/*.png`、`/pdf/*.pdf`。

> `FONTS` 默认 4 MiB 是**保守预算**。若 Phase 0 实测 GB2312 一级字（3755 字）压缩后能放进 2 MiB，可缩到 2 MiB，32 MiB 芯片媒体区变 12 MiB。**这个取舍待 Phase 0 实测后定。**

### 2.3 启动与 A/B 方案（Phase 0 二选一，结论写入 `storage/docs/DESIGN.md`）

用户已确认**必须保留 A/B**，因此不允许"退化为单槽"。两个候选实现：

| 方案 | 机制 | 要点 |
|---|---|---|
| **A. BootROM/FSBL MultiBoot + 回退** | 槽内放完整 `BOOT.bin`；FSBL 写 MultiBoot 偏移（32 KiB 倍数）后软复位，BootROM 按偏移再启动 | 需核对 UG585 与 XAPP1079；偏移必须 32 KiB 对齐（上表满足） |
| **B. 二级加载（推荐倾向）** | `BOOT0` 的金 FSBL 读 `BOOTCTL` 选槽，自己从槽里按 manifest 加载比特流 + 两个 ELF；失败计数超限切回另一槽 | 引导逻辑自己掌控，不依赖 BootROM 回退细节；需要定制 FSBL（读 QSPI + 校验 + 启动 CPU1） |

两个方案共用同一张布局表。**选择依据**：哪个能在"OTA 写入中任意时刻断电"测试里 100% 能启动。

### 2.4 容量自动探测

1. 先读 **SFDP（JESD216）** 的密度字段得总容量。
2. SFDP 不可用时回退 JEDEC ID 查表。**注意**：W25Q256 容量字节为 `0x19`，很多 512 Mbit 器件用 `0x20`（不是 `0x1A`），**不能用 `1<<n` 推**，必须查表 + SFDP 交叉校验。
3. 容量 < 32 MiB 或不在表内 → **拒绝挂载并报错，不得猜测**。
4. >16 MiB 一律用 **4 字节地址专用指令**（如 `0x6C/0x12/0x21/0xDC`），**不进入 4 字节模式（B7）**，否则复位后 BootROM 用 3 字节寻址会读错。
5. 64 MiB 芯片（尤其 512 Mbit 级）核对数据手册：是否双 Die、是否需要 Die Select、4 字节指令支持。**型号确定前标记"待确认"**。

### 2.5 首次上电 / 换芯片

- 换新 64 MiB 空白芯片后，原数据无法保留（拆焊），`SYSFS`/`MEDIAFS` 读不到有效超级块时**自动格式化**，大小按探测容量；`BOOT0`、槽位、`FONTS` 由 `tools/make_flash_image.py --size 32|64` 生成整片镜像，用编程器一次烧写。
- `BOOTCTL` 的布局表含 `layout_version`、`flash_size`、各分区偏移/大小、CRC32。启动时校验：表与探测容量不一致 → 进入"只读 + 告警"，不自动改写。

---

## 3. Zynq Flash 文件系统与存储策略

### 3.1 littlefs（已确定）

- 掉电安全（写时复制 + 原子 rename）、动态磨损均衡、低 RAM、适合 NOR。
- **vendored 固定版本**（v2.9+，BSD-3）放入 `storage/third_party/littlefs/`，记录 SHA-256，不在线拉取。
- 参数：`read_size=16`、`prog_size=256`、`cache_size=4096`、`lookahead` 按 `block_count/8`、`block_cycles=500`、**`name_max=255`（字节）**（中文名每字 3 字节 UTF-8）。

### 3.2 块大小权衡（Phase 5 实测定稿）

W25Q 典型擦除时间（**数据手册典型值估算，以实测为准**）：4 KiB ≈ 45 ms，64 KiB ≈ 150 ms，页编程 256 B ≈ 0.4 ms。

| 媒体区块大小 | 保存 300 KiB 截图典型耗时 | 每文件平均浪费 | 结论 |
|---|---:|---:|---|
| 4 KiB | ≈ 75 × 45 ms + 0.5 s ≈ **3.9 s** | ≈ 2 KiB | 容量多约 9%，慢 3 倍 |
| **64 KiB（默认）** | ≈ 5 × 150 ms + 0.5 s ≈ **1.3 s** | ≈ 32 KiB | 文件少而大，选它 |

小而碎的数据（设置、日志）放 `SYSFS`（4 KiB 块），不放 `MEDIAFS`。

### 3.3 命名、配额、保存流程

- **文件名一律 UTF-8（NFC 规范化）**。默认自动名为 ASCII：`S_<seq>_<时间>.png`、`R_<seq>_<时间>.pdf`；用户可通过 Web / PC / SCPI **改成中文名**（设备本体没有输入法，**中文名只能由 PC/浏览器侧输入**）。URL 用百分号编码 UTF-8，SCPI 字符串用 UTF-8 引号串，JSON 一律 UTF-8。
- `seq` 是 `SYSFS` 中的单调计数；设备目前没有 RTC，时间戳由 PC 联网同步，没时间就只用 `seq`。
- **保存流程**（掉电安全）：写 `*.tmp` → 校验 → `lfs_rename`；启动时清理残留 `.tmp`。
- **配额**：始终保留 **≥ 10% 空闲**；空间不足默认**拒绝并提示**，"自动删最旧"为可选开关（默认关）。
- **设置写入**：只在变更时写，至少 2 s 去抖（NOR 约 10 万次擦写），用 `ScopeModel::saveSettings` 的版本化块（`simulator/src/core_storage.cpp`）。
- **不在 Flash 上存缩略图**（64 KiB 块太浪费），缩略图由 PNG 解码后缩小，内存按需缓存。

### 3.4 中文支持（文件名 + PDF + UI 显示）

| 项 | 方案 |
|---|---|
| 文件名 | UTF-8 + NFC；跨卷公共命名规则见 §5.3（FAT 非法字符、尾部点/空格、保留名、长度） |
| 字体来源 | 开源可商用 CJK 字体（候选：Noto Sans SC / 思源黑体，SIL OFL；实施时**核对许可证并把许可证文本随字体入库**）。**不要使用来源不明的字体** |
| 字符集 | 先做 **GB2312 一级（3755 字）+ ASCII + 常用符号/单位（Ω µ ° ± 等）**；二级（共 6763 字）按 Phase 0 的体积实测决定 |
| 字体存放 | `FONTS` 分区（只读，整体 CRC）；启动时拷到 DDR（≤ 4 MiB）。可选：存 deflate 压缩版，启动时解压到 DDR（预计省 ~35%，用于缩小分区，**估算**） |
| PDF | 运行时子集化：按页面用到的字生成 **CIDFontType2 + Identity-H + ToUnicode**，保证可复制/可搜索；需要一个小型 TTF 子集器（glyf/loca/cmap/hmtx/head/hhea/maxp）。备选：Type3 位图字（体积大、不可缩放，仅作降级） |
| UI | 文件列表/保存对话框显示中文名：优先用 LVGL `tiny_ttf` 从 DDR 里的同一字体渲染，**同一份字体服务 UI + PDF**。整个 UI 汉化**不在 F1 范围**，只保证文件相关界面能显示中文 |
| 验证 | 文件名含中文、中日混排、emoji（应拒绝或替换）、超长名；PDF 在 Acrobat / Chrome / PDF.js 三种阅读器打开且文字可复制 |

---

## 4. Zynq Flash 能存多少（估算，含 `FONTS` 4 MiB）

**方法**：`可用 = 媒体区 × 90% − 512 KiB（根目录 + /shots + /pdf 各占一对 64 KiB 元数据块）`；每文件占用 = `文件大小 + 32 KiB`（块内尾部平均浪费）。

| | **32 MiB 芯片** | **64 MiB 芯片** |
|---|---:|---:|
| 媒体区 | 10 MiB | 42 MiB |
| 可用 | ≈ 8.5 MiB（8,704 KiB） | ≈ 37.3 MiB（38,195 KiB） |
| PNG 截图 · 最佳（150 KB） | **≈ 47 张** | **≈ 209 张** |
| PNG 截图 · 典型（300 KB） | **≈ 26 张** | **≈ 115 张** |
| PNG 截图 · 最差（500 KB） | **≈ 16 张** | **≈ 71 张** |
| 单页中文 PDF（≈ 420 KB） | **≈ 19 份** | **≈ 84 份** |
| 多页中文 PDF（≈ 1.1 MiB） | **≈ 7 份** | **≈ 33 份** |
| **推荐混合配额** | 14 截图 + 6 单页 PDF + 1 多页 PDF | 60 截图 + 25 单页 PDF + 5 多页 PDF |

> 规划数字。**Phase 2 实测截图/PDF 体积后必须回填本表**。`FONTS` 缩到 2 MiB 则 32 MiB 芯片媒体区 +2 MiB（约 +5 张典型截图）。
> **32 MiB 板载 Flash 容量偏紧，这正是引入 STM32 SD 卡的原因**：长期留存、大文件、手册 PDF 放 SD，板载 Flash 只放"最近的少量文件 + 固件 + 设置"。

### 4.1 STM32 SD 卡容量（对比）

| | 说明 |
|---|---|
| 文件系统 | **FAT32 / exFAT**（PC 直接读卡，最大兼容；FatFS 带 LFN） |
| 16 GiB 卡 | 典型 300 KB 截图（FAT32 簇 32 KiB，平均多占 ~16 KiB）≈ **5 万张以上**；实际上限取决于目录组织而非容量 |
| 手册 PDF（46.4 MiB） | ✅ 可放 |
| 目录规模 | 单目录文件数过多会拖慢列目录 → 默认按月分目录 `/Freescope/shots/2026-12/`，**列表必须分页**（见 §5） |

---

## 5. STM32 SD 卡扩展与统一文件视图

### 5.1 目标

Zynq 上所有"看文件"的入口（本机 UI、Web、SCPI、PC 上位机）看到**同一棵虚拟目录树**：

```
/                       ← 虚拟根
├── int/                ← Zynq 板载 Flash（MEDIAFS，littlefs）
│   ├── shots/  pdf/
└── sd/                 ← STM32 端 SD 卡（经 STM32 链路远程访问）
    └── （整张卡的目录，只读为主，写入受限）
```

### 5.2 分层

```
应用/UI/HTTP/SCPI
        │  （只认路径，不关心卷在哪）
        ▼
    VFS 层  storage/src/vfs.{hpp,cpp}      挂载表、路径规范化、跨卷复制/移动、配额
   ┌────┴─────────────┐
LfsVolume            RemoteVolume
(Zynq MEDIAFS)       (STM32 SD，经 FSRPC)
   │                   │
FlashHal            LinkTransport（SPI/I²C 驱动，平台实现）
```

统一接口 `Volume`：`statfs / stat / list(分页 cursor) / open / read(offset,len) / write / close / rename / remove / mkdir`。

### 5.3 公共命名规则（两种卷都必须通过，保证跨卷复制不出错）

- UTF-8，NFC；**单个名字 ≤ 255 字节**，整条路径 ≤ 256 字节（规划值，实施时核对 FatFS/littlefs 实际上限）。
- 拒绝 FAT 非法字符 `\ / : * ? " < > |` 与控制字符；拒绝尾部点/空格、`CON/PRN/AUX/NUL/COM1..9/LPT1..9` 等 Windows 保留名；拒绝 `..`、绝对路径逃逸。
- FAT 大小写不敏感：同卷内命名冲突按大小写不敏感判定；跨卷复制遇冲突自动加 `_1`。
- 提供一个 **纯函数 `sanitize_name()` + 单元测试向量**，STM32 端复用同一份 C 实现。

### 5.4 FSRPC：Zynq ↔ STM32 文件服务协议（Zynq 为客户端）

沿用项目已有风格（对齐 `zynq/net/scope_proto.h`：小端定长头 + CRC32）。**协议规格与参考编解码代码放 `storage/fsrpc/`，纯 C，无依赖，STM32 与 Zynq 两端共用。**

| 项 | 规划 |
|---|---|
| 帧 | `magic` / `version` / `channel` / `seq` / `cmd` / `flags` / `len` / `crc32`；长度上限 + 每块 CRC32 |
| 通道复用 | 同一条 STM32 链路上区分 `0=控制/配置`、`1=事件`、`2=文件服务`，避免文件传输堵住按键/旋钮事件（**需与 STM32 固件设计的 "PS 通信" 一起定**） |
| 命令 | `HELLO`（版本/能力/会话 id/块大小上限）、`STATFS`（总量/剩余/卡状态）、`LIST`（路径 + cursor，分页返回）、`STAT`、`OPEN/READ(offset,len)/WRITE/CLOSE`、`RENAME`、`REMOVE`、`MKDIR`、`SETTIME`、`EVENT`（卡插入/拔出、写保护、错误） |
| 会话 | STM32 重启 → 会话 id 变化 → Zynq 作废所有句柄并向上层报 `卡离线` |
| 块大小 | 默认 4 KiB，可协商到 32 KiB；每块 CRC32，失败重试 N 次再报错 |
| 背压 | SD 写入偶尔延迟几百毫秒；STM32 返回 `BUSY(retry_after_ms)`，Zynq 不得死等，任务异步 |
| 事件 | 卡插拔通过 **STM32→Zynq 的 IRQ/GPIO 或轮询 `STATFS`** 通知（取决于总线方案） |
| 安全 | STM32 端**路径规范化 + 沙箱**；默认**只读 + 仅 `/Freescope` 目录可写**（可配置）；单次请求大小/并发数上限 |
| 时间 | `SETTIME`：Zynq 把 PC 同步来的时间下发给 STM32，用于写 FAT 时间戳（否则文件时间是 1980 年） |

### 5.5 链路带宽要求（总线方案决定能不能用）

文件服务需要的是**批量吞吐**，不是配置式的小报文。估算（协议效率按 ~70%，**估算**）：

| 总线 | 有效吞吐 | 传 300 KB 截图 | 传 46 MiB 手册 | 结论 |
|---|---:|---:|---:|---|
| I²C 400 kHz | ~35 KB/s | ≈ 9 s | ≈ 23 分钟 | ❌ 仅适合控制 |
| I²C 1 MHz | ~85 KB/s | ≈ 3.6 s | ≈ 9 分钟 | ❌ 勉强，不推荐 |
| **SPI 20 MHz** | **~1.7 MB/s** | **≈ 0.18 s** | **≈ 28 s** | ✅ 推荐下限 |
| SPI 50 MHz | ~4 MB/s | ≈ 0.08 s | ≈ 12 s | ✅ 理想 |

**结论**：文件通道建议用 **SPI（Zynq 为主、STM32 为从 + 一根 IRQ 线）**，I²C 只保留给控制。**这与 STM32 设计文档"待审核问题 1"耦合，需要用户在硬件定型时一并拍板；F1 先把 `LinkTransport` 抽象好，总线类型不影响上层。** Zynq 侧使用哪个 PS SPI 控制器/引脚（原 `SPI0` 经 EMIO 已有 AD9361 用途）需另行核对，**不在 F1 里假设**。

### 5.6 STM32 端职责（F1 只交付规格，不改 STM32 工程）

- FatFS（启用 LFN + UTF-8、exFAT）挂 SD（SDMMC 4-bit），卡检测引脚、写保护引脚处理；热插拔时安全卸载。
- 实现 FSRPC 服务端，分页列目录，大文件按块读。
- **STM32 固件工程目前不在仓库**：F1 交付 ① `FSRPC.md` 规格 ② 纯 C 参考编解码 ③ **一致性测试向量** ④ PC 端"假 STM32"（把一个本地文件夹当 SD 卡）。真正的 STM32 实现作为后续独立任务 `F1-STM32`。

### 5.7 保存目标与用户体验

- 设置项"保存位置"：`自动（SD 在线则 SD，否则板载）` / `仅板载` / `仅 SD`（默认自动）。
- 文件列表合并显示，**卷标识明确**（`int:` / `sd:`），卡离线时 `/sd` 显示"未插卡/离线"，不影响板载文件。
- 支持板载 ⇄ SD 复制/移动（流式、分块 CRC、`.tmp` → rename，失败不留半文件）。
- HTTP 下载 `/sd/...`：Zynq **边读边发（chunked）**，不整文件缓存（手册 46 MiB 超过任何缓冲）。

---

## 6. 模块与文件规划

新建顶层目录 `storage/`（与 `dsp/` 同级，C++17 / 纯 C 部分供 STM32 复用）：

```
storage/
├── README.md
├── docs/
│   ├── DESIGN.md                  # 分区表、A/B 方案结论、littlefs 参数、掉电语义、字体与中文
│   └── FSRPC.md                   # STM32↔Zynq 文件服务协议规格
├── third_party/
│   ├── littlefs/                  # vendored，固定 tag + SHA-256
│   └── fonts/                     # CJK 字体 + 许可证文本
├── src/
│   ├── flash_hal.hpp              # FlashHal: id()/size()/read()/program()/erase(4K|64K)/sync()
│   ├── flash_layout.{hpp,cpp}     # flash_size → 分区表 + CRC（纯函数）
│   ├── flash_probe.{hpp,cpp}      # SFDP/JEDEC 解析
│   ├── lfs_glue.{hpp,cpp}         # FlashHal ↔ lfs_config（SYSFS / MEDIAFS 两实例）
│   ├── name_rules.{hpp,cpp}       # sanitize_name / NFC / 非法字符（跨卷公共）
│   ├── vfs.{hpp,cpp}              # 挂载表 + Volume 接口 + 跨卷复制
│   ├── lfs_volume.{hpp,cpp}       # 板载卷
│   ├── remote_volume.{hpp,cpp}    # STM32 SD 卷（FSRPC 客户端）
│   ├── storage_service.{hpp,cpp}  # 命名、seq、配额、tmp→rename、保存位置策略
│   ├── png_writer.{hpp,cpp}       # 流式 PNG 编码
│   ├── pdf_writer.{hpp,cpp}       # PDF 写出，复用 IDAT
│   └── ttf_subset.{hpp,cpp}       # TTF 子集器（供中文 PDF）
├── fsrpc/                         # 纯 C：帧编解码 + CRC32 + 服务端骨架 + 测试向量（STM32 复用）
├── sim/
│   ├── flash_hal_sim.cpp          # 文件模拟 NOR：擦=0xFF、编程只能 1→0、可注入掉电/坏块/延时
│   └── fake_stm32_sd.cpp          # 本地文件夹当 SD 卡，可注入超时/CRC 错/拔卡/BUSY
├── tests/                         # 单测 + 掉电模糊测试 + 32/64 MiB 参数化 + 中文用例
└── tools/
    ├── make_flash_image.py        # --size 32|64：BOOT0+布局表+槽位+字体+空FS → 整片 .bin
    ├── build_font_subset.py       # 生成 FONTS 分区内容（GB2312 一级等）并报体积
    └── check_storage_purity.py    # 仿照 dsp/tools/check_dsp_purity.py
```

平台适配（Phase 5 起）：`zynq/bsp/qspi_flash.c`、CPU1 上的 `storage` 任务、`amp_ipc` 增加"截图请求/完成"消息、`LinkTransport` 的 Zynq 驱动。

---

## 7. 执行阶段与验收

### Phase 0：设计冻结（无代码，无硬件）
1. 通读 §0 文件；核对 UG585 与 XAPP1079，**在 §2.3 方案 A / B 中选定一个**写入 `DESIGN.md`（必须满足 A/B 保留）。
2. **字体实测**：用 `fonttools pyftsubset` 对候选字体子集化到 GB2312 一级 / 全部，记录体积（原始/deflate），**决定 `FONTS` 分区 2 MiB 还是 4 MiB**；确认许可证。
3. 与用户确认：STM32 链路总线（SPI/I²C/谁是主）、SD 卡文件系统（FAT32/exFAT）、SD 默认写权限范围。**这些未定时不得动 FSRPC 的物理层假设。**
- **验收**：`DESIGN.md`、`FSRPC.md` 草案评审通过。

### Phase 1：布局核心 + 模拟 NOR + littlefs（无硬件）
1. `flash_layout`：输入 `flash_size`，输出分区表；**对 32 MiB / 64 MiB 各自断言偏移、64 KiB 对齐、不重叠、启动相关分区全在 16 MiB 内、MultiBoot 偏移 32 KiB 对齐**。
2. `flash_probe`：用 W25Q256 / 512 Mbit 级的**真实 SFDP 样例字节**做单测（来自数据手册，**不得编造**，来源写进注释）。
3. `flash_hal_sim`：严格 NOR 语义（未擦除就编程直接报错）。
4. `lfs_glue` + `lfs_volume`：挂载/自动格式化、保存/列表/删除、配额拒绝、中文文件名读写。
5. **掉电模糊测试**：在每个 program/erase 步骤随机断电（≥ 10,000 次）→ FS 一致、无半文件、`BOOTCTL` 元数据不丢。
- **验收**：32/64 MiB 参数化测试全绿；`-Wall -Wextra -Werror` 零警告；纯度检查通过。

### Phase 2：PNG / PDF（中文）/ 字体 + 重算容量（无硬件）
1. `png_writer`：流式，RGB565→RGB888；用 simulator `--capture` 画面 + 加噪/余晖合成画面测体积分布。
2. `ttf_subset` + `pdf_writer`：单页、多页、中文标题与测量表；用 `qpdf --check` / PyPDF / Chrome / Acrobat 校验，**文字可复制**。
3. PC 上测编码速度，粗估 A9（Phase 5 再实测）。
4. **回填 §1.2、§1.3、§4 的数字**。
- **验收**：PNG 经 Pillow 逐像素一致；中文 PDF 三种阅读器可显示、可复制；§4 表更新。

### Phase 3：VFS + FSRPC + 假 STM32（无硬件）
1. `name_rules`（含测试向量）、`vfs`、`remote_volume`；`fsrpc/` 纯 C 编解码。
2. `fake_stm32_sd`：文件夹当 SD 卡，注入超时、CRC 错、拔卡、BUSY、会话重启、非法路径、超大目录（≥ 10,000 文件，分页）。
3. 跨卷复制：板载 ⇄ SD，失败不留半文件；中文名双向一致。
- **验收**：一致性测试向量通过；故障注入全部走到正确的错误码；`/sd` 离线时 `/int` 不受影响。

### Phase 4：接入模拟器与网口协议（仍无硬件）
1. `simulator`：`platform::readStorage/writeStorage`、`platform::screenshot` 改走 `storage_service`；PC 端用 `freescope-flash.img`（可选 32/64 MiB）+ `fake_stm32_sd` 的文件夹。
2. UI：Save Screenshot / Save PDF + 文件列表（显示 `int:`/`sd:`、中文名）；按 `设计文档/04_UI设计/三端UI修改表.md` 规则登记。
3. CPU1 HTTP / SCPI：`GET /fs/list?path=&cursor=`、`GET /fs/file?path=`、`DELETE`、`PATCH(rename)`；SCPI 用标准 `MMEMory:CATalog?` / `MMEMory:DATA?` / `MMEMory:DELete` / `MMEMory:MOVE` / `HCOPy:IMMediate`，路径带 `int:` / `sd:` 前缀。
- **验收**：模拟器里保存 → 列表可见（含 SD 文件）→ PC 浏览器可下载 → PNG/PDF 可打开；32/64 MiB 切换配额正确。

### Phase 5：Zynq 板上 Flash 驱动（**需要硬件 + 先解除红线**）

**前置条件（全部满足才能开工，否则停下报告）：**
- [ ] 用户书面确认解除 QSPI 写/擦红线，并限定范围（**只许擦写 `0x1000000` 以后区域；禁止触碰前 16 MiB**，直到 Phase 6）。
- [ ] 板子 IO0/IO1 反接已修复（新板）；**或**用户明确同意旧板用 MIO GPIO 软件模拟 SPI（x1、慢，仅限开发验证）。
- [ ] 先**只读**：读 JEDEC ID + SFDP，并整片读出备份（SHA-256 存档），再做擦写。

任务：
1. `zynq/bsp/qspi_flash.c`：PS QSPI I/O 模式 + quad + 4 字节地址指令；**CPU1 独占**；擦写不阻塞 CPU0。
2. `flash_hal_qspi`：与 `flash_hal_sim` 同接口。
3. 实测并**定稿**：4 KiB / 64 KiB 擦除、页编程、300 KiB 截图落盘耗时、读速率；回填 §3.2。
4. 在 `SYSFS` + `MEDIAFS` 上跑 Phase 1 功能测试；掉电测试用可控电源切断（≥ 100 次）。
5. `FONTS` 烧写 + 启动加载到 DDR，PDF/UI 中文板上验证。
6. CPU0→CPU1 截图通道：CPU0 在 DDR 快照 4.67 MB 帧，`amp_ipc` 通知 CPU1 编码 + 落盘；**暂存区地址必须读完 `amp/CMakeLists.txt`、各 `*_linker.ld`、`NET_SERVER_BASELINE_PLAN.md §3.2` 后确认不与 `0x08000000–0x09FFFFFF`（网口）、`0x10000000–0x11FFFFFF`（帧缓冲）、`0x12000000` 起 deep_mem 冲突**，最终地址写进内存映射文档。
- **验收**：实测数据附原始日志 + ELF SHA-256；每次测试后前 16 MiB 的 SHA-256 与备份一致。

### Phase 6：启动镜像、A/B 槽位与 OTA（**需要硬件 + 再次授权**）
1. 按 Phase 0 选定的方案 A/B 实现 `BOOT0` 金 FSBL + 槽位选择 + 失败回退；`make_flash_image.py` 打包 32/64 MiB 整片镜像。
2. OTA：`POST /fw` 写入**非当前槽** → 校验 CRC/SHA → 写 `BOOTCTL` → 重启；新槽连续 N 次启动失败自动回退。
3. 掉电测试：OTA 写入过程中随机断电 ≥ 20 次，必须总能启动到旧槽或新槽。
- **验收**：冷启动 QSPI 启动成功；故意损坏新槽可自动回退；OTA 前后 `SYSFS`/`MEDIAFS`/`FONTS` 数据不变。

### Phase 7：STM32 SD 卡与链路联调（**需要硬件 + STM32 固件，作为 `F1-STM32` 独立任务**）
前置：总线方案确定；STM32 固件工程可用；用户授权。
1. STM32 端实现 FSRPC 服务端 + FatFS(LFN/UTF-8/exFAT) + 卡插拔事件；复用 `storage/fsrpc/` 纯 C 代码与测试向量。
2. Zynq 端 `LinkTransport` 驱动 + `RemoteVolume` 上板。
3. 实测：不同 SPI 频率下 300 KB / 46 MiB 传输耗时（回填 §5.5）；拔卡/插卡/STM32 复位/总线噪声下的恢复；连续 24 h 读写稳定性；中文名与 PC 直接读卡一致。
- **验收**：Zynq UI/Web 同时看到 `int:` 与 `sd:` 文件；下载手册 PDF 全程 CRC 一致；任意故障后 `/int` 不受影响且 `/sd` 可恢复。

### Phase 8：64 MiB 适配验证
1. 模拟器切 64 MiB：配额、布局、`make_flash_image.py --size 64` 全通过（Phase 1–4 已参数化，这里只是回归）。
2. 换 64 MiB 实片：容量探测 → 自动格式化 → 回归 Phase 5/6，**不允许为 64 MiB 修改业务代码**，只允许改探测表/驱动。
- **验收**：回归全绿；§4 的 64 MiB 列用实测数据确认。

---

## 8. 风险清单

| 风险 | 影响 | 对策 |
|---|---|---|
| 当前板 QSPI 硬件反接 | Phase 5 起旧板无法验证 | Phase 0–4 全 PC 可验证；Phase 5 要新板或 GPIO 软件 SPI |
| STM32 总线选成 I²C | SD 文件传输极慢、不可用 | §5.5 带宽表；文件通道要求 SPI；`LinkTransport` 抽象保证上层不变 |
| STM32 工程不在仓库 | Phase 7 无法由 Zynq 侧独立完成 | 先交付规格 + 参考 C 代码 + 测试向量 + 假 STM32 |
| `FONTS` 吃掉 32 MiB 片的媒体区 | 板载只能存 ~26 张截图 | Phase 0 实测决定 2/4 MiB；长期文件放 SD |
| 中文字体许可 | 法律风险 | 只用 OFL 等开源可商用字体，许可证随库保存 |
| 中文 PDF 子集器实现复杂 | 工期 | 先用 `fonttools` 离线验证思路；降级方案 Type3 位图字 |
| 真实截图压缩率差 | 张数低于估算 | Phase 2 实测回填；提供"仅保存波形区"选项 |
| NOR 擦写耗时（最差 2 s/64 KiB） | UI 卡顿 | 全在 CPU1；UI 只显示进度，不等待 |
| 64 MiB 芯片 4 字节寻址 / 双 Die | 驱动不兼容 | 型号确定后核对数据手册；探测表 + SFDP 双校验 |
| BootROM 16 MiB 限制 | 启动分区放错位置 | `flash_layout` 单测强制断言 |
| SD 热插拔 / 劣质卡 / 掉电 | 文件损坏 | STM32 安全卸载；FSRPC 会话 + 块 CRC；`/int` 与 `/sd` 故障隔离 |
| FAT 与 littlefs 命名规则不同 | 跨卷复制失败 | 公共 `name_rules` + 测试向量 |

---

## 9. 修订记录

| 日期 | 版本 | 变更 |
|---|---|---|
| 2026-12-02 | v1 | 首版：32/64 MiB 自动布局、littlefs、截图/PDF 容量估算 |
| 2026-12-02 | v2 | ① A/B 确定保留，新增 `BOOT0` 金 FSBL 并提出方案 A/B，取消"单槽"选项；② 新增只读 `FONTS` 分区与中文支持（文件名/PDF/UI）；③ 新增 STM32 SD 卡扩展、统一 VFS、FSRPC 协议、链路带宽要求；④ 重算容量表（媒体区 32 MiB 芯片由 14→10 MiB，64 MiB 芯片由 46→42 MiB）；⑤ 阶段由 6 个扩为 9 个 |

---

## 10. 给 Gemini 的执行说明（将来开工时）

1. **严格按 Phase 顺序**；Phase 0–4 不得连接硬件、不得运行任何会写 Flash/SD 的脚本。
2. 每个 Phase 完成后更新 `zynq/TASKS.md`（新增 `F1` 行）、`设计文档/09_软件验证/软件验证计划.md`，并同步修改 `设计文档/02_软件接口/软件接口清单.md`（STM32 SD 与文件通道）和 `设计文档/07_STM32固件/STM32固件设计.md`（新增"SD 卡与文件服务"模块），附验收证据。
3. 所有数字（耗时、体积、张数）必须来自实测或明确标注"估算"；**严禁伪造硬件数据**。
4. 遇到 §0 约束冲突、型号/容量不明、STM32 总线未定、需要解除红线时，**停下来问用户**，不要自行推断。
5. 代码完成后按项目惯例交后台代码审查，Blocker/High 清零后结项。
