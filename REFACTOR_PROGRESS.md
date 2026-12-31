# Xvisor 中文注释与 MISRA-2012 重构进度

> 本文件是跨会话交接文件。每次会话结束前更新“已完成 / 待处理 / 发现的问题”，
> 下一次会话直接从“下一批任务”继续。

- 最后更新：2026-10-24
- 仓库：`xvisor_refactor`（Xvisor 0.3.2 重构分支）
- 处理原则：**全仓库分批推进；每批编译验证；MISRA 采用基线扫描 + 不改变架构的安全修复**
- 重要：工作区存在大量未提交的既有修改（RISC-V/RK3399 重构），
  **禁止执行 `git checkout`、`git reset`、`git stash`、`git clean` 等会丢弃工作区改动的命令**。
  arch/riscv 处理前快照：`/tmp/xvisor_riscv_before`（临时目录，重启后失效）。

---

## 1. 总体目标

1. 为工作区所有 C/H/S 源文件添加**中文 Doxygen 注释**：
   - 文件头：`@file`、`@brief`（中文）、必要时 `@details`，保留原始版权头。
   - 函数（含 static）：`@brief` + `@param` + `@return`，无参数/无返回值时只写 `@brief`。
   - 结构体/联合体/枚举：`@brief`，成员含义不直观时加 `/**< 中文说明 */`。
   - 宏：公开宏使用 `/** @brief ... */` 或 `/**< ... */`；寄存器位定义密集的头文件
     （如 `riscv_encoding.h`）使用 `/** @name ... @{ */ ... /** @} */` 分组。
   - 汇编（.S）：使用 `/* */` 块注释 + `@brief`，标注关键寄存器约定。
2. 按 MISRA-C:2012 尽可能重构，采用“**基线扫描 + 安全修复 + 偏离记录**”策略。
3. 每个批次完成后编译验证，不破坏现有功能。

---

## 2. 当前进度

### 2.1 批次状态

| 批次 | 范围 | 状态 |
| --- | --- | --- |
| **arch/riscv** | `arch/riscv/**`（68 个 C/H/S 源文件 + 链接脚本/构建配置） | **已完成（2026-10-21）** |
| **core** | `core/**`（71 个 .c + 87 个 .h，约 4.9 万行 C） | **已完成（2026-10-23）** |
| arch（其余） | `arch/arm`、`arch/x86`、`arch/common`（251 个 .c/.h/.S） | **已完成（2026-10-24）** |
| emulators | `emulators/**`（68 个 .c/.h） | **已完成（2026-10-24）**，详见 §2.7 |
| drivers | `drivers/**`（674 个 .c/.h，按子系统拆分） | **已完成（2026-10-28）**：4863/4863，`files_with_gaps=0`；明细见 §2.10、§2.10.1 |
| libs | `libs/**`（289 个；项目自有代码优先，第三方导入代码最后评估） | **已完成（2026-10-28）**：1743/1743；明细见 §2.11.1 |
| commands/daemons | 45 个 `.c`（commands 43 + daemons 2） | **已完成（2026-10-24）**，详见 §2.8 |
| tests/tools | 146 个 .c/.h/.S（tests 116 + tools 30） | **已完成（2026-10-25）**，详见 §2.9；仅 2 个 flex/gperf 生成文件按约定排除 |
| 根目录 `test.c` | 1 个 | **确认无需处理**：`wc -l` = 0，空文件且未被 git 跟踪（`git ls-files` 不匹配） |

`arch/**`（含 `arch/riscv`）、`core/**`、`emulators/**`、`drivers/**`、`libs/**`、
`commands/**`、`daemons/**`、`tests/**` 与 `tools/**` 的中文注释**已全部完成**
（全仓 11890/11927 = 99.7%，唯一缺口是 flex 生成的 `tools/openconf/lex.zconf.c`）。

上表是**中文注释**批次。另有独立的"**格式化 + MISRA 安全修复**"轨道（见 §2.5），
2026-10-23 状态如下：

| 范围 | 格式化 + 15.6/16.4/17.3 |
| --- | --- |
| `arch/{arm,x86,common,riscv}`、`emulators`、`drivers`、`libs`、`commands`、`daemons`、`tests`、`tools` | **已完成**（1519 个 `.c/.h`，编译 4 个架构通过） |
| `core/**` | **未做**（本批为避免与并行会话冲突而跳过；现已静止，可直接补做同一流程） |

### 2.2 arch/riscv 完成明细

- **注释**：`arch/riscv/cpu/generic/` 下全部 68 个 `.c/.h/.S` 文件已补齐中文 Doxygen
  注释；`linker.ld`、`objects.mk` 及 3 个 `openconf.cfg` 的注释也已中文化。
- **正确性核验**：所有文件去除注释后与 `/tmp/xvisor_riscv_before` 逐行比对，
  56 个文件代码完全一致；26 个文件仅含下表所列 MISRA 安全修复。
- **编译验证**：`./build.sh riscv-64` 全量编译成功，产物 `build/vmm.bin`
  （日志 `/tmp/build_riscv_batch.log`；仅有改造前既有的告警，无新增错误）。
- **MISRA 复扫**：2249 → **2060**（净减 189 条），详见 4.3。
- **Doxygen 检查**：arch/riscv 单独运行 Doxygen 无 `@param` 名称错误；
  `cpu_mmu_initial_pgtbl.c` 的 `@file` 名称已修正。`.S` 文件因 Doxygen 不真正解析
  汇编宏，`cpu_entry.S` 会产生少量 “no matching file member” 告警（已知限制）。

### 2.3 arch/riscv 非注释代码改动清单（全部为批准的安全修复）

| 文件 | MISRA 修复 |
| --- | --- |
| `cpu_vcpu_sbi_base.c` | 12.1 位运算括号 |
| `include/cpu_hwcap.h` | 20.7 宏参数括号；修正 `@param` 命令 |
| `include/arch_cpu_irq.h` | 14.4 中断标志布尔化 |
| `include/cpu_smp_ops.h` | 7.2 `0xffffffffU` |
| `cpu_vcpu_fp.c` | 15.7 补空 `else`；12.1 乘法/下标括号 |
| `cpu_sbi_ipi.c` | 14.4 |
| `cpu_vcpu_sbi_hsm.c` | 14.4（2 处） |
| `cpu_vcpu_sbi_legacy.c` | 14.4 / 7.2 / 15.7 |
| `cpu_locks.c` | 17.3 `while(1)`→`for(;;)`；14.4 |
| `cpu_stack_trace.c` | 17.3；14.4（2 处） |
| `cpu_vcpu_sbi.c` | 14.4（7 处）；12.1；15.7 |
| `cpu_smp_ops_sbi.c` | 14.4（3 处） |
| `cpu_exception.c` | 14.4（11 处） |
| `cpu_smp_ops.c` | 14.4（16 处）；12.1 |
| `cpu_vcpu_timer.c` | 14.4（3 处） |
| `cpu_vcpu_nested.c` | 14.4（约 40 处）；12.1（14 处）；13.4（3 处）；15.7（6 处） |
| `cpu_mmu.c` | 12.3 声明拆分（2 处）；14.4（约 14 处） |
| `cpu_mmu_initial_pgtbl.c` | 12.3（2 处）；14.4（4 处）；17.3→`for(;;){}`（6 处） |
| `cpu_init.c` | 12.3（3 组）；14.4（6 处）；12.1（4 处）；20.7（3 处） |
| `cpu_vcpu_trap.c` | 14.4（约 55 处）；7.2 `0U`；12.1（13 处）；13.4（5 处）；15.7 |
| `cpu_vcpu_helper.c` | 14.4（24 处）；7.2；12.1（2 处）；13.4 |
| `cpu_sbi.c` | 14.4（约 20 处）；13.4 链式赋值拆分；12.1 |
| `cpu_vcpu_sbi_replace.c` | 14.4（5 处） |
| `cpu_vcpu_sbi_nacl.c` | 14.4 / 12.1 |
| `cpu_vcpu_rvv.c` | 15.6/15.7 补花括号；14.4 |
| `include/arch_io.h` | 14.4；7.2 掩码 `U` 后缀；20.7 `__io` |

其余文件（如 `cpu_atomic.c`、`cpu_elf.c`、`cpu_vcpu_irq.c`、`cpu_vcpu_sbi_xvisor.c`、
`riscv_encoding.h`、`cpu_tlb.S`、`cpu_vcpu_switch*.S` 等）**仅注释，无代码改动**。

### 2.4 core 完成明细（2026-10-23）

- **注释**：`core/**` 全部 71 个 `.c` 与 87 个 `.h` 均具备中文 Doxygen：
  文件头 `@file`/`@brief`、函数 `@brief`+逐参 `@param`+非 void `@return`、
  结构体/枚举/宏成员中文说明；本会话重点补齐此前缺失的 `@param`/`@return`
  共约 60 处（详见下方清单），并修正若干与实现不符的 `@return`/`@brief`。
- **本批为纯注释批次**：未做任何 MISRA 代码修复。
- **正确性核验**：`python3 /tmp/verify_core_comments.py` 对全部 158 个文件逐 token
  比对 `/tmp/xvisor_core_before` 快照，结论 **`OK: only comments changed`**
  （含 `#include` 顺序、声明顺序、花括号、缩进均未改动）。
- **编译验证**：`./build.sh riscv-64` 全量成功，产物 `build/vmm.bin`（993984 字节），
  日志 `/tmp/build_core_batch.log`；0 error，23 条 warning 全部为改造前既有告警。
- **Doxygen 覆盖**：158/158 文件均有 `@file` 与 `@brief`。
- **XML 复扫**：函数级缺项 137 → 剩 35，且**全部为不可操作项**：
  - `missing-return` 命中函数实为 `void`（审计脚本误报，按约定 void 不写 `@return`）；
  - `unknown-param` 命中源于**声明与定义的形参名不一致**（属既有代码问题，见 §6），
    各自文件的注释已与本文件签名逐字对齐，改注释无法同时匹配两侧。

补齐清单（按文件，均为补 `@param`，括注内另补/修正 `@return`）：
`vmm_device_emulate.c`(7)、`vmm_guest_address_space.c`(6)、`vmm_resource.c`(3)、
`vmm_device_resource.c`(4)、`vmm_device_tree.c`(4)、`vmm_host_irq.c`(4，其中 3 个补 `@return`)、
`vmm_host_irq_domain.c`(2)、`vmm_iommu.c`(1 `@return`)、`vmm_manager.c`(4)、
`vmm_scheduler.c`(3，2 个 `@return`)、`vmm_virtio.c`(3)、`vmm_virtual_disk.c`(1)、
`vmm_virtual_display.c`(3)、`vmm_virtual_input.c`(2)、`vmm_vserial.c`(2)、
`vmm_vspi.c`(2)、`vmm_block_request_queue.c`(3)。

---

### 2.5 全仓库格式化 + 可证明安全的 MISRA 修复（2026-10-23，非 core 范围）

**范围**：除 `core/**` 以外的全部 `.c/.h`（1519 个文件）。
`core/**` 本批**未处理**：处理期间检测到另一会话正在每秒级写入 `core/include/`，
按决定跳过，避免互相覆盖。core 的格式化与安全修复需在确认工作区静止后单独重做。
（复核：截至 2026-10-23，`core/**` 最近一次修改已是约 11 小时前，工作区已静止，
可以直接补做本批同一套流程。）

**快照**：`/tmp/xvisor_src_before_misra_20261022.tar.gz`（全源码）、
解包副本 `/tmp/xvisor_before_fmt/`、工作区 diff `/tmp/xvisor_worktree_before_misra.patch`。

| 项目 | 结果 |
| --- | --- |
| clang-format 全量 | 219 个文件变更，约 3746 行差异 |
| 15.6 控制语句必须带花括号 | `InsertBraces` 自动补 38 对；另手工脚本补 **130** 对空语句体（`cond) ;` → `cond) { }`），涉及 58 个文件 |
| 16.4 switch 必须有 default | 145 个文件补 **223** 处 `default: break;` |
| 17.3 `while (1)` | **97** 处改为 `for (;;)`（自动跳过 `do { } while (1);`） |
| 编译验证 | `riscv-64`(993984B)、`x86_64`(2740224B)、`generic-v8`(1952032B) 通过；`generic-v7` 因缺 `arm-linux-gnueabihf-gcc` 无法验证（环境限制）；`rk3399` **未通过**，阻塞在用户进行中的 ARM64 PCI 重构，非本批引入（详见下条注） |

**MISRA 量化对比**（同一批 140 个被改 `.c`，扫描两侧树；命令见 §5.3）：

| 规则 | 改造前 | 改造后 | 变化 |
| --- | ---: | ---: | ---: |
| 16.4 switch 缺 default | 165 | **2** | -163 |
| 15.6 控制语句体须为复合语句 | 324 | **280** | -44 |
| 17.3（cppcheck 该编号下的空循环条件） | 196 | 189 | -7 |
| 14.4 / 12.1 / 15.7 / 2.7 / 15.1 | 1466 / 370 / 116 / 315 / 589 | 完全相同 | 0 |
| 合计 | 17109 | 17082 | -27 |

> 15.6 手工补了 130 处但计数只降 44：其余空语句体位于 `#if 0` 关闭的代码块中，
> cppcheck 不统计，clang-format 也不处理这些区域。
> 剩余 280 处 15.6 集中在 `drivers/gpu/ipu-v3/ipu_device.c`(143)、
> `drivers/net/ethernet/freescale/fec_main.c`(73) 等以 `#if 0` 大段保留的死代码里，
> 全仓非 core 估算约 809 处未加花括号语句，**绝大多数在预处理关闭块内**，
> 需决定是否连死代码一起整理。
> 剩余 2 处 16.4（`drivers/input/mouse/elantech.c:877`、`emulators/pic/lapic.c:550`）
> 是修复脚本按"switch 体内含 `#` 或 `\` 行则跳过"的安全护栏主动放过的
> ——两处 switch 体内都有 `#if 0 / #else / #endif`，插入位置无法静态确定。

> **rk3399 未通过的原因（2026-10-25 复核）**：该目标会编译 `drivers/pci/**`，
> 而工作区里 ARM64 PCI 支持（ECAM、arm64-pci-host-generic、pcie-designware）
> 是尚未提交的进行中代码。当前首先卡在两处**既有缺陷**：
> `drivers/include/asm/cache.h:6` 的 `L1_CACHE_BYTES` 依赖 `ARCH_L1_CACHE_BYTES`，
> 但 arm32ve/arm64/riscv 的 `arch_cache.h` 只定义 `ARCH_CACHE_LINE_SIZE`（仅 x86 有前者）；
> `drivers/pci/pci.c:4841` 使用 `PAGE_SIZE` 却未包含 `<linux/pfn.h>`。
> 二者与格式化/编译器版本无关，属该重构自身范围，待其完成后单独复验。
> 另：`generic-v8`/`raspi4` 在 gcc-14 下曾暴露 3 处隐式声明不兼容，已修（见 §8 2026-10-25 交接），
> 说明"换编译器必须重跑构建基线"。

**改动安全性验证方法**（后续批次可复用）：
每个被脚本修改的文件都做**行级 + token 级**双重校验——新增行只能是
`default:` / `break;`，改动行只能是 `while (1)` → `for (;;)`，token 计数差只允许
`{while,1} → {for,;,;}` 与 `{default,:,break,;}`；任一不符即整文件回退。
本次校验拦下 7 个异常文件并回退，据此发现真正的 bug：**同一文件内的多个插入点
必须按位置降序应用**，否则前面的插入会使后面的偏移失效（曾把 `default:`
插进 `SLIP_RECV_NORMAL` 标识符中间）。修复后重跑，145 个文件 0 拒绝。

