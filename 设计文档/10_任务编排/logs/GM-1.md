# GM-1 任务日志（F1：Flash 小文件系统基线 + STM32 SD 统一文件视图）

- **分支 / Worktree**：`GM-1/flash-fs-baseline`（`G:\Freescope-wt\GM-1`）
- **当前里程碑**：Phase 0（设计冻结）+ Phase 1（布局/SFDP/NOR 仿真/littlefs/10,000 次掉电测试）+ Phase 3 基础（`name_rules` + 纯 C `fsrpc/` + 32/64 MiB 整片镜像工具）

## 实测证据
1. **Phase 0 字体实测（Noto Sans SC，SIL OFL 1.1，`NotoSansSC-VF.ttf` `wght=400` 实例化）**：
   - GB2312 一级 + ASCII + 工程符号（3,892 码位）：原始 TTF **1,119,532 B (1.068 MiB)**，Deflate(9) **733,914 B (0.700 MiB)**。
   - GB2312 一+二级 + ASCII + 工程符号（6,900 码位）：原始 TTF **2,123,064 B (2.025 MiB)**，Deflate(9) **1,363,064 B (1.300 MiB)**。
   - 结论：`FONTS` 分区定稿为 **2 MiB**（`0x1200000..0x13FFFFF`），32 MiB 芯片 `MEDIAFS` 扩大至 **12 MiB**（64 MiB 芯片 **44 MiB**）。
2. **A/B 启动方案冻结**：选定 **方案 B（金 FSBL 二级加载 + 双 64 KiB 扇区交替 `BOOTCTL` 日志 + 3 次未确认自动回退）**，全部启动关键分区严格位于 `< 16 MiB` 且满足 64 KiB / 32 KiB 对齐。
3. **vendored littlefs**：`v2.9.3`（BSD-3-Clause），`LFS_NO_MALLOC` 全静态缓冲区，SHA-256 已核对。
4. **纯度与编译**：`storage/tools/check_storage_purity.py --strict` = **0 违规（14 源文件，涵盖 `src/` 与 `fsrpc/`）**；主机 MinGW64 与 ARM Cortex-A9 (`arm-none-eabi-gcc/g++ -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard`) `-Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti` 全零警告通过。
5. **Phase 1 + 掉电模糊测试**：
   - 32 MiB (`W25Q256JV EF 40 19`) 与 64 MiB (`W25Q512JV EF 40 20`) 参数化测试全绿；SFDP 使用 Winbond W25Q256JV Rev.G 实测表结构（含动态 BFPT 偏移与 JEDEC 白名单强校验）；
   - 中文 UTF-8 文件名读写/列目录、`CONIN$`/`CONOUT$` 与 C 接口 `fs_is_valid_name`/`fs_sanitize_name`、`*.tmp` 禁写、嵌套子目录零分配 BFS `.tmp` 清理、首启仅空白块 0/1 才格式化守卫、`BootCtlStore` 生产双扇区回滚/提交、`≥10%`（夹紧 `[10%,50%]`）空闲配额拒绝、严苛 NOR `NotErased` 语义全绿；
   - **10,000 次实际触发掉电模糊测试**（`powerCutTriggered()` 强断言：`6,000 SYSFS + 2,000 MEDIAFS + 2,000 BOOTCTL`）= **0 损坏、0 半文件、0 残留 `.tmp`**。
   - 纯 C `fsrpc_proto.c` 通过独立 Python 十六进制线格式向量比对（32,768 + 64 字节上限）。
6. **Milestone 2（Phase 2 PNG/中文 PDF + Phase 3 VFS/RemoteVolume/FakeSTM32SD）**：
   - **流式 PNG (`png_writer`) + TTF 子集器 (`ttf_subset`) + 中文 PDF (`pdf_writer`)**：零动态分配，复用同一 RFC 1950 zlib 流（`/Predictor 11`）。实测 `2160×1080` 常规 PNG `83,383 B (81.4 KiB)`、高噪 PNG `241,786 B (236.1 KiB)`、单页中文 PDF `103,150 B (100.7 KiB, TTF 子集 14,336 B)`、双页中文 PDF `115,021 B (112.3 KiB)`；已通过 Pillow 逐像素一致性及 `pypdf` + `PyMuPDF` 双工具中文可复制/非空白渲染校验，容量表已回填 `storage/docs/DESIGN.md`。
   - **统一 VFS + FSRPC 客户端 (`vfs` / `remote_volume`) + `fake_stm32_sd`**：`/int` 与 `/sd` 统一挂载、`/Freescope` 外只读沙箱、超时/CRC 错/`BUSY(retry_after_ms)` 重试、拔卡离线不影响 `/int`、STM32 复位 `SessionReset` 重握手恢复、跨卷中文文件复制/移动（大小写不敏感自动 `_1` 后缀）与 **10,000 文件分页列目录**全通过。
   - **纯度与 ARM `-Werror`**：`check_storage_purity.py --strict` = **0 违规（24 源文件）**；全部新增 `storage/src/*.cpp` 通过 ARM Cortex-A9 `-Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti`。
   - 待独立只读交叉审核通过后合入 `main`；Phase 4（模拟器/HTTP/SCPI/UI 接入）留待波次 2 持 `CORE.lock` 执行。