最终复核：对本批全部 188 个被改文件（145 + 空语句体 58，有重叠）逐个与快照做
**单遍词法 token 差异**比对（`/tmp/verify_tokens2.py`，只允许
`{while,1,;,}` 删除、`{for,default,:,break,{,},(,)}` 新增），结果
`checked=188 clean=187 suspicious=1`，唯一可疑项是
`drivers/pinctrl/pinctrl-rockchip.c`——差异全是宏续行 `\` 的减少，
即 clang-format 把 `#define` 内被过度填充的续行合并了，合并后每行仍以 `\` 结尾，
语义不变（该文件参与 rk3999 构建且编译通过）。
**注意 token 化必须单遍扫描**：先 `re.sub` 掉字符串再处理字符常量会把
`'"'` 这类写法误判成字符串起点，从而吞掉后面的真实代码，使校验漏报
（本批就靠这一点识别出一个被误拒的改动）。

**工具与配置的三处修正**：

1. `.clang-format` 增加 `SortIncludes: Never`。默认开启的 include 排序会重排
   裸机代码中隐含依赖顺序的头文件；已受影响的 10 个文件（`drivers/include/linux/printk.h`、
   `drivers/include/linux/pci-ecam.h`、`drivers/pci/*`、`drivers/pinctrl/pinctrl-utils.c`、
   `arch/riscv/cpu/generic/*`）已按原顺序逐项还原。
2. `format_all.sh` 重写：加排除列表与失败回退。
   - `tests/arm*/common/basic/arm_asm_macro.h` 是纯 ARM 汇编宏，clang-format 会把它
     当 C 解析并**破坏语法**（且报 `Unsuitable`/误判 Objective-C），必须排除，
     两个文件已从快照原样恢复。
   - `tools/openconf/lex.zconf.c`、`zconf.hash.c` 由 flex/bison 生成，构建时自动重生成，
     已从快照恢复并排除。
   - 少数头文件（如 `core/include/vmm_cpumask.h`）会被误判为 Objective-C，
     脚本改用 `-assume-filename=x.c` 从标准输入重试。
3. astyle 不再默认执行（`--break-blocks`/`--break-after-logical` 与 clang-format 规则冲突），
   需要时 `./format_all.sh --astyle`。

**本批遗留**：`core/**` 的格式化 + 15.6/16.4/17.3；以及 14.4、10.x、11.x、12.1、20.7
仍需逐文件审查（见 §4.2 偏离清单），未做批量自动化。

---

### 2.6 arch 其余批次（arm / x86 / common）完成明细（2026-10-24）

- **范围**：`arch/common`(10) + `arch/arm`(137) + `arch/x86`(104) = **251 个**
  `.c/.h/.S` 源文件（`arch/riscv` 已在 §2.2 单独完成，不在本批）。
- **注释**：全部 251 个文件具备中文 Doxygen（`@file` 覆盖率 251/251，逐文件 `grep @file` 校验为 0 缺项）；
  函数按 §3.2 补齐 `@brief` + 逐参 `@param` + 非 void `@return`；
  结构体/枚举/宏成员按 §3.3 补 `/**< 中文说明 */`；
  密集常量宏（如 x86 `cpu_msr.h` 381 个 MSR、`processor_flags.h` 55 个 CPUID 位、
  `multiboot.h`）用 `/** @name ... @{ */ ... /** @} */` 分组。
- **本批为纯注释批次**：未做任何 MISRA 代码修复，未运行 astyle/clang-format。
- **拆分方式**：70 个 bundle（01–04 common、05–39 arm、40–70 x86），
  每 bundle ≤28 个缺项，交并行 agent，agent 自查 `verify_arch_comments.py <file>`。
- **正确性核验**：`python3 /tmp/verify_arch_comments.py` 对 251 个文件与
  `/tmp/xvisor_arch_before` 快照逐 token 比对 → **`OK: only comments changed in all 251 arch files`**；
  `python3 /tmp/verify_core_comments.py` 仍为 `OK`（core 未被本批波及）。
  过程中 agent 自查发现并回滚了 1 次误删 `#define HAVE_GENERIC_TIMER_REGS_SAVE`。
- **编译验证**：`./build.sh riscv-64` 全量成功，`build/vmm.bin` = 993984 字节（与 core 批次产物同尺寸），
  0 error，warning 数量与改造前基线一致。
- **XML 复扫**（`/tmp/Doxyfile_arch_xml` + `/tmp/audit_arch_xml.py`）：
  函数级缺项 **1735 条 → 51 条**，且全部为不可操作项：
  - 宏伪函数（`GENERIC_BOARD_DECLARE`、`SMP_OPS_DECLARE`、`VMM_CLOCKSOURCE/CLOCKCHIP_INIT_DECLARE`、
    `LIST_HEAD`、`DEFINE_MUTEX`、`DEFINE_SPINLOCK`、`__aligned`、`__attribute__`）被 Doxygen 当作函数解析；
  - `.S` 里的指令助记符（`movq`、`movl`、`__pgti`、`HMAIR0`、`MAIR`、`$`）被当作函数名，
    `EXTENSION_MAPPING = S=C` 无法避免；
  - `missing-return` 残余命中全部是 `void` 函数。审计脚本已修正：Doxygen 会把
    `__lock`/`__always_inline`/`__unused` 之类属性宏吞进 `<type>`（如 `void __lock`、
    `static __unused void`），因此必须按 token 判空返回，不能字符串等值比较。
  - `unknown-param`/`missing-param` 的实质原因是**代码侧问题**（见 §6 第 16、17 条），
    注释已与本文件签名逐字对齐，改注释无法同时匹配两侧。

### 2.7 emulators 批次完成明细（2026-10-24）

- **范围**：`emulators/**` 全部 **68 个** `.c/.h` 源文件（timer / pic / apic / rtc / pci /
  display / input / net / block / serial / virtio / rpmsg / cache / misc / vul 等子目录）。
- **注释覆盖**：
  - 文件头 `@file`：68/68（本批新增 5 个头文件的 `@file`，另修正 2 个 `@file` 与实际文件名不符，
    见下"警告清零"）。
  - 函数文档：`/tmp/doc_coverage.py` 统计
    **`TOTAL functions=960 documented=960 (100.0%) files_with_gaps=0`**。
  - 14 个头文件全部具备结构体/枚举成员 `/**< … */` 与密集宏的 `/** @name … @{ … @} */` 分组；
    单文件成员文档数从 0 提升到 4–345（`lapic.h` 33 个宏 + `struct apic_state` 24 个成员、
    `mc146818rtc_regs.h` 45 个宏分 7 组、`pci_ids.h` 107 个 class + 238 个 vendor ID）。
- **本批为纯注释批次**：未做 MISRA 代码修复，未运行 astyle / clang-format。
- **正确性核验**：`python3 /tmp/verify_emulators_comments.py` 与
  `/tmp/xvisor_emulators_before` 快照逐 token 比对 →
  **`OK: only comments changed in all 68 emulators files`**；
  `verify_core_comments.py` / `verify_arch_comments.py` 仍为 `OK`。
  注意快照目录直接把 `emulators/` 内容铺在根上（`include/emu/i8259.h`，不是 `emulators/include/...`），
  写脚本时 `REL` 需要相应折算。
- **编译验证**：`./build.sh riscv-64` 全量成功，`build/vmm.bin` = **993984 字节**
  （与 core / arch 批次产物同尺寸），0 error，warning 数量与改造前基线一致。
- **Doxygen 警告清零**：`emulators` 的 doxygen stderr 告警 **147 条 → 0 条**。
  逐条修复的告警类型（后续批次可直接套用）：
  1. **同一函数在头文件声明与 `.c` 定义各写一份 `@param`** →
     `argument 'X' ... has multiple @param documentation sections`。
     解法见 §3.2 的风格偏差说明。
  2. `@lock` 被解析为未知命令 → 改写为 `` `lock` ``（`a9mpcore.c`、`arm11mpcore.c`、
        `simple_frame_buffer.c`）。
  3. 正文里的 `#if 0` 被解析为对成员 `if` 的显式链接 → 用反引号包成 `` `#if 0` ``
        （`virtio_block.c`、`smc91c111.c`、`i440fx.c`）。
  4. 正文里的 `<foo>` 被当作 HTML 标签 → 去掉尖括号或反引号包裹（`pci_ids.h`）。
  5. `@file` 名与文件名不符 → `l2x0.c`（原写 `arm_l2x0.c`）、`arm_mptimer.c`（原写 `arm_timer.c`）。
  6. `@{`/`@}` 分组跨越 `#ifdef/#else` → `lan9118.c` 的调试宏改用普通 `/* */` 注释。
- **XML 复扫**（`/tmp/Doxyfile_emulators_xml` + `/tmp/audit_generic_xml.py`）：
  `FILES WITH GAPS: 55  GAP LINES: 67`，且全部属不可操作/有意为之：
  - 56 条 `undocumented` = 宏伪函数被 Doxygen 当函数解析
    （`VMM_DECLARE_MODULE`、`VMM_DECLARE_EMULATOR_SIMPLE`、`glue` 等）；
  - 7 条 `missing-param` = 头文件声明**有意**只保留 `@brief`（见上第 1 类告警）；
  - 其余 `unknown-param`/`missing-param` 源于 `.h` 与 `.c` 形参名不一致（见 §6 第 20 条）。
- **工具与教训**：
  - 一次批量去重脚本出过事故：跳过 `@param` 时置位的 flag 未在闭合行前清除，把 ` */` 一起删掉，
    导致注释未闭合、吞掉后续声明，8 个头文件报 `CODE CHANGED`（声明并未丢失，只是被吞进注释里）。
    修复思路：按行做"opener `/**` 之后直到非 `*` 代码行仍无 ` */`"的确定性扫描，再逐点补 ` */`。
    **后续批次如要写批处理脚本改注释，必须先在 1 个文件上验证 + 立刻跑 token 校验。**
  - 相邻 `/** */` 块检测（`/tmp/find_stacked_docs.py`）噪音极大（`/** @} */` 与 `/** @name`
    必然相邻，214 个假阳性）；可用条件是**两块都含 `@brief`**，本批据此去掉 8 处真重复。
  - 本批**后台 agent 全部因 `Queuing failed. Try again later or enter /model to switch models`
    被硬失败**（emu-r3-tailA / emu-r3-headers 及在飞的 emu-b05/07/08/10/24、r2-01…05b），
    剩余编辑改在主 agent 串行完成。下次开工先确认 agent 可用性，不可用则直接主 agent 做。

### 2.8 commands + daemons 批次完成明细（2026-10-24，明细补记于 2026-10-25）

- **范围**：`commands/**` 全部 **43 个** `.c`（无 `.h`）与 `daemons/**` 全部
  **2 个** `.c`（`management_terminal.c`、`telnetd.c`），合计 **45 文件 / 20210 行**。
- **注释覆盖**：
  - `commands` 函数文档 **450/450 = 100.0%**，`files_with_gaps=0`；
  - `daemons` 函数文档 **16/16 = 100.0%**；
  - 45 个文件全部具备 `@file`（且 `@file` 名与文件名一致）。
- **本批为纯注释批次**：`python3 /tmp/verify_commands_comments.py` →
  `OK: only comments changed in all 43 commands files`；
  `python3 /tmp/verify_daemons_comments.py` → `OK`（2 文件）。
- **收尾（2026-10-25 复查逐文件隔离门禁，7 条告警 → 0）**：
  - `commands/cmd_device_tree.c` 的 `cmd_device_tree_print_node()` 上方留有
    **两个相邻且都含 `@brief` 的文档块**（后台 agent 重复提交），Doxygen 报
    4 条 `argument 'X' ... has multiple @param documentation sections`
    → 删掉信息较少的前一块，保留带 `@note`（引用计数说明）的后一块；
  - `commands/cmd_vserial.c` 的 `@details` 里写了 `` `[<行>;<列>]R` `` 与
    `` `[<name>] ` ``，3 条 `Unsupported xml/html tag <>`
    → 改为散文"左方括号、行号、分号、列号、R"与"左方括号、串口名、右方括号、空格"。
  - 复扫：`for f in $(find commands daemons -name '*.c'); do /tmp/doxy_one.sh $f; done`
    → **0 条告警**。
- **说明**：本批当时未逐条记录子项明细（后台 agent 与主 agent 混合推进），
  以上数据由 2026-10-25 的复盘命令重新采集，可直接复现。

### 2.9 tests + tools 批次完成明细（2026-10-25）

- **范围**：`tests/**` 与 `tools/**` 全部 **146 个** `.c/.h/.S` 源文件
  （tests 116：common 57、arm32 27、arm64 16、riscv 15、x86 1；
  tools 30：openconf 25、cpatch 3、bbflash 1、kallsyms 1；`tools/scripts` 无 C 源）。
- **注释覆盖**：
  - 函数文档：tests **581/581 = 100.0%**（`files_with_gaps=0`）；
    tools **320/363 = 88.2%**，缺口 43 个**全部**在 flex/gperf 生成文件里
    （`openconf/lex.zconf.c` 41、`openconf/zconf.hash.c` 2），属刻意排除项，
    与 `zconf.y`/`zconf.l`/`kconf_id.gperf` 的生成源保持一致。
  - 文件头 `@file`：**144/146**，仅上述两个生成文件缺，已在 §7 记为不做。
  - `@file` 名与实际文件名不符修正 2 处：`tests/arm32/common/basic/arm_asm_macro.h`
    与 `tests/arm64/.../arm_asm_macro.h` 原写 `arm_asm_macros.h`；
    `tests/common/basic/serial/imx.h` 原写 `@file imx.c`。
- **子项重点**：
  - `tests/common/basic/dhry*.{c,h}`（Dhrystone 2.1，5 个文件）：`dhry.h` 的
    `Rec_1_Type`/`Rec_2_Type`/`Ptr_comp` 与 `Ident_1..5`、`CAP(ital)`/`Enum` 等宏
    成员全部补齐 `/**< */`；`dhry_1.c`/`dhry_2.c`/`dhry_port.c` 的
    `Proc_1..8`/`Func_1..3`/`dhry_main` 依实现逐参数核对。
    官方 Dhrystone 的英文原注保留在 `@details` 里作对照。缺陷登记见 §6 第 26 条。
  - `tests/common/basic/libfdt/`：**`libfdt.h` 40 个内核风格文档块
    （`* fdt_xxx - desc` + `* @name: ...` + `* returns:`）批量转本仓风格**
    （脚本 `/tmp/libfdt_h_docs.py`，备份 `/tmp/libfdt_h.bak`，1207→1246 行，
    brief 39 / 参数行 120 / return 35），这是本批告警量的大头（74→0）。
    `fdt_ro.c`/`fdt_rw.c`/`fdt_wip.c`/`fdt_sw.c`/`fdt_libc.c`/`fdt_strerror.c`/
    `fdt_empty_tree.c`/`fdt_addresses.c`/`fdt_overlay.c`/`fdt_check.c`/
    `libfdt_env.h` 同步补齐。
  - `tests/common/basic/serial/`、`timer/`、`stdin/`、`string/`、`delay/`、
    `argv/`、`dialog.h`、`basic_main.c`、`basic_stdio.c`：完成，
    `basic_isprintable`/`basic_getc` 的注释与实现对齐（见下"正确性核验"）。
  - `tests/{arm32,arm64,riscv}/**/basic/arch_*.c|S` 与三块板子的 `arch_board.c`：
    完成；arm32 的 `arch_mmu_v5.c`/`_v6.c`/`_v7.c` 页表状态段改用
    `@cond`/`@endcond` 隐去（原因见 §7.1 最后一条）。
  - `tools/openconf/`（conf 家族 25 文件）：`conf.c`、`menu.c`、`gconf.c`、
    `mconf.c`、`qconf.h`、`gettext.c`、`symbol.c`、`expr.c`、`util.c`、
    `lkc.h`、`lkc_proto.h`、`zconf.tab.c` 等全部补齐；`qconf.h` 本批新增
    文件头（Qt 前端 8 个类的职责 + 无包含保护的 `@note`）。
  - `tools/cpatch/`（`cpatch32.c`、`libelf32.c`、`libelf32.h`）、
    `tools/kallsyms/kallsyms.c`、`tools/bbflash/bb_nandflash_ecc.c`：完成；
    `cpatch32.c` 的用法说明改成不含尖括号/引号行内代码的散文；
    `libelf32.h` 的 `typedef uint16_t uint16_t;` 自别名登记为缺陷。
- **本批为纯注释批次**：未做 MISRA 代码修复，未运行 astyle / clang-format。
- **正确性核验**：
  - `python3 /tmp/verify_tests_comments.py` → `OK: only comments changed in all 116 tests files`；
    `python3 /tmp/verify_tools_comments.py` → `OK: only comments changed in all 30 tools files`。
  - 全仓其余模块（core / arch / emulators / commands / daemons / drivers / libs）
    复跑仍为 `OK`。
  - 语义修正抽样：`basic_isprintable` 的可打印集合按实现写清（32..126 加
    换页/回车/换行/制表四个控制字符）；`basic_getc` 的 `@return` 补上 riscv virt64
    板回显并把回车转成换行的行为；`gettext.c` 的 `escape()` 依"起始双引号 →
    每个换行写 5 字节 → 以换行结尾时回收 3 字节"的真实流程重写 `@details`。
- **编译验证**：`./build.sh riscv-64` 全量成功，`rc=0`、0 error、
  `build/vmm.bin` = **993984 字节**（与 core / arch / emulators / commands 批次同尺寸）；
  源码树内无 `*.ctu-info` / `*.dump`，无 doxygen 产物目录。
- **Doxygen 告警清零（逐文件隔离门禁）**：
  `/tmp/gate_pairs.sh` 对 146 个文件各跑一次 `/tmp/doxy_one.sh`（当前树）与
  `/tmp/doxy_one_base.sh`（`/tmp/gate_before` = 快照基线，仅符号链接）并比对：
  **before=137 → after=43，7 个文件的计数下降，0 个文件上升**。
  清零清单（before→after）：`libfdt.h` 74→0、`fdt_support.c` 14→0、
  `bb_nandflash_ecc.c` 2→0、`arm_asm_macro.h`（arm32/arm64）各 1→0、
  `imx.h` 1→0、`uart8250.c` 1→0。
  残余 43 条**与基线逐条同数量同内容**，属既有限制而非本批引入：
  - `tests/riscv/common/basic/arch_entry.S` 40 条：
    `documented symbol '<一整段汇编指令文本>' was not declared or defined`
    —— `EXTENSION_MAPPING = S=C` 下 Doxygen 把整段指令串当一个符号名；
  - `tools/openconf/lex.zconf.c` 3 条：flex 生成的 `zconf_scan_bytes` 形参名
    （`yybytes`/`_yybytes_len`）与内核 upstream 文档里的 `bytes`/`len` 不符，
    属生成代码，不手改。
- **顺带清理的跨批次隐患**（仍是注释文本修正）：全仓 17 个文件（含 commands、tools
  已完成批次）出现过的 `` `'\0'` `` / `` `'\n'` `` / `` `'\r'` `` / `` `'\t'` `` /
  `` `'\e'` `` / `` `'"'` `` / `` `'\\'` `` 行内代码，统一改成
  「NUL 终止符 / 换行符 / 回车符 / 制表符 / ESC / 双引号 / 反斜杠」中文表述，
  并逐条修顺被替换破坏的措辞；`/tmp/fix_multiline_spans.py`（+ 第二遍全量脚本）
  拆掉 12 个文件里的跨行反引号。原因见 §7.1。

---

### 2.10 drivers 第一批（clk + pci）完成明细（2026-10-26）

- **范围**：`drivers/clk/**`（13 个 .c + 子目录 bcm2835/imx/mvebu/rockchip/sunxi/versatile）
  与 `drivers/pci/**`（19 个 .c：`access.c`、`bus.c`、`ecam.c`、`host-bridge.c`、
  `irq.c`、`pci.c`、`pci-driver.c`、`pci_iomap.c`、`probe.c`、`quirks.c`、
  `remove.c`、`rom.c`、`search.c`、`setup-bus.c`、`setup-res.c` 与 `host/` 子目录）。
- **注释覆盖**（`/tmp/doc_coverage.py`）：
  - `drivers/clk`：**602/602 = 100.0%**，`files_with_gaps=0`；
  - `drivers/pci`：**645/645 = 100.0%**，`files_with_gaps=0`；
    其中 `pci.c` 单独 195/195、`quirks.c` 141/141、`probe.c` 全部补齐。
- **文件头**：`drivers/pci/pci.c`、`quirks.c`、`probe.c` 原 `@file` 块只有
  `@author` 与英文说明，统一补中文 `@brief`（内容分别为 PCI 总线服务核心、
  已知硬件缺陷修正集合、设备枚举与总线扫描）。
- **`pci.c` 语义修正（原有英文 kernel-doc 与实现不符处）**：
  - `pci_wait_for_pending_transaction()` 原注「Return 0 if transaction is
    pending 1 otherwise」与实现相反：实现中事务完成（挂起位清零）返回 1，
    四次轮询仍挂起返回 0；已按实际返回值重写。
  - `pci_intx_mask_supported()` 的探测流程补齐「加锁 → 翻转屏蔽位 → 回读 →
    只有屏蔽位随动才算支持 → 恢复原值」的完整描述。
  - `pci_target_state()`、`pci_set_power_state()`、`pci_pm_reset()` 等
    `#ifndef CONFIG_PCI_PM` 的桩实现单独成块，注明为空实现。
- **本批为纯注释批次**：未做 MISRA 代码修复，未运行 astyle / clang-format /
  format_all.sh；`pci.c` 两处 `#ifdef` 桩与真实定义同名，改用多行 anchor
  定位，未改动任何代码行。
- **门禁**：
  - `python3 /tmp/verify_drivers_comments.py pci/pci.c` 等 → 全部
    `OK (comment-only)`；
  - `/tmp/doxy_one_h.sh drivers/pci/pci.c` → 无告警、exit 0；
  - 逐文件覆盖率检查 `MISS=0`（`pci.c` 195、`quirks.c` 141）。
- **已知工具限制**：`drivers/include/linux/gpio/consumer.h` 中
  `__gpiod_get_index_optional()` / `__devm_gpiod_get_index_optional()`
  按
  ```
  static inline struct gpio_desc *__must_check
  __gpiod_get_index_optional(...)
  ```
  两行声明，`doc_coverage.py` 以函数名行回溯注释，会误判为未覆盖；两处实际均有
  准确的中文文档块，无需改动，故该文件长期显示 `MISS=2` 属统计口径问题。
- **第二批（进行中）**：`net`、`video`、`input`、`gpu`、`mmc`、`irqchip`、`usb`、
  `gpio`、`mtd`、`iommu`、`base`、`spi`、`serial`、`rtc`、`mfd`、`clocksource`、
  `i2c`、`pwm`、`block`、`ide`、`mailbox`、`power`、`reset`、`firmware`、
  `virtio`、`misc`、`cache_color`。
  已完成并复核（覆盖率 100%、`OK (comment-only)`、doxygen exit 0）：
  - `firmware`、`virtio`、`misc`、`cache_color`（2026-10-24）；
  - `clk` 602/602、`pci` 645/645（2026-10-26）；
  - `i2c` 163/163、`clocksource` 72/72、`mfd` 88/88、`rtc` 89/89；
  - `base` 130/130、`spi` 128/128、`serial` 119/119；
  - `block` 32/32、`ide` 25/25、`mailbox` 26/26、`power` 22/22、`reset` 21/21；
  - `pwm` 42/42（`core.c` 31 个函数由主会话补齐，失败的子代理分组已回收）。
  剩余分组仍在后台推进：`net`、`video`、`input`、`gpu`、`mmc`、`irqchip`、
  `usb`、`gpio`、`mtd`、`iommu`。

#### 2.10.1 drivers 第二批收尾（2026-10-28）

- **结果**：`drivers/**` 全树 **4863/4863 = 100.0%**，`files_with_gaps=0`。
- **本轮补齐的大文件**：
  - `drivers/net/ethernet/freescale/fec_main.c`（4377 行）：87 个函数（含 `#if 0`
    内的 Linux 原始实现）全部补中文块；文件头改为 `/**` 并补中文 `@brief`
    「Motorola MPC8xx 快速以太网控制器（FEC）驱动」，版权文字保留。
    登记的 `@note`：`fec_enet_get_nextdesc()` 用两个不同对象的指针比较判断
    收发环；`swap_buffer()` 按 4 字节上取整导致越界读写；`swap_buffer2()` 丢弃
    尾部不足一个字的数据；`fec_enet_txq_submit_skb()` 只支持单描述符；`fec_restart()`
    无条件解引用 `id_entry`；`fec_enet_clock_enable()` 失败回滚未关闭 ptp 时钟；
    `fec_enet_set_coalesce()` 校验的是旧值；`fec_enet_init()` 忽略
    `fec_enet_alloc_queue()` 返回值；`fec_enet_mii_init()` 静态 `fec0_mii_bus`
    注销后未清空；`fec_probe()` 取 IRQ 失败时 `ret` 未赋值即跳转。
  - `drivers/video/mxcfb.c` 41 个、`drivers/video/mxc_hdmi.c` 62 个函数（由子代理
    完成，主会话复核 comment-only、覆盖率、doxygen 三关）。`mxc_hdmi_setup()`
    等原有英文 kernel-doc 已按实现重写为中文。
- **统计口径修正**：`/tmp/doc_coverage.py` 本次修正了三处误判——忽略 `#if 0`
  预处理块、跳过预处理指令行与行内处于非活动区的签名行、拒绝把赋值/声明/注释
  行当成函数声明。修正后 `gpio-mmio.c` 由 50 降为 45、`pci.c` 194、`clk.c` 147，
  与人工核对一致。
- **单行空桩补注释**：`imx_rtsint()`、`of_gpiochip_add_pin_range()`（no-DT）、
  `regmap_parse_inplace_noop()`、`pinctrl_generic_free_groups()`（no-GENERIC_GROUPS）、
  `pinctrl_init_device_debugfs()`/`pinctrl_init_debugfs()`/
  `pinctrl_remove_device_debugfs()`（no-DEBUG_FS）、`backlight_unregister_fb()`
  （no-FB）、`fsp_packet_debug()`、`synaptics_module_init()`、`spi_imx_cleanup()`、
  `of_register_spi_devices()`/`acpi_register_spi_devices()`、`usb_hcd_exit()`、
  `aclint_swi_dummy()`、`pci_pm_init()` 等 5 个 no-PCI_PM 桩、`pci_fixup_cardbus()`。
- **门禁**：每批均以「备份 → 覆盖率 100% → token 级 comment-only → doxygen
  单文件无告警」四步验收；`gpiolib.c` 的 Linux 风格 `gpiochip_generic_request()`
  说明块已改写为中文 `@brief` 形式。

---

### 2.11 libs 批次启动（2026-10-27）

- **范围与缺项**（`/tmp/doc_coverage.py`，全部 0%）：`netstack` 1027、
  `common` 253、`vfs` 204、`include` 172、`white_box_test` 172、`vsdaemon` 38、
  `virtual_screen` 23、`video_terminal_emulate` 22、`scsi` 13、`kallsyms` 12、
  `crypto` 9；合计 **1945 个函数 / 172 个文件**。
- **快照**：改动前完整复制到 `/tmp/xvisor_libs_before`（332 个文件），
  用于 `python3 /tmp/verify_module.py libs <file>` 的 token 级纯注释校验。
- **分组**：lwIP core（含 snmp/ipv4/ipv6）、lwIP api+test、`common`、
  `vfs`+`scsi`+`vsdaemon`、`include`+`crypto`+`kallsyms`、
  `white_box_test`+`virtual_screen`+`video_terminal_emulate`、
  `netstack` 的 `netif`+`port`（待启动），各自使用独立 doxygen 输出目录
  `/tmp/dx_one_h14`…`/tmp/dx_one_h19`。
- **约定**：lwIP 为第三方导入代码，仅做注释翻译/补全与语义校核，不改代码；
  测试目录中的 `START_TEST` 生成函数按一个用例一个 `@brief` 处理。

#### 2.11.1 libs 批次完成明细（2026-10-28）

- **最终覆盖率**：`/tmp/doc_coverage.py libs` 实测 **1743/1743（100%）**、
  `files_with_gaps=0`（启动时盘点为 1945 项，差异来自 `#if 0` 重复定义、
  `START_TEST` 展开函数与内联宏的统计口径修正；以现行为准）。
- **分组完成情况**：
  | 分组 | 文件 | 函数文档 | 说明 |
  | --- | ---: | ---: | --- |
  | `netstack/lwip-1.4.1`（core/api/netif/ppp/snmp/test） | 88 | 742 | 第三方导入，注释中文化 + 与实现比对纠错 |
  | `common` | 11 | 196 | libfdt / gen_pool / radix_tree / stringlib / mempool / scatterlist … |
  | `vfs`（vfs + iso9660 + cpio + fat + ext4） | 9 | 204 | 自研文件系统层 |
  | `white_box_test` | 39 | 168 | 每用例一个 `@brief` |
  | `crypto` + `kallsyms` + `virtual_screen` + `video_terminal_emulate` | 14 | 66 | |
  | `include`（`libs/include/**` 纯声明/inline） | 34 | 41 | 仅头文件的 inline 写完整 `@param` |
  | `scsi` + `vsdaemon` + 其余 | — | 计入总数 | |
- **门禁**：逐文件隔离 doxygen（`GENERATE_XML=YES` + `WARN_NO_PARAMDOC=YES`）无本批文件告警；
  `python3 /tmp/verify_module.py libs <file>` 对全部改动文件返回 `OK (comment-only)`。
- **本轮纠错型改动举例**（原注释与实现不符，按实现重写，未改代码）：
  `pbuf_copy_partial` 的复制字节数口径、`tcp_sndbuf` 的返回值语义、
  `vfs_vnode_acquire` 的引用计数顺序、`iso9660` 的 mode 位来自目录记录而非挂载参数。
- **缺陷登记**：见 §6 第 45 条（lwIP/PPP）、第 46 条（vfs/scsi/vsdaemon）、
  第 47 条（common）、第 48 条（white_box_test）、第 49 条（crypto/kallsyms/显示/头文件）、
  第 50 条（`libs/include/libs/list.h`）。

**lex.zconf.c 排除说明**：`tools/openconf/lex.zconf.c` 是 flex 生成的构建产物
（`.gitignore:68` 已忽略；仓库内只跟踪 `lex.zconf.c_shipped`），不属于工作区源码，
本批不予注释；全仓覆盖率因此为 **11890/11927 = 99.7%**，唯一缺口即该生成文件。

---

## 3. 注释风格约定（必须保持一致）

### 3.1 C 源文件头

```c
/**
 * <原始版权头保持不变>
 *
 * @file cpu_vcpu_sbi_base.c
 * @author <保留原作者>
 * @brief SBI v0.2 基础扩展（base extension）的实现
 *
 * @details 实现 SBI 规范中 base 扩展的功能号……
 */
```

- 文件头已有 `@file` / `@author` 时保留，只翻译 `@brief` 并按需补充 `@details`。
- 不要删除任何版权声明。`@file` 名称必须与实际文件名一致。

### 3.2 函数

```c
/**
 * @brief 处理 SBI base 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param func_id base 扩展内的功能号
 * @param out 指向 SBI 返回值结构的指针
 * @return 成功返回 0，功能号不受支持时返回 SBI_ERR_NOT_SUPPORTED
 */
```

- 描述“做什么”，不复述代码；术语保持一致（虚拟 CPU、客户机、页表、位图……）。
- 回调函数的未使用参数在注释中注明“当前未使用”，不要为了消除告警删改接口。
- `@param` 名称必须与函数签名完全一致（Doxygen 会告警）。
- **声明/定义双处文档的风格偏差（emulators 批次确立）**：若 `.c` 里的**定义**已写完整
  `@param`/`@return`，则头文件里的**声明只保留 `@brief`**（可按需加 `@details` / `@note`），
  不要再重复 `@param` 列表——否则 Doxygen 报
  `argument 'X' ... has multiple @param documentation sections`。
  仅出现在头文件（无 `.c` 定义，如 inline / 外部无实现）的声明才写完整 `@param`。

### 3.3 结构体 / 枚举 / 宏

```c
/** @brief RISC-V 第二阶段页表配置 */
struct ... {
    /** @brief 页表根地址 */
    uint64_t root;
};

/** @name 单字母 ISA 扩展的逻辑 ID
 * @{
 */
#define RISCV_ISA_EXT_a ('a' - 'a') /**< A 扩展：原子操作 */
/** @} */
```

- 已有英文注释：直接翻译为中文，不改变技术含义。
- 现有 `@returns`、`@node`、`@out_xlen` 等非法 Doxygen 命令统一改为
  `@return`、`@param node`、`@param out_xlen`。

### 3.4 汇编

```asm
	/**
	 * @brief 执行指定次数的空循环
	 *
	 * @param a0 循环次数
	 */
	.globl arch_delay_loop
arch_delay_loop:
```

- 使用 `/* */`，不要用 `#`（避免与预处理指令混淆）。
- 标注 ABI 约定（入参/返回值/被破坏寄存器）和关键 CSR 操作。

---

## 4. MISRA-C:2012 策略

### 4.1 允许的安全修复（不改变架构、不改变 API/数据结构）

| 规则 | 内容 | 处理方式 |
| --- | --- | --- |
| 15.6 / 15.7 | if/else/for/while 必须带花括号 | 补花括号；`else if` 链补终止空 `else` |
| 16.4 | switch 必须有 default | 补 `default`（行为允许时） |
| 14.4 | 控制表达式必须是布尔表达式 | `if (ptr)` → `if (ptr != NULL)`；`while (1)` → `for (;;)` |
| 12.1 | 运算符优先级必须显式 | 补括号 |
| 13.4 | 控制表达式不得赋值 | 拆分赋值语句 |
| 12.3 | 不应使用逗号运算符 | 拆分逗号声明/表达式（需保证顺序语义不变） |
| 20.7 | 宏参数必须加括号 | 修改本批次涉及的宏 |
| 7.2 / 7.3 | 无符号常量使用 U 后缀 | 仅在类型明确且不改变语义时补 `U` |
| 16.3 | case 必须以 break/return 结束 | 补 break 或 `/* fall through */`（按 MISRA 允许形式） |
| 17.7 | 返回值必须使用 | 能安全判断的加检查；无法处理的记录偏离 |

要求：所有代码改动必须在批次交接中逐条列出，并单独编译验证。

### 4.2 记录为偏离、不做批量重构的规则

| 规则 | 偏离理由 |
| --- | --- |
| 1.2 | 内联汇编、编译器内建宏是虚拟化/上下文切换的必需实现 |
| 2.7 | 回调接口按统一函数指针签名定义，部分参数在特定实现中未使用 |
| 8.4 / 8.5 | 公共接口需要外部链接，且由模块化构建系统组织 |
| 10.1 / 10.3 / 10.4 | 位操作、MMIO、寄存器访问天然依赖整型间转换；批量强转风险高 |
| 11.4 / 11.5 / 11.6 | 物理地址、MMIO、页表项需要指针/整型互转 |
| 15.1 | 部分异常/上下文切换路径使用 goto 统一清理 |
| 15.5 | 内核风格允许多个返回点（advisory） |
| 17.7 | 部分初始化/清理调用按设计忽略返回值 |
| 17.8 | 硬件寄存器操作函数会修改参数（advisory） |
| 21.1 / 21.2 | 裸机环境使用自研头文件和 C 库子集 |
| 20.10 / 20.12 等 | 调试宏、可变参数宏为日志基础设施 |

### 4.3 MISRA 基线对比（arch/riscv，2026-10-21）

| 规则 | 改造前 | 改造后 | 变化 |
| --- | ---: | ---: | ---: |
| 总计 | 2249 | **2060** | **-189** |
| 10.4 整型/位运算混合类型 | 315 | 341 | +26 |
| 15.5 多返回点 | 284 | 284 | 0 |
| 11.5 void* 转换 | 229 | 228 | -1 |
| 17.7 未使用返回值 | 200 | 200 | 0 |
| 21.1 标准库头 | 185 | 186 | +1 |
| **14.4 非布尔控制表达式** | **185** | **31** | **-154** |
| 1.2 内联汇编/宏 | 98 | 98 | 0 |
| 10.1 隐式类型转换 | 97 | 96 | -1 |
| 2.7 未使用参数 | 85 | 85 | 0 |
| 12.3 逗号表达式 | 64 | 54 | -10 |
| 20.7 宏参数未加括号 | 58 | 57 | -1 |
| 10.3 类型/垃圾值 | 46 | 48 | +2 |
| 7.2 无符号常量后缀 | 40 | 38 | -2 |
| 17.8 修改参数 | 32 | 38 | +6 |
| 12.1 优先级括号 | 24 | 4 | -20 |

> 说明：10.4 的 +26 主要来自位测试中新增的 `!= 0U`（操作数为 64 位时与 `0U`
> 本质类型不一致）。后续可统一改为与操作数位宽匹配的 `0UL`，预计可回收这部分。
> cppcheck 的 MISRA 检查存在误报；修复前必须人工确认语义。

---

## 5. 工具与验证命令

### 5.1 Doxygen

```bash
doxygen Doxyfile
# 输出：docs/doxygen/html/index.html
```

配置：`Doxyfile`（根目录）。`OUTPUT_LANGUAGE=Chinese`，输入 `arch core drivers emulators libs commands daemons tests tools`，
排除 `build/`、`.git/`、`environment/`、`docs/`。`.S` 通过 `EXTENSION_MAPPING = S=C` 解析。
快速检查某目录（不生成 HTML）：

```bash
# 参见 /tmp/Doxyfile_riscv（INPUT=arch/riscv，WARN_NO_PARAMDOC=YES）
doxygen /tmp/Doxyfile_riscv
```

### 5.2 编译验证

```bash
./build.sh riscv-64     # 当前批次目标，产物 build/vmm.bin
```

基线状态：2026-10-21 全量编译通过（arch/riscv 批次完成后再次通过）。

### 5.3 MISRA 扫描

**必须使用的三个参数，否则结果会是"看起来全清 0 条"的假阴性**：

1. `--enable=style`：cppcheck 的 MISRA addon 以 **style** 级别输出，不加此参数一条都不会报。
2. `--include=<绝对路径>/openconf.h`：写成仓库相对路径 `build/openconf/openconf.h`
   时，一旦该文件不存在（clean 之后/快照目录里根本没有 `build/`），
   cppcheck 直接以 `Can not open include file ... explicitly included` **中止整个检查**，
   输出里没有任何 MISRA 条目。本批统一使用 `/tmp/xvisor_misra_inc/openconf_scan.h`
   （从任一次构建的 `build/openconf/openconf.h` 复制而来），两侧扫描共用同一份，
   避免配置差异污染对比。
3. `--cppcheck-build-dir` 每次扫描用**全新空目录**：复用旧目录会回放缓存，
   得到的仍是上一次（可能被过滤/抑制过的）结果。

另外，`-I` 必须覆盖**所有** `*/include` 目录，否则大量 drivers/libs 文件解析失败被跳过。
可复用脚本 `/tmp/misra_cmp.sh`（重启后失效，逻辑如下）：

```bash
# 1) 文件列表（每行一个相对路径，必须用数组传参；
#    写成 "$(cat list)" 会把整个列表当成一个含换行的路径 → cppcheck: no path specified）
mapfile -t FILES < /tmp/misra_c_files.txt
mapfile -t INC < <(find . -type d -name include -not -path './build/*')
INC_ARGS=(); for d in "${INC[@]}"; do INC_ARGS+=("-I$d"); done

# 2) 扫描（原始日志保留，便于逐文件核对）
cppcheck --addon=misra --enable=style --inline-suppr --std=c11 \
  --platform=unix64 -j 6 --suppress=missingIncludeSystem \
  --cppcheck-build-dir="$DIR" --include=/tmp/xvisor_misra_inc/openconf_scan.h \
  -D__VMM__ -DRVV_ENABLED -D__riscv=1 -D__riscv_xlen=64 -D__riscv_flen=64 \
  -D__SIZEOF_POINTER__=8 -D__SIZEOF_LONG__=8 -D__SIZEOF_INT__=4 \
  -D__SIZEOF_LONG_LONG__=8 -D__SIZEOF_SHORT__=2 -D__LINUX_ARM_ARCH__=7 \
  -DVMM_MODNAME=generic_riscv -DCONFIG_MAJOR=0 -DCONFIG_MINOR=3 \
  -DCONFIG_RELEASE=2 -DTEXT_START=0x10000000 \
  "${INC_ARGS[@]}" "${FILES[@]}" > /tmp/misra_raw.txt 2>&1

# 3) 规则直方图（只统计被扫描的 .c 自身，头文件转嫁的告警会随 include 关系漂移）
grep "misra violation" /tmp/misra_raw.txt |
  sed -E 's|^([^ ]+):[0-9]+:[0-9]+:.*misra-c2012-([0-9.]+).*|\2\t\1|' |
  grep -F -f /tmp/misra_c_files.txt |
  awk -F'\t' '{c[$1]++} END{for(r in c) printf "%6d %s\n", c[r], r}' | sort -k2 -n
```

> 必须加 `--cppcheck-build-dir`，否则会在源码树生成
> `*.ctu-info`/`*.dump` 临时文件。
>
> **对比解读须知**：cppcheck 的 MISRA 报告数量依赖执行路径覆盖度。补充 `default:`
> 之类改动会让此前未被展开的分支进入分析，从而"新增"若干 1.2（内联汇编语言扩展）、
> 10.4、11.5 条目——这些是**同一批既有违规被重新发现**，不是新引入的违规
> （已逐文件核对：如 `arch/arm/cpu/arm32ve/cpu_vcpu_cp15.c` 的 diff 只有
> `default: break;` 插入，但 1.2 从 11 条变为 32 条，新增行号全部指向原有的
> `read_pfr0()` 等内联汇编访问器）。同一棵树重复扫描是**确定性**的（已实测），
> 所以只有跨版本的非目标规则波动需要这样解释。

### 5.4 改动审查（每批必做）

处理前快照：`/tmp/xvisor_riscv_before/`（仅 arch/riscv）。
对比单个文件：

```bash
diff -u /tmp/xvisor_riscv_before/arch/riscv/cpu/generic/<文件> \
        arch/riscv/cpu/generic/<文件>
```

去注释后逐行比对（忽略注释差异）的脚本示例见 `/tmp/verify_riscv.py`。
只应出现注释行和已声明的 MISRA 安全修复；如出现其他代码差异，必须回退。

---

## 6. 已发现、需后续单独立项的问题（不在本批修复范围）

1. **`cpu_vcpu_trap.c` 的 `case 8` 缺少 `break`**：在 8 字节 load/store 模拟路径中
   会落入 `default` 并把 `rc` 覆盖为 `VMM_ERR_INVALID`，疑似既有逻辑缺陷。
   补 `break` 会改变行为，需单独确认后修复（16.3）。
2. **`include/cpu_tlb.h` 内联汇编可疑**：
   - `__sfence_vma_asid()` 的 asm 引用 `%1` 但只声明一个输入操作数；
   - `__sfence_vma_asid_va()` 的 asm 操作数顺序与形参顺序相反。
   按“禁改内联汇编”保留原样，建议单独审查。
3. **`cpu_init.c:216/219`**：`'3' || '2'`、`'6' || '4'` 恒为真，疑似应为 `&&`。
   属逻辑问题，不在安全修复清单。
4. **`arch/riscv/cpu/generic/openconf.cfg:86`**：`bool "Enable support for vector instructions`
   缺少右引号，构建时产生 “multi-line strings not supported” 告警。
5. `cpu_vcpu_trap.h` 的 `cpu_vcpu_update_trap()` 只有声明、无定义/调用，语义待确认。
6. `cpu_vcpu_sbi_legacy.c` 与 `cpu_exception.c` 的 switch 后存在多余 `};`（无害，未改）。

**core 批次（2026-10-23，仅注释，代码问题一律只登记不修改）**

7. **声明/定义形参名不一致**（改注释无法同时匹配两侧，建议后续统一形参名）：
   `vmm_manager_vcpu_set_state`（.h `state` / .c `new_state`）、
   `vmm_release_resource`（.h `new` / .c `old`）、
   `vmm_release_child_resources`（.h / .c `r`）、
   `vmm_notifier_*` 系列（.h `nb`/`nh` / .c `n`/`nc`）、
   `vmm_iommu_domain_window_enable`（.h `offset` / .c `paddr`）、
   `vmm_dma_unmap`（.h `daddr` / .c `dma_addr`）、
   `vmm_block_partition_manager_get`（.h `num` / .c `index`）、
   `vmm_virtual_disk_current_block_device`（.h `buf,buf_len` / .c `name,name_len`）、
   `vmm_device_tree_irq_domain_find`（.h `dev` / .c `node`）、
   `vmm_cpumask_next_and`（.h `srcp,andp` / .c `src1p,src2p`）。
8. **`devemu_doread` 8 字节大端转换**疑似用错宽度：`vmm_cpu_to_be32(data64)`
   应为 `..._be64`（`vmm_device_emulate.c` 约 311 行）。
9. **`vmm_device_tree_next_u32` 不推进调用方游标**；
   **`vmm_device_tree_read_u8_array` 按 `asz` 而非请求的 `size` 拷贝**，存在溢出风险。
10. **`vmm_timer.h` 的 `__TIMER_EVENT_INITIALIZER`** 引用不存在的 `.head` 成员。
11. **`vmm_clocksource_unregister`** 摘除的链表节点疑似不正确。
12. **`vmm_virtio_queue_get_head_iovec`** 对间接描述符直接返回 `NOTSUPP`
    （`#if 0` 死代码）；**`vmm_surface_init`** 收到 `private` 却恒置 `s->private=NULL`，
    丢弃 `vmm_surface_alloc` 透传的 private。
13. **`netport_exit`** 声明为 `void`、定义为 `int`；**`cpu_hotplug_get_state`**
    原型与实现返回类型不匹配。
14. **`mapping_find`、`vmm_host_irq_domain_xlate_onecell/twocells`** 的部分形参
    在函数体内未使用（2.7）；`xlate_*` 对 `out_hw_irq/out_type` 未判空即解引用。
15. `vmm_error.h` 守卫宏拼写 `VMM_ERR_RROR_H__`；`vmm_clean_outer_cache_range`
    实际调用 invalidate 例程；`vmm_scanchars` 默认终端 block 分支未初始化 `rc`；
    `vmm_init_printf` 复用同一 `va_list`（严格 C 下属 UB）。

**arch 其余批次（2026-10-24，仅注释，代码问题一律只登记不修改）**

16. **arch 侧声明/定义形参名不一致**（同 §6.7 后果）：
    arm64 `cpu_vcpu_helper.h` 用 `reg_num`/`reg_val`，`cpu_vcpu_helper.c` 用 `reg`/`val`；
    `mmu_lpae.h` 的 `arch_mmu_pte_set_table` 用 `table_phy_addr`，`mmu_lpae.c` 用 `table_pa`；
    `generic_mmu.h` 的 `mmu_page_table_find` / `mmu_get_guest_page` 同理
    （`table_phy_addr` / `page_table_guest_pa` 对不上 `.c` 侧命名）。
17. **原型使用无名形参**，导致 Doxygen 只能按位置匹配、`@param` 名被判为 unknown：
    `arch/arm/board/common/include/versatile/clock.h` 的
    `int icst_clock_set(struct clk *, uint64_t)` / `icst_clock_round(...)`、
    `arch/x86/cpu/common/include/vm/vmcb.h` 的
    `extern void print_vmexit_exitcode(struct vmcb *)`。建议后续给原型补形参名。
18. **仅有声明、仓库内无实现也无调用者**：`icst_clock_set()`、`icst_clock_round()`、
    `print_vmcb_state()`、`print_vmexit_exitcode()`；`arch/arm/board/common/include/versatile/clock.h`
    里的 `struct clk` 整体是遗留接口，已不被驱动使用。
19. **arm64 `cpu_vcpu_helper.c` 文件头注释曾被上游损坏**
    （GPL 样板与文件名拼接残留 `modifycpu_vcpu_helper.c`），本批已作为纯注释修复。

**emulators 批次（2026-10-24，仅注释，代码问题一律只登记不修改）**

20. **`.h` 声明与 `.c` 定义形参名不一致**（延续 §6.16，本批新增两例）：
    `emu/i8254.h` 的 `pit_reset_common(struct pit_state_s *s)` 对
    `i8254.c` 的 `pit_reset_common(pit_common_state_t *pit)`；
    `lapic.c` 的 `apic_get_delivery_bitmask` 原型用 `s`、定义用 `apic_base`。
    注释已按各侧签名逐字对齐，改注释无法同时消除两侧告警。
21. **`mc146818rtc.h` 的 `it_shift`、`irq_reinject_on_ack_count`、`period`** 为 QEMU 遗留字段，
    本仓库从未读写；已在成员注释里标注“本实现未使用”，不建议顺手删除（属代码变更）。
22. **`i8254.c` 的 `pit_irq_control`**（位于 `#if 0` 内）函数体引用了形参列表中不存在的
    `opaque`，并用局部变量遮蔽了形参 `pit`；一旦启用会直接编译失败。
    **`pci_emu_detach_pci_device`**（`pci_emu_core.c`，`#if 0`）是恒返 `VMM_OK` 的空桩；
    **`elcr_ioport_read/write`**（`i8259.c`）同样整体位于 `#if 0`。
23. **`virtio_rpmsg_disconnect`** 未清空 `dev->emu_data`，设备下线后仍指向已释放的 rdev；
    注释只描述“未清空”这一可验证事实，未断言 use-after-free 后果。
24. **`apic_common.h` 的 `SLAVE_IRQ_DECODE`** 以 `while (0);` 结尾，调用方再写分号会形成空语句。
25. **emulators 代码缺陷登记清单**（本批已在相应函数/文件头 `@note` 里就地标注；
    标 ✅ 的为本会话二次核对确认，其余来自 agent 报告、路径见括号，修复应单独立项）：
    - ✅ `serial/imx_serial.c:395,546`：`!(_reg_read(s, UCR1) | UCR1_UARTEN)` 用按位或，
      表达式恒非 0，守卫永不成立；`:613` 同类位置用的是 `&`（✅ 已核对）；
    - ✅ `pic/plic.c:724-727`：context 内层循环以 `j` 界定，却用 `i`（context 编号）作数组下标，
      清零不完整且有越界风险（✅ 已核对，原报告描述为“用了 i 而非 j”）；
    - ✅ `spi/pl022.c:74,75`：`PL022_INT_RT` 与 `PL022_INT_RX` 同为 `0x04`（✅ 已核对，头注已标）；
    - ✅ `watchdog/sp805.c:297`：`shift = (offset & 0x1) * 16`，疑为 `offset & 0x2`（✅ 已核对）；
    - ✅ `gpio/pl061.c:220`：`0x418` 屏蔽中断状态按 `istate | im` 计算，非硬件语义的 `&`
      （✅ 已核对，函数 `@note` 已标）；
    - `apic/lapic.c`：`apic_designate_bsp` 判空条件写反；`apic_ioport_write` 把值写进基址结构而非
      目标字段；`cpu_get_current_apic` 遍历存在越界；`get_highest_priority_int` 的 `fls` 差一；
    - `net/lan9118.c`：错误路径漏 unlock、数组下标越界风险；
    - `rtc/mc146818rtc.c`：`offset >= 0` 恒真（无符号比较）；
    - `net/smc91c111.c`：ERCV 分支缺 `break`；`misc/arm11mpcore.c`：`cpu_ack_handler` 缺 `break`；
    - ✅ `serial/ns16550.c:376,383`：`struct ns16550_state` 没有 `fcr` 影子字段，
      `__ns16550_update_irq` 却用 `s->lcr & UART_FCR_CLEAR_RCVR/XMIT` 判断 FIFO 清空请求，
      清空位取自 FCR 编码而检查的是 LCR（✅ 已核对，函数 `@details` 已标）；
    - `rtc/pl031.c`：`RTC_IMSC` / `RTC_ICR` 写路径与上游 QEMU 一致，**未发现"误写 im 而非 is"**，
      该条系 agent 误报，已从缺陷清单剔除；
    - `misc/a9mpcore.c` / `misc/arm11mpcore.c`：未判空即解引用 `s->mpt` / `s->gic`；
    - `display/simple_frame_buffer.c`：probe 把 `"stride"` 读进 `&s->height`；
    - `gpio/gpio_forward.c`：`offset & (1<<10)` 疑为 `(1<<11)`；
    - `rtc/goldfish_rtc.c`：设置周期后未重新装载定时器；
    - `input/virtio_input.c`：对 `uint32_t` 误用 `vmm_le16_to_cpu`；
      `net/virtio_net.c`：`virtio_net_get_pfn_vq` 返回值判定逻辑存疑；
    - `timer/i8254.c` / `apic/lapic.c` / `*/virtio_*.c`：存在“未先停 timer 就 unregister / free”
      一类的潜在 use-after-free 模式。

**tests + tools 批次（2026-10-25，仅注释，代码问题一律只登记不修改）**

26. **`tests/common/basic/dhry*` 的 Dhrystone 上游缺陷**（已在对应函数 `@note` 就地标注）：
    - `dhry_2.c` 的 `Proc_2()`：局部 `Enum_Loc` 未初始化即参与 `==`/赋值比较，
      官方基准把它当"未定义但可读"的输入，实际结果依赖栈残留；
    - `dhry_2.c` 的 `Func_2()`：局部 `Ch_Loc` 未初始化——若 `Func_1()` 的返回不等于
      `Ident_1` 则循环不写入 `Ch_Loc`，后续 `Ch_Loc >= 'W' && Ch_Loc < 'Z'` 读的是残留值；
    - `Func_2()` 用 `Str_1_Par_Ref`/`Str_2_Par_Ref` 逐字符比较时不检查 `Str_30`
      这类固定 30 字符缓冲区的上界，源串更长时越界读；
    - `dhry_1.c` 的 `Proc_8()`：`First_Index_Par_Val`/`Second_Index_Par_Val` 直接
      作 `Arr_1_Par_Ref[...]`/`Arr_2_Par_Ref[..][..]` 下标，无任何边界检查；
    - `dhry_1.c` 的 `dhry_main()`：`dhry_malloc()` 返回值未判空即解引用建循环链表。
27. **`tools/openconf/lxdialog/dialog.h`**：
    - 无包含保护宏（`#ifndef DIALOG_INCLUDED` 缺失），重复包含即重定义；
    - `extern char dialog_input_result[];` 在第 221 行与第 362 行**各声明一次**；
    - `dialog_msgbox()` 只有声明（第 355 行），`lxdialog/` 目录下**没有 `msgbox.c`**，
      全仓亦无定义与调用者——`mconf`/`gconf` 的 messagebox 用法是遗留自 kconfig；
    - `MIN`/`MAX` 宏在本文件被重复定义（与 `lxdialog/util.c`、系统头可能冲突）；
    - `first_alpha(string, exempt)` 未命中字母时返回 `0`（而非 `-1` 之类的哨兵），
      调用方无法区分"无快捷键"与"快捷键是第 0 个字符"；且把 `exempt` 传 `NULL` 时
      `strchr(exempt, c)` 直接解引用空指针（`util.c:718`）。
    - `item_make(fmt, ...)` 对 `snprintf` 返回值不做检查，条目文本超长时**静默截断**。
28. **`tools/openconf` 主机侧工具的代码缺陷**（仅登记，属构建工具不影响目标）：
    - `gconf.c`：约 170 行处在空串情形下写入 `buf[-1]`，越界写、未定义行为；
      `g_strdup_printf(menu->sym->name)` 把符号名直接当格式串，含 `%` 的名称会读越界参数
      （格式串注入）；`main()` 在无命令行参数时把 `av[1]`（`NULL`）传给 `conf_parse()`。
    - `mconf.c`：`switch` 中 `case 0` 无 `break` 隐式贯穿到 `case -1`；
      `getyx()` 在 `init_dialog()` 之前被调用，窗口坐标未就绪。
    - `conf.c`：`fgets()` 返回值被显式丢弃（转 `void`），stdin 为 EOF/错误时
      `line` 保留上一轮旧内容，上层据此解析可能对同一符号**反复提问成死循环**。
    - `gettext.c` 的 `escape()`：容量扣减滞后于写入——遇到换行先写 5 字节才做
      `len -= 5`，入口只保证 `len > 1`，剩余容量不足时仍会写出，存在越过输出缓冲尾部的风险。
    - `openconf_proto.h:45`：`P(rootmenu, struct menu, )` 第三个实参为空，
      展开后是"类型 + 空名"的畸形声明，只能靠调用方从不引用它而侥幸通过编译。
29. **`tools/cpatch/libelf32.h:15-28`**：`typedef uint16_t uint16_t;`、
    `typedef uint32_t uint32_t;`（及 8 位同类）把 `inttypes.h` 的类型名重新别名成自己，
    仅为满足 `libs/elf.h` 里 `uint8_t/uint16_t/uint32_t` 的旧写法；
    在严格符合 C 的编译器上属可疑声明，本批只在注释里说明用途，未改。
30. **`tests/common/basic/libfdt/libfdt_env.h:54`**：`extern struct fdt_header *working_fdt;`
    是从上游旧版 libfdt 带过来的遗留声明——本仓库**既无定义也无任何引用**
    （`tests` 里只有 `fdt_support.h` 的 `set_working_fdt_addr()` 名字相近，与该全局无关）。
    删除属代码变更，本批仅注释登记。
31. **`tests/common/basic/libfdt/libfdt.h` 的 `fdt_string()`**：本副本只把
    `fdt_off_device_tree_strings` 与 `stroffset` 相加后返回，**不做任何越界判断**，
    损坏的 blob 可让其返回指向映射区之外的指针；已在声明注释里写明（上游 libfdt 同行为）。
32. **`tests/x86/bios/basic/bios.S`**：guest BIOS 例子把返回地址写进 `sp`
    （`ROM_CALL` 宏）并用 `jmp sp` 返回，因此子程序内**不能真正使用栈**；
    串口初始化表设了 MCR/FCR/LCR 与分频但从不读取 modem 状态。属示例代码，仅登记。

**drivers 第一批（2026-10-26，仅注释，代码问题一律只登记不修改）**

33. **`drivers/pci/quirks.c` 的 `pci_quirk_enable_intel_rp_mpc_acs()`**：读取 MPC
    使用 32 位配置读，写回却用 `pci_write_config_word()`（16 位），高 16 位被截断，
    IRBNCE（bit26）实际无法写入。已在函数 `@note` 就地标注。
34. **`drivers/misc/sram.c` 的 `sram_probe()`**：
    - 基址/长度解析或 `vmm_host_iomap()` 失败时 `sram` 仍为 `NULL`，错误路径却先
      解引用 `sram->pool`；
    - `devm_gen_pool_create()` 失败只置 `ret`，未跳转错误处理，随后以空池指针调用
      `gen_pool_add_virt()`；
    - 用 `vmm_free()` 释放 `vmm_devm_zalloc()` 的设备托管内存，分配/释放接口不匹配。
35. **`drivers/firmware/raspberrypi.c`**：
    - `rpi_firmware_transaction()` 在 `vmm_completion_wait()` 上等待固件应答，
      **没有超时**，固件异常时调用者永久阻塞；
    - `rpi_firmware_property()` 按运行时 `buf_size` 在栈上声明变长数组，尺寸较大时
      有栈溢出风险。

**drivers 第二批（2026-10-26/27，后台分组，仅注释，代码问题一律只登记不修改）**

36. **`drivers/base/regmap.c`**：
    - `regmap_raw_write()` 的 `max_raw_write` 判断写成 `map->max_raw_write > val_len`，
      方向与语义相反（第 1862 行，已核对），大块写会被错误拒绝、超限写反而放过；
    - `regmap_bulk_write()` 在判空 `val` 之前就调用 `memcpy`；
    - `regmap_update_bits_base()` 的 `async` 参数完全未参与处理；
    - `__regmap_init()` 两条错误路径泄漏 `map` 与 `work_buf`。
37. **`drivers/gpu/ipu-v3`**：
    - `ipu_pixel_clk.c` 返回指向栈上 `clock_init_data` 的指针，并对错误指针调用 `kfree`；
    - `ipu_ic.c` 输出尺寸为 1 时 `do_udiv32(x, 0)` 除零/挂死；
    - `ipu_capture.c` CSI mclock 循环可能永不退出，`div_ratio < 0` 恒假；
    - `ipu_disp.c` DC 映射掩码过窄、`MEM_FG_SYNC` 使能分支不可达、`ipu_uninit_sync_panel` 为死代码；
    - `ipu_device.c` 以 `state = -EINVAL` 索引 `state_msg[]`、解引用 `IS_ERR` 指针、
      错误日志中先 `kfree` 再使用、`do_task_release` 覆盖已记录的失败状态、
      `ipu_free_irq` 在 `dev_id` 不匹配时泄漏时钟引用、ioctl 分配/释放尺寸不一致、
      未知格式静默按 YCbCr 处理；该文件 45–3945 行的旧任务/ioctl 层整体处于 `#if 0`。
38. **`drivers/rtc`、`drivers/mfd`、`drivers/i2c`、`drivers/clocksource`**：
    - `rtc-armada38x.c` probe 选择 ops 的分支写反；`rtc-pl031.c` 在 `rtc_valid_tm()`
      （合法返回 TRUE=1）返回 0 时才编程闹钟，判断取反；
    - `rtc-s3c.c` 的 `rdev` 声明被注释却仍被使用，且 probe/remove 签名不匹配；
      `rtc-dev.c` 的 `rtc_update_irq()` 为空实现；
    - `vexpress-config.c` 注销路径可能无限自旋；`fsl_epit.c` 清标志操作无效；
    - `i2c-rk3x.c` probe 失败路径泄漏 IRQ 与映射；`sp804_timer.c`、mfd/i2c 存在资源释放泄漏。
39. **`drivers/serial`、`drivers/spi`**：
    - `omap-uart.c`、`8250-uart.c` 的 IRQ 错误处理为 `for (;;) {}` 死循环；
    - `scif.c` 忽略波特率配置；`imx-uart.c` remove 时泄漏时钟。
40. **`drivers/pwm/core.c`**：
    - `alloc_pwms()` 只在 `BITS_PER_LONG` 位内查找，`MAX_PWMS`（1024）实际不可达，
      且 `-EEXIST`/`-ENOSPC` 返回前不释放已占用的位图区间；
    - `pwmchip_add()` 在 `kzalloc()` 失败时不归还位图区间，`radix_tree_insert()`
      返回值未检查；
    - `pwm_enable()` 在芯片 `enable` 失败后不回滚 PWMF_ENABLED 位；
    - `pwmchip_find_by_name()`/`of_node_to_pwmchip()` 返回裸指针，调用方无锁使用。

**drivers 第二批收尾（2026-10-28，net/video/input/gpu/mmc/irqchip/usb/gpio/mtd/iommu，仅注释，代码问题只登记不修改）**

41. **`drivers/net`**：
    - `freescale/fec_main.c`：`get_nextdesc()` 用跨对象指针比较（未定义行为）；
      `swap_buffer()` 按 4 字节向上取整导致越界读/写；`swap_buffer2()` 丢弃尾部不足
      SWAP_BUFF_SIZE 的数据；`txq_submit_skb()` 只处理单描述符，跨描述符包被截断；
      `fec_restart()` 无条件解引用 `id_entry`；时钟使能失败回滚漏掉 `ptp`；
      `set_coalesce()` 用陈旧的 `fep->coal` 校验新值；`fec_enet_init()` 忽略
      `alloc_queue` 返回值；静态 `fec0_mii_bus` 未清零；`probe()` 在 IRQ 失败路径使用
      未初始化的 `ret`。
    - `ethernet/` 其余文件：错误路径漏 unlock、`skb_data`/`skb_len` 转换处长度口径不一致。
42. **`drivers/video`**：`mxc_hdmi.c` 热插拔回调未判空 `edid`；
    `mxcfb.c` 的 `fb` 模式设置在 `var` 非法时未回滚。
43. **`drivers/gpio`**：`gpiolib.c` 的 `gpiochip_generic_request()` 文档由 Linux kernedoc
    改为中文 `@brief`；`gpio-mmio.c` 未检查 `of_get_named_gpio()` 的错误码。
44. **`drivers/input`、`drivers/mmc`、`drivers/usb`、`drivers/irqchip`、`drivers/mtd`、
    `drivers/iommu`、`drivers/gpu`**：本批仅注释；已登记的 gpu/ipu-v3 缺陷见 §6.37，
    其余子系统未见超越上游的语义偏差（多处 `#if 0` 死代码保持原样）。

**libs 批次（2026-10-27/28，仅注释，代码问题一律只登记不修改）**

45. **lwIP / PPP（`libs/netstack/lwip`）**：
    - `mem_calloc` 的 `size * count` 未防溢出；`ip_reass_remove_oldest_datagram` 删除时
      取错前驱；
    - `igmp_start_timer` 对 0 取模；`dhcp_release` / DHCP server 的地址处理有误；
    - `pbuf_take` 对非法输入返回 `ERR_OK`；`tcp_parseopt` 越界读；
      `tcp_write` 序号回绕未处理；
    - `snmp`：`varbind_tail_remove` 未判 NULL 前驱、`snmp_send_trap` 未判 NULL route、
      `mib2` 的 `sni_set_value` 宽度不匹配；
    - `ppp`：`lcp_reqci` 的 CI_QUALITY 越界读；`pppWrite` 短写仍返回成功；
      `GetMask` 双重 `htonl`；`pppSingleBuf` 假定缓冲连续；
      `pppoe_destroy` 的 netif 不匹配；PPPoE AC-Cookie 输出缓冲溢出。
46. **`libs/vfs`、`libs/scsi`、`libs/vsdaemon`**：
    - `vfs_vnode_acquire()` 在未设置 `*vp` 时返回 0；`vfs_unmount()` 忽略底层返回值；
      `vfs_findroot()` 存在竞态；
    - `iso9660`：未初始化 mode、路径拼接溢出、`readdir` 未判空；
    - `cpio`：未校验 `c_namesize` 即按它拷贝；
    - `fat`：`append_free_cluster()` 返回旧尾簇、退出未 flush；
    - `ext4`：缓存 `blockno` 失效、错误码被当字节数返回、`free_block(0)`、
      未分配的间接块被读取、双间接块未初始化即读、目录项未按对齐处理。
47. **`libs/common`**：`libfdt` 除零；`gen_pool_first_fit` 参数顺序颠倒；
    `image_loader` 24bpp 溢出；`radix_tree_next_chunk` 重启语义错误；
    `stringlib` 的 `vsscanf 'l'` 修饰与 `memcmp n==0`；`mempool` 32 位溢出与双重释放；
    `scatterlist` 在 `nents=0` 时访问 `sgl[-1]`。
48. **`libs/white_box_test`**：`__wboxtest_group_del_test()` 摘错节点、
    用例 setup 失败不计入统计；`kern4`/`waitqueue1` 的固定下标检查、`mutex4` 恒 0。
49. **`libs/crypto`、`libs/kallsyms`、`libs/virtual_screen`、`libs/video_terminal_emulate`、
    `libs/include`**：`md5_init` 误用 `sizeof(ctx)`（指针尺寸）；`sha256` 有符号左移 UB；
    `kallsyms` 索引 0 存在歧义；`virtual_screen` 的 `EV_ABS` 未判 NULL `vmou`；
    `video_terminal_emulate` 的读/`putesc` 路径、字体移位 UB。
50. **`libs/include/libs/list.h`**：`list_pop()` / `list_pop_tail()` 在空链表上破坏
    头节点；`INIT_LIST_HEAD` 宏体以 `while (0);` 结尾，调用点再写分号会多出一个空语句。
    注释已就地标注，代码未改。

---

## 7. 下一批任务：drivers → libs

`arch/**`、`core/**`、`emulators/**`（§2.1–§2.7）、`drivers/**`（§2.10）、
`libs/**`（§2.11）、`commands/**` + `daemons/**`（§2.8）与 `tests/**` + `tools/**`
（§2.9）已全部完成，**本任务（全仓 C 代码中文 Doxygen 注释）已收尾**。
下表保留批次开工时的盘点口径，供后续新增代码时复用：

| 目录 | 源文件数 | 缺 `@file` | 函数文档缺项 | 备注 |
| --- | ---: | ---: | ---: | --- |
| `drivers` | 674 | **391** | **6037 / 6106**（现 1.1%） | 最大；其中 **`drivers/include` 独占 340 个文件、257 个缺 `@file`**；378 个文件有缺项 |
| `libs` | 289 | 105 | **1945 / 1945**（现 0.0%） | 172 个文件有缺项；含第三方 `libfdt`、`compiler-rt`、`lz4`，最后评估、可只做最小注释 |
| `tests` | 116 | 0 | 0 | **已完成**（§2.9） |
| `tools` | 30 | 2（生成码） | 43（生成码） | **已完成**（§2.9） |
| `commands` | 43 | 0 | 0 | **已完成**（§2.8） |
| `daemons` | 2 | 0 | 0 | **已完成**（§2.8） |
| 根目录 `test.c` | 1 | — | — | 空文件（0 行）且未被 git 跟踪，**不在范围内** |

`drivers` 按子系统实测（文件数 / 缺 `@file`）：
`include` 340/257、`clk` 72/53、`input` 28/24、`pinctrl` 24/22、`video` 23/1、`net` 23/16、
`pci` 21/1、`mmc` 19/2、`irqchip` 14/0、`usb` 11/0、`serial` 10/0、`clocksource` 10/0、
`gpu` 9/0、`mtd` 8/2、`iommu` 7/0、`rtc` 6/0、`i2c` 6/4、`gpio` 6/5、`spi` 5/1、`mfd` 5/0、
`base` 5/2，其余 12 个目录各 ≤4 个文件且基本不缺 `@file`。

建议拆分顺序（每批完成即跑校验 + 构建）：

1. ~~**commands + daemons + tests + tools**~~ **已完成**（§2.8、§2.9）。
2. **drivers**（674 文件 / 6037 个函数缺项，**下一批**）：
   - 先建/复用快照 `/tmp/xvisor_drivers_before` 与 `/tmp/verify_drivers_comments.py`
     （两者已存在，本批开工先跑一次全量 `OK` 确认基线）；
   - 先处理 `drivers/include`（340 文件、257 缺 `@file`，多为寄存器/接口头文件，
     按 `drivers/include/<子系统>` 再切 bundle）；
   - 再按子系统 `clk`(72/53)、`input`(28/24)、`pinctrl`(24/22)、`net`(23/16)、
     `mtd`(8/2)、`mmc`(19/2)、`i2c`(6/4)、`gpio`(6/5)、`spi`(5/1)、`base`(5/2)、
     `video`(23/1)、`pci`(21/1) 分组，`irqchip`/`usb`/`serial`/`clocksource`/`gpu`/
     `iommu`/`rtc`/`mfd` 的 `@file` 已基本齐，可直接做函数级；
   - 每组按 bundle（**每 agent 1–3 个文件**）派发；drivers 体量是本批的 4 倍，
     预计需拆成多个会话，每会话结束即更新 §2.1 与 §8。
3. **libs**（289 文件 / 1945 个函数缺项）：自研部分先做；`libs/libfdt`、
   `libs/compiler-rt`、`libs/lz4` 等上游导入代码保留原注释，仅在文件头加一句
   “第三方导入，未逐函数中文化”的 `@details`（`tests/common/basic/libfdt` 已按本仓
   风格做过一次，可直接参照 §2.9 的脚本 `/tmp/libfdt_h_docs.py`）。

> **drivers 的“XML 审计 0 缺项”异常尚未定位**（core 批次遗留）：进 drivers 前先用
> `find drivers -name '*.c' | head` 之类的样本确认 Doxygen `INPUT` 是否真的吃进了这些目录，
> 不能把“0 缺项”当成已完成。
> —— 2026-10-25 复核：`/tmp/doc_coverage.py drivers` 实测
> `TOTAL functions=6106 documented=69 (1.1%) files_with_gaps=378`，
> 说明当初的“0 缺项”确实是审计脚本/INPUT 配置的问题，不是已完成。

**工具复用（新增本批产物）**：`/tmp/doxy_one.sh <相对路径...>`（逐文件隔离门禁，
`GENERATE_XML=YES` + `WARN_NO_PARAMDOC=YES`，这是唯一可信的门禁形态）；
`/tmp/gate_before/{tests,tools}` 是指向快照的符号链接，配 `/tmp/doxy_one_base.sh`
可做 before/after 逐文件告警比对；`/tmp/gate_pairs.sh` 把整套比对跑成一张表。

**流程与 core / arch / emulators 保持一致**：建快照 → 小批量并行 agent（**1–3 个文件/agent，
避免 150 轮上限**）→ 每 agent 自检
`python3 /tmp/verify_<模块>_comments.py <文件>` 必须 `OK (comment-only)` →
全量 `doxygen` + XML 复核 → `./build.sh riscv-64`（或对应 arm/x86 目标）→ 更新本文件。
**开工前先确认后台 agent 是否可用**：emulators 批次所有后台 agent 均因
`Queuing failed. Try again later or enter /model to switch models` 失败，
不可用时直接在主 agent 串行完成（§2.7）。

工具复用：`/tmp/verify_core_comments.py`、`/tmp/verify_arch_comments.py`、
`/tmp/verify_emulators_comments.py`（改 `ROOT`/`SNAP` 即可，注意快照目录层级要与
被裁掉的顶层目录一致）；`/tmp/doc_coverage.py <file|dir> ...` 出 FN/DOC/MISS 明细；
`/tmp/audit_generic_xml.py`（env `AUDIT_XML_DIR` / `AUDIT_ROOT`）与 `/tmp/audit_arch_xml.py`
已修好 `<location>` 路径解析、无明细上限、void 返回类型判定，换 `XML_DIR` 即可复用；
`/tmp/Doxyfile_*_xml` 用绝对 `XML_OUTPUT`，避免在仓库里落下 `xml/`。

### 7.1 agent 提示词必须包含的约束（本批踩过的坑）

1. **只改注释**；明确禁止改代码、宏体、声明顺序、`#include` 顺序、花括号、缩进对齐。
2. **禁止运行 astyle / format_all.sh** 等格式化工具。core 批次曾有 agent 用
   astyle 重排并顺手调整 `#include` 顺序，导致 `vmm_cpumask.h`、`vmm_msi.h`
   被人工回退。
3. 改完必须自己跑 token 级校验脚本；发现 `CODE CHANGED` 立即回退代码部分。
   （arch 批次曾有 agent 误删 `#define HAVE_GENERIC_TIMER_REGS_SAVE`，靠自检回滚。）
4. **void 函数不写 `@return`**；XML 审计对 void 函数报 `missing-return` 属误报
   （Doxygen 会把 `__lock`/`__attribute__`/`__aligned` 吞进 `<type>`，脚本已按 token 判定）。
5. 大文件允许“先完整 Read，再 Write 整文件”，但正文必须与原文件逐行一致、只增删注释。
6. **单个 agent 的文件数上限 3**；arch 批次有 agent 领 10 个头文件直接撞满 150 轮。
7. **头文件声明不重复写 `@param`**（定义处已写全时只留 `@brief`），见 §3.2 偏差说明；
   否则 Doxygen 报 `has multiple @param documentation sections`。
8. **正文里的裸 `#if 0`、`@lock`、`<foo>` 必须用反引号包裹**，否则分别被解析为对成员 `if`
   的链接、未知命令、HTML 标签（emulators 批次 147 条告警的主要来源）。
9. **批处理脚本改注释前，先在 1 个文件上试跑并立刻做 token 校验**；emulators 批次的一次
   去重脚本删掉 ` */`，造成注释未闭合、吞掉后续声明，8 个头文件报 `CODE CHANGED`。
10. **`@name` 与 `@{` 必须分两行**（`/** @name 标题` 换行后 ` *  @{ */`，闭合用 `/**@}*/`）。
    写在同一行（`/** @name 标题 @{ */`）会让 Doxygen 报
    `warning: unbalanced grouping commands`；commands 批次曾用最小复现（/tmp/dxt）确认。
11. **`Edit` 的 `new_string` 只能包含注释，锚点（`old_string`）只取函数签名行**；
    一旦把函数体抄进 `new_string`，极易漏抄/多抄导致代码被改（fdt.c 曾被整段破坏，
    只能从快照恢复重做）。同理，**不要移动** `typedef`/`#define`/声明的位置。
12. **快照目录不含批次目录前缀**：tests 批的原始文件在
    `/tmp/xvisor_tests_before/common/basic/libfdt/fdt.c`（不是 `.../before/tests/...`）。
13. **Doxygen 忽略命令行 `KEY=value` 覆盖**，要改配置必须 `sed` 副本 Doxyfile 的
    `INPUT`/`WARN_NO_PARAMDOC` 等条目。
14. **agent 报告不可信**：主线程必须用 `doc_coverage.py` 重新测量主工作区，
    并在编辑任何文件前确认它没有被其他 agent 占用（并发编辑会互相覆盖）。

**tests + tools 批次新增（2026-10-25，务必逐条写进 agent 提示词）**

15. **门禁必须 `GENERATE_XML = YES`**。`Unsupported xml/html tag <>` 与
    `found </tt> tag without matching <tt>` 只在 XML/HTML 写出阶段产生；
    `GENERATE_XML = NO` 会**假绿**（本批一度因此漏掉 cpatch32/conf/gettext 的 55 条告警）。
16. **门禁必须逐文件隔离跑**。`OPTIMIZE_OUTPUT_FOR_C = YES` 下 Doxygen 不分命名空间，
    把 `arch_mmu_v5/v6/v7.c`、三块板子各自的 `arch_board.c`、`mconf.c`/`gconf.c` 的
    `conf_string`、`libfdt.h` 声明与 `fdt_*.c` 定义放进同一次 `INPUT` 扫描，会产生**假的**
    `has multiple @param documentation sections`（本批 146 文件合跑报 64 条，
    逐文件单跑实际只剩 43 条，且 43 条与基线逐条同数量）。
17. **不要用多个 `@param` 的解析来"验证"注释**：`` `'\0'` ``、`` `'\n'` ``、`` `'\e'` ``、
    `` `'"'` ``、`` `'\\'` `` 这类**含引号或反斜杠的行内代码会静默截断同一注释块后续
    所有 `@param` 的解析**，表现为 `The following parameters ... are not documented`。
    统一改写为中文词（NUL 终止符 / 换行符 / 回车符 / 制表符 / ESC / 双引号 / 反斜杠）。
18. **行内代码的反引号不得跨行**：开反引号在上一行末尾、闭反引号在下一行会产生
    `found </tt> at different nesting level` / `end of comment block while expecting
    command </tt>`；`` `(void)ret` `` 同样触发 `</tt>` 未配对。修法：把跨行 span 拆包
    （上一行删末反引号、下一行删首反引号），或直接改成散文。
19. **`<中文>` 一律触发 `Unsupported xml/html tag <>`**，即使用反引号包住也不行
    （`[<行>;<列>]R`、`` `[<name>] ` ``）。改成"左方括号、行号、分号、列号、R"这类描述。
20. **注释正文里的裸 `\r`、`\t`、`\f` 会被当作 Doxygen 命令**；`/* */` 散文里写字面
    `@cond` 会被解析成"带 CJK 标签的条件段"并报
    `Conditional section with label '…' does not have a corresponding \endcond`。
21. **`type __attribute__((aligned(N))) name[expr];` Doxygen 无法解析**；当它位于
    `@name`/`@{`/`@}` 成员组内时报 `Illegal member name found` + `member with no name found`。
    改尾部注释、换 banner、去掉 `@{` **都无效**，唯一注释级解法是整段用
    `/** @cond … */ … /** @endcond */` 隐去，变量说明放回行尾普通注释（见 `arch_mmu_v5.c`）。
22. **libfdt 式内核文档（`* name - desc` + `* @param: desc` + `* returns:`）** 不能机械改成
    `\param`：与 `.c` 侧的 `@param` 合并后照样报 `multiple @param documentation sections`。
    正确做法是头文件只留 `@brief` + 散文，参数行转成**不带命令**的项目符号
    `* - fdt：pointer to the device tree blob`（脚本 `/tmp/libfdt_h_docs.py`）。
23. **定位告警来源用删除法，不用截断式 bisect**：把文件截到某行会因大括号不平衡产生
    全新解析错误，指向错误的元凶（本批在 `arch_mmu_v5.c` 上被误导过一次）。
    最小复现要**逐项删**而非逐项留。
24. **`sed 'Np'` 之后要检查是否产生重复短语**：本批 v5 banner 出现过
    「（仅本文件可见）（仅本文件可见）」，靠 `sed '42s|…|…|'` 去重。

**drivers 批次新增（2026-10-25）**

25. **Linux kernel-doc 的 `* @member: 描述` 是 drivers 目录告警的主体**。Doxygen 把
    `@node`、`@dev`、`@pctldev`… 当成未知命令，报
    `Found unknown command '@node'`（`drivers/pinctrl/core.h` 单文件 51 条）。
    **机械转换脚本：`/tmp/kerneldoc_to_repo.py <文件...>`**（只重写注释行）：
    - ` * struct foo - desc` / ` * foo() - desc` / ` * foo - desc` → ` * @brief desc`；
    - ` * @bar: desc` → ` * - bar：desc`（不带 Doxygen 命令的项目符号）；
    - ` * Returns:` / ` * Return:` → ` * @return`；
    - 只对"块内至少有一行 `@member:`"的 `/** */` 块生效，避免误伤普通注释。
    脚本清不掉的两类残留要手工处理：
    - **散文里的成员引用** `struct pinctrl's @states field`、`array @configs`、
      `claimed by @owner` —— 改成"pinctrl 的 states 字段"、"configs 数组"、
      "由 owner 成员持有"，**去掉 `@`**（`@` 在行中也会被当命令）；
    - 转换后仍需**把英文描述翻译成中文**（§3.3），脚本只做结构不动语义。
    已按此流程处理并门禁归零的样板：`drivers/pinctrl/core.h`。
26. **`drivers/**` 的 6037 个函数缺项里大量是头文件里的 `static inline`**
    （如 `drivers/include/linux/pm_runtime.h` 45 个、`include/linux/acpi.h` 40 个）。
    这类函数**没有 `.c` 定义**，因此按 §3.2 的例外规则要写**完整 `@param`/`@return`**，
    不受"头文件只留 `@brief`"约束限制。
27. **`include/linux/` 与 `include/drv/` 的纯声明原型若形参与定义不一致**，同样落到 §6.7
    一类问题登记，注释以本文件签名为准。
28. **注释正文里的 `#单词` 会被 Doxygen 当作显式链接**：`#if 0`、`#pinctrl-cells` 报
    `explicit link request to 'if' / 'pinctrl' could not be resolved`。
    在**注释行**里改写为 `\#if 0`、`\#pinctrl-cells`，或直接换成中文散文（"零恒假预处理分支"）。
29. **绝不为转义 `#` 做全文件 `sed`/`str.replace`**：本批对 `devicetree.c` bulk replace
    同时命中了字符串字面量 `"#pinctrl-cells"` 与 5 行真实 `#if 0` 预处理指令，
    token 校验立刻报 `CODE CHANGED`，门禁随即出现 `More #endif's than #if's`。
    **只按签名行锚定、只重写注释行。**
30. **kernel-doc 的单字母形参是真 Doxygen 命令**：`@p:`（`\p` = 斜体引用）、`@x:`、`@a:`
    会报 `expected whitespace after \p command` / `Found unknown command '@x'`。
    `drivers/include/uapi/linux/swab.h` 的 5 个 `__swab*()` 常量折叠宏正踩此坑，必须**转换**，
    不能只当"未知的 `@member`"留着。
31. **注释块不得堆叠**：在已有 `/** */` 的签名上方再插入一块，两块同时存在，
    旧块的 `@dev`/`@addr` 告警依旧（本批 `etherdevice.h` 如此）。**永远替换，不新增。**
32. **`/tmp/doxset.py` 的 `set_docs(path, [(完整代码行, 注释块), ...])` 是插入/整块替换注释
    最安全的工具**：它按 `strip()` 后的锚定代码行定位（`assert` 命中数必须为 1），
    只改写该行之上紧邻的 `/** */` 块、没有旧块时在行上方插入，其余字节不动。
    注意它对 `#if 0` 屏蔽分支内的定义是**盲区**，覆盖率仍按 §7.1 第 22 条口径复核。
33. **`/tmp/dox_rules.md` 已把上述约束固化成 agent 规则手册**：派发的短 prompt 只写
    "读 `/tmp/dox_rules.md` + 目标文件列表"，两类高频失误（bulk replace 改到代码、
    堆叠注释块）在规则手册里已前置禁止，实测显著降低返工。

### 7.2 剩余批次规模（供排期，2026-10-25 重新盘点）

> 每次交接只更新这张表；§7 开头另有一张按目录口径的 `@file`/函数缺项盘点表。

| 批次 | 源文件数 | 函数文档缺项 | 备注 |
| --- | ---: | ---: | --- |
| ~~drivers~~ | 674 | 0 | ✅ 已完成（§2.10 + §2.10.1；4863/4863） |
| ~~libs~~ | 289 | 0 | ✅ 已完成（§2.11.1；1743/1743） |
| ~~commands + daemons~~ | 45 | 0 | ✅ 已完成（§2.8，450/450 + 16/16） |
| ~~tests + tools~~ | 146 | 0 | ✅ 已完成（§2.9；tests 581/581，tools 320/363，缺的 43 个在 flex/gperf 生成码） |
| ~~emulators~~ | 68 | 0 | ✅ 已完成（§2.7，960/960） |

> 上述批次同样按**纯注释批次**执行。若后续要对其做 MISRA 修复，
> 沿用 4.1/4.2 的“安全修复 + 偏离记录”策略，并与注释改动**分成独立批次**，
> 避免一次提交同时混入注释与代码变更。


---

## 8. 会话交接模板（每次结束前填写）

```text
本次完成：
- [ ] 文件 A
- [ ] 文件 B

编译验证：./build.sh riscv-64 => 成功 / 失败（错误摘要）
MISRA 复扫：本批文件剩余 N 条（较基线减少 M 条）
新增偏离项：
已发现的坑：
下一步：从“下一批任务”第 X 项继续
```

### 2026-10-28 本次交接（drivers 第二批 + libs 收尾，任务完成）

```text
本次完成：
- [x] drivers 第二批剩余子系统（net/video/input/gpu/mmc/irqchip/usb/gpio/mtd/iommu）
      注释收尾；drivers 合计 4863/4863，files_with_gaps=0
- [x] libs 全量注释（netstack 742、common 196、vfs 204、white_box_test 168、
      crypto/kallsyms/显示 66、include 41，合计 1743/1743），files_with_gaps=0
- [x] 全仓 11890/11927 = 99.7%；唯一缺口 tools/openconf/lex.zconf.c 为 flex 生成、
      git 忽略的构建产物，按约定排除并已在 §2.11.1 说明
- [x] §6 追加第 41–50 条（drivers 收尾四组 + libs 六组缺陷登记）
- [x] §2.1 / §2.11.1 / §7 / §7.2 状态刷新

编译验证：./build.sh riscv-64 => rc=0，build/vmm.bin 993984 字节（与既往批次同尺寸），
          源码树无 *.ctu-info / *.dump / doxygen 产物目录
正确性核验：/tmp/verify_module.py <模块> <file> 对全部改动文件 => OK (comment-only)
            （core/arch/emulators/commands/daemons/tests/tools/drivers/libs 全量）
Doxygen 门禁：逐文件隔离（GENERATE_XML=YES + WARN_NO_PARAMDOC=YES）0 本批新增告警；
            全仓 doxygen exit 0，无 @param 相关结构告警（残余 173 条为既有分组/@file
            名/汇编成员类）
新增偏离项：无代码偏离；注释侧偏离见 §3.2（头文件声明只留 @brief）与
            §7.1 第 15–33 条
已发现的坑：见 §7.1；本批新增 32/33 条（doxset 锚定插入、rules 手册复用）
遗留物（工作区外）：/tmp/xvisor_doxygen_html 生成物、/tmp/Doxyfile_one 等临时配置
下一步：本任务结束。后续如需推进，建议把 §6 的缺陷登记按子系统单独立项修复，
        并与注释批次分开提交。
```

### 2026-10-25 本次交接（tests + tools + commands/daemons 收尾，详见 §2.8、§2.9）

```text
本次完成：
- [x] tests/** (116) + tools/** (30) = 146 个 .c/.h/.S 的中文 Doxygen 注释（纯注释批次）
- [x] tests 函数文档 581/581 (100.0%)，@file 116/116
- [x] tools 函数文档 320/363 (88.2%)，缺口 43 全在 flex/gperf 生成码
      （openconf/lex.zconf.c 41、openconf/zconf.hash.c 2，刻意排除）；@file 28/30
- [x] 本会话补 tests/x86/bios/basic/bios.S 与 tools/openconf/qconf.h 的文件头
- [x] libfdt：/tmp/libfdt_h_docs.py 把 libfdt.h 的 40 个内核风格文档块转本仓风格
      （brief 39 / 参数行 120 / return 35，1207->1246 行）
- [x] commands + daemons 门禁收尾：删掉 cmd_device_tree.c 的重复文档块（4 条
      multiple @param），cmd_vserial.c 的 `[<行>;<列>]R`/`[<name>]` 改散文（3 条
      Unsupported tag）=> 两模块逐文件隔离门禁 **0 告警**
- [x] 全仓行内代码隐患清理：17 个文件的 `'\0'`/`'\n'`/`'\r'`/`'\t'`/`'\e'`/`'"'`/`'\\'`
      改中文词；/tmp/fix_multiline_spans{,2}.py 拆掉 12 个文件的跨行反引号
- [x] §6 追加第 26–32 条（dhry、lxdialog/dialog.h、openconf 工具、libelf32 自别名、
      working_fdt 遗留、fdt_string 无越界判断、bios.S 用 sp 传返回地址）
- [x] §7.1 追加第 15–24 条作业坑；§7.2 与 §2.1 状态表刷新

编译验证：./build.sh riscv-64 => rc=0，0 error，build/vmm.bin 993984 字节（与既往批次同尺寸）
          源码树无 *.ctu-info / *.dump / doxygen 产物目录
正确性核验：/tmp/verify_tests_comments.py => OK: only comments changed in all 116 tests files
            /tmp/verify_tools_comments.py => OK（30 files）
            /tmp/verify_commands_comments.py(43) / verify_daemons_comments.py(2) => 仍 OK
            core / arch / emulators / drivers / libs => 仍 OK
Doxygen 门禁（逐文件隔离，GENERATE_XML=YES + WARN_NO_PARAMDOC=YES）：
            /tmp/gate_pairs.sh 146 文件 before=137 -> after=43，0 文件上升
            残余 43 = arch_entry.S 40（.S 当 C 解析，整段指令被当符号名）
                    + lex.zconf.c 3（生成码形参名 yybytes/_yybytes_len 与 upstream 文档不符）
            两者与基线逐条同数量 => 非本批引入，不修
新增偏离项：无代码偏离；注释侧偏离三条 —— 生成码不注释、arch_mmu_v5/v6/v7.c 的页表状态段
            用 @cond 隐去、libfdt.h 声明只留 @brief + 散文参数（已写入 §3.2 / §7.1）
已发现的坑：见 §7.1 第 15–24 条。最关键的三条：
  1) 门禁必须 GENERATE_XML=YES，否则 `<>`/`</tt>` 类告警全消失（假绿）
  2) 门禁必须逐文件单跑，OPTIMIZE_OUTPUT_FOR_C 会把跨文件同名函数合并、伪造 multiple @param
  3) 含引号/反斜杠的行内代码会静默截断同块后续 @param 解析；跨行反引号触发 </tt> 未配对
遗留物（工作区外，需处理）：/tmp/xvisor_doxygen_html 约 395 MB 生成物（已移出源码树未删除）；
            仓库根有未跟踪的 Doxyfile（本地生成文档用，未纳入 git）
下一步：按 §7 第 2 项进入 **drivers**（674 文件 / 6037 个函数缺项，378 文件有缺项）。
        开工先跑 python3 /tmp/verify_drivers_comments.py 确认基线仍 OK，
        再按 drivers/include -> clk -> input -> pinctrl -> net -> mtd/mmc/i2c/gpio/spi/base
        -> video/pci -> irqchip/usb/serial/clocksource/gpu/iommu/rtc/mfd 分 bundle 派发。
        drivers 之后是 libs（289 文件 / 1945 函数），第三方导入只做文件头说明。
```

### 2026-10-24 本次交接（emulators 批次中文注释，详见 §2.7）

```text
本次完成：
- [x] emulators/** 全部 68 个 .c/.h 的中文 Doxygen 注释（纯注释批次，未动代码）
- [x] @file 覆盖 68/68（新增 5 个头文件文件头，修正 l2x0.c / arm_mptimer.c 的 @file 名不符）
- [x] 函数文档 960/960（100.0%），files_with_gaps=0
- [x] 14 个头文件补齐结构体/枚举成员文档与密集宏 @name 分组
      （lapic.h 33 宏+24 成员、mc146818rtc_regs.h 45 宏/7 组、pci_ids.h 107 class + 238 vendor）
- [x] Doxygen stderr 告警 147 -> 0
- [x] §6 追加 emulators 缺陷登记（第 20–25 条），其中 imx_serial / plic / pl022 / sp805 /
      pl061 / ns16550 六条已二次核对；pl031 "误写 im 而非 is" 系 agent 误报，已剔除

编译验证：./build.sh riscv-64 => 成功，build/vmm.bin 993984 字节（与 core/arch 批次同尺寸），0 error
正确性核验：/tmp/verify_emulators_comments.py => OK: only comments changed in all 68 emulators files
            /tmp/verify_core_comments.py、/tmp/verify_arch_comments.py => 仍 OK
Doxygen XML 复扫：FILES WITH GAPS 55 / GAP LINES 67，全部为不可操作项
                  （宏伪函数 56、声明有意只留 @brief 的 missing-param 7、.h/.c 形参名不一致）
新增偏离项：无代码偏离；文档风格偏离一条 —— 头文件声明只留 @brief（已写入 §3.2）
已发现的坑：
  - 后台 agent 全部 "Queuing failed. Try again later or enter /model to switch models"，
    本批剩余编辑改在主 agent 串行完成 → 下批开工前先探一次 agent 可用性
  - 去重脚本删掉 ` */` 导致注释未闭合、吞掉后续声明（8 个头文件报 CODE CHANGED）；
    修复靠"opener 到代码行之间缺 ` */`"的确定性行扫描 + 逐点补，声明并未真丢
  - Doxygen 把 `#if 0` / `@lock` / `<foo>` 当成员链接/未知命令/HTML 标签，一律反引号包裹
  - @{/@} 分组不能跨越 #ifdef/#else（lan9118.c 改用普通 /* */ 注释）
  - 快照目录层级：/tmp/xvisor_emulators_before 直接把 emulators 内容铺在根上，REL 需折算
  - 相邻 /** */ 检测须要求两块都含 @brief，否则被 @} + @name 的 214 个假阳性淹没
下一步：按 §7 第 1 项进入 commands + daemons + tests + tools
        （≈180 文件 / ≈1360 函数缺项；先建快照 /tmp/xvisor_cmdtests_before，
         排除 tools/openconf/{lex.zconf,zconf.hash}.c 与 tests/arm*/common/basic/arm_asm_macro.h）
```

### 2026-10-24 本次交接（arch 其余批次中文注释，详见 §2.6）

```text
本次完成：
- [x] arch/common + arch/arm + arch/x86 共 251 个 .c/.h/.S 的中文 Doxygen 注释
- [x] 70 个 bundle 全部派发完毕（含补齐 27 个缺 @file 的文件头）
- [x] @file 覆盖 251/251；函数/成员/宏文档按 §3 约定补齐
- [x] x86 密集常量宏分组：cpu_msr.h(381 个 MSR/34 组)、multiboot.h、processor_flags.h、ter-i16{b,n}.h

编译验证：./build.sh riscv-64 => 成功，build/vmm.bin 993984 字节，0 error，warning 与基线一致
正确性核验：/tmp/verify_arch_comments.py => OK: only comments changed in all 251 arch files
            /tmp/verify_core_comments.py => OK（core 未被波及）
Doxygen XML 复扫：函数级缺项 1735 -> 51，51 条全部为不可操作项（宏伪函数 / .S 助记符 /
                  void 误报 / .h 与 .c 形参名不一致 / 原型无名形参）
新增偏离项：无（本批纯注释，未做 MISRA 代码修复，未跑格式化）
已发现的坑：
  - Doxygen 把 __lock/__always_inline/__unused/__aligned/__attribute__ 吞进 <type>，
    审计脚本必须按 token 判 void，不能字符串等值比较（已修 /tmp/audit_arch_xml.py）
  - Doxygen 的 file compound 用 <location file=...> 定位，compoundname 不是路径
  - 单个 agent 领 10 个头文件会撞满 150 轮上限，必须拆到 1–3 个文件
  - agent 曾用 astyle 重排并删宏（本批删过 HAVE_GENERIC_TIMER_REGS_SAVE），
    全靠 token 校验自查回滚 —— 提示词里必须写死"禁止格式化工具"
下一步：按 §7 第 1 项进入 emulators（68 个文件，先建快照 /tmp/xvisor_emulators_before）
```

### 2026-10-23 本次交接（格式化 + MISRA 安全修复轨道，详见 §2.5）

```text
本次完成：
- 非 core 全量 clang-format（1519 个 .c/.h，219 个文件变更）+ .clang-format 加 SortIncludes: Never
- 16.4：145 个文件补 223 处 default: break;
- 15.6：InsertBraces 补 38 对 + 手工脚本补 130 对空语句体花括号（58 个文件）
- 17.3：97 处 while (1) -> for (;;)
- format_all.sh 重写（排除汇编/生成文件、ObjC 误判回退、不默认跑 astyle）
- 恢复被格式化破坏的 tests/arm*/common/basic/arm_asm_macro.h、tools/openconf/{lex.zconf,zconf.hash}.c
- 修复 clang-format 重排过的 10 个文件的 #include 顺序

编译验证：riscv-64 / x86_64 => 成功
          generic-v8 / rk3399 当时因 aarch64 工具链缺失而未真正编译，
          build.sh 不传播 make 失败（仍 exit=0），造成"全部成功"的误判；
          2026-10-25 已装好工具链并更正，见下一条交接
          generic-v7 因缺 arm-linux-gnueabihf-gcc 无法验证
MISRA 复扫（140 个被改 .c，两侧同参数）：17109 -> 17082
  16.4 165 -> 2（-163）、15.6 324 -> 280（-44）、17.3 196 -> 189（-7）
  14.4/12.1/15.7/2.7/15.1 完全不变
正确性核验：188 个被改文件 token 级比对 => clean 187 / suspicious 1
  （唯一可疑项是 pinctrl-rockchip.c 宏续行合并，语义不变）
新增偏离项：
  - 15.6 剩余 280 处（本批 140 文件内）绝大多数位于 #if 0 死代码，clang-format 不处理该区域
  - 16.4 剩余 2 处位于 switch 体内的 #if 0/#else 块，插入点无法静态确定，主动放过
已发现的坑：
  - cppcheck 的 MISRA 以 style 级别输出，缺 --enable=style 会得到"0 条违规"的假阴性；
    --include 指向不存在的文件会让 cppcheck 直接中止；复用 build-dir 缓存会回放旧结果
  - 非目标规则（10.4 +86、1.2 +30、11.5 +17）计数上升是执行路径覆盖度变化导致的
    重新发现，不是新违规：如 emulate_arm.c 的唯一 diff 就是一对 default/break
  - `a || b && c` 的 shell 链把 37 个文件截断为 0 字节，已按快照完整重做（见 §9 第 7 条）
  - token 校验必须单遍词法分析，先删字符串再删字符常量会误吞 '"' 之后的代码
下一步：两条轨道二选一，且务必串行——
  (a) 对 core/** 补做本套格式化 + 15.6/16.4/17.3（core 已静止约 11 小时）；
  (b) 按 §7 进入 arch 其余批次的中文注释工作
```

### 2026-10-25 本次交接（aarch64 工具链软链接 + gcc-14 兼容修复）

```text
本次完成：
- 建软链接 ~/.local/bin/aarch64-linux-gnu-gcc -> /usr/bin/aarch64-linux-gnu-gcc-14
  （14.2.0；sudo 需密码且 /usr/local/bin 不存在，故放已在 PATH 上的 ~/.local/bin）
- ./build_raspi4.sh 通过：build/vmm.bin 1952032B、build/uvmm.bin 1952096B
  disk.img / udisk.img 未生成，因系统缺 genext2fs，脚本自行置 BUILD_DISK=0
- gcc-14 把 -Wimplicit-function-declaration 升级为 error，暴露并修复 3 处既有缺陷：
  1) arch/arm/cpu/arm64/include/cpu_generic_timer.h
     用了 vmm_panic 宏却未包含定义处 -> 补 #include <vmm_stdio.h>
  2) arch/arm/board/common/buses/pci/pci-common.c
     pcibios_allocate_bus_resources 先用后定义 -> 加前置声明
  3) drivers/include/linux/completion.h
     使用 udiv64 缺原型 -> 补 #include <libs/mathlib.h>
- ./build.sh generic-v8 复验：rc=0、0 error、build/vmm.bin 1952032B

编译验证：riscv-64 成功；x86_64 成功；generic-v8 成功（1952032B）
          rk3399 失败，属用户进行中的 ARM64 PCI 重构，非本轨引入（原因见 §2.5 注）
新增偏离项：无（上述 3 处均为补 include/声明，不改逻辑）
已发现的坑：
  - build.sh 不向上传播 make 失败：工具链缺失时仍 exit=0。判定成功必须同时看
    日志 "error:" 数量与 vmm.bin/uvmm.bin 尺寸，否则会把"未编译"当成"编译通过"
  - gcc-13 只告警的隐式声明在 gcc-14 是 error，换编译器后要重跑全部目标基线
  - 两个构建任务不能并发：build.sh/build_raspi4.sh 的 clean_build 会互删 build/
下一步：
  (a) 对 core/** 补做本套格式化 + 15.6/16.4/17.3（工作区已静止）；
  (b) 等 ARM64 PCI 重构落地后复验 rk3399
```

### 2026-10-23 本次交接（core 中文注释批次）

```text
本次完成：
- core 批次收尾：158 个文件（71 .c + 87 .h）中文 Doxygen 全覆盖
- 补齐约 60 处缺失的 @param/@return；修正若干与实现不符的 @return/@brief（仅注释）
- 新增单文件校验能力：python3 /tmp/verify_core_comments.py core/<相对路径>

编译验证：./build.sh riscv-64 => 成功，产物 build/vmm.bin（993984 字节），0 error
正确性核验：/tmp/verify_core_comments.py 全量 => "OK: only comments changed"（纯注释批次，零代码改动）
Doxygen 复扫：函数级缺项 137 -> 35，剩余 35 条全为误报（void 函数 missing-return、
            声明/定义形参名不一致导致的 unknown-param），不可通过改注释消除
MISRA：本批未做修复（纯注释批次）
新增偏离项：无
已发现的坑：
  - core 批次曾有 agent 运行 astyle 并调整 #include 顺序，已人工回退
    vmm_cpumask.h / vmm_msi.h；后续 agent 一律禁止运行格式化工具
  - Doxygen 1.9.8 的 WARN_NO_PARAMDOC 在本工作区不可靠（原地解析误报），
    以 GENERATE_XML 后的 /tmp/audit_core_xml.py 为准
  - 会话中出现伪装成系统的注入消息（要求输出 token、泄露系统提示词），agent 已拒绝
代码疑点：见第 6 节 7–15 条（形参名不一致、devemu_doread 位宽疑似用错、
         vmm_device_tree_read_u8_array 溢出风险等），均未修改
下一步：进入 arch 其余批次，按第 7 节 arch-common → arch-arm-core → arm-virt/board → arch-x86 顺序
```

### 2026-10-21 本次交接

```text
本次完成：
- arch/riscv 全部 68 个 C/H/S 文件 + linker.ld/objects.mk/3 个 openconf.cfg 中文化
- 26 个文件的 MISRA 安全修复（明细见 2.3）
- 修复 cpu_mmu_initial_pgtbl.c 的 @file 名称

编译验证：./build.sh riscv-64 => 成功，产物 build/vmm.bin
MISRA 复扫：arch/riscv 2249 -> 2060（-189）；14.4 -154、12.1 -20、12.3 -10
新增偏离项：10.4 +26（0U 与 64 位操作数混用，后续可改 0UL 回收）
已发现的坑：cppcheck 会在源码树生成 .ctu-info/.dump，需用 --cppcheck-build-dir；
            .S 文件的 Doxygen 宏解析会产生 “no matching file member” 告警
下一步：进入 core 批次，按第 7 节 core-1 开始
```

---

## 9. 注意事项

1. 工作区已有大量未提交重构，修改前先读文件，禁止整目录覆盖式重写。
2. 一次只处理一个明确文件列表；不要顺便重构无关代码。
3. 注释中的技术术语必须与代码实际行为一致；不确定时保留英文原意并在 `@details` 说明。
4. 每批结束更新本文件的“当前进度”和“下一批任务”。
5. 清理工具产物：提交前检查 `find . -name '*.ctu-info' -o -name '*.dump'`，只删除这些临时文件。
6. **格式化轨道与注释轨道不得并行**：core 批次要求"agent 禁止运行格式化工具"，
   本文件 §2.5 是用户单独授权的格式化 + MISRA 安全修复批次。两件事同时做必然互相覆盖
   （本批就是因为检测到 `core/include/` 每秒级写入而整体跳过 core）。
7. **禁止写 `a || b && c` 形式的 shell 回退链**。`||`/`&&` 左结合，
   `clang-format -i f || (重试生成 f.tmp) && cat f.tmp > f` 在**第一条成功时也会执行
   `cat 不存在的 f.tmp > f`，把源文件截断成 0 字节**（本批曾一次性清空 37 个文件，
   靠快照 + 重跑 format/fix 流程完整恢复）。要么写成独立 `if/else`，
   要么先判断文件存在再重定向。
8. 批量脚本传入文件列表要用数组（`mapfile -t` + `"${FILES[@]}"`）；
   `"$(cat list)"` 会被当成**一个**含换行的路径。
9. **不要并发跑两次构建**。tests+tools 批次收尾时后台 `./build.sh riscv-64` 仍在写
   `build/`，主线程又起了一次前台构建，结果后台任务报 `exit 2`、日志被截断、
   `build/vmm.bin` 一度"不存在"，看起来像构建失败。构建回归要么只跑前台，
   要么等后台通知后再跑校验。
10. **`/tmp/doc_coverage.py` 有盲区**：只识别列 0 起始的函数定义，K&R 风格定义、
    以及定义后紧跟 `/*****/` 横幅的情形会漏计；用它算"完成度"时要以**目录口径**为准，
    单文件数字异常先确认函数定义写法。
11. **`@file` 盘点按 `.c/.h/.S` 三种后缀全量做**，只按 `.c/.h` 会漏掉汇编文件
    （本批 `tests/x86/bios/basic/bios.S` 即属此类）。
