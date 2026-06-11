# 开发日志

此文件记录项目的所有开发活动，按时间顺序自动追加。

---

## 2026-06-08 16:00 - 建立项目记忆系统和开发日志机制

**任务**：为SCPS Gateway项目建立完整的记忆系统和自动化开发日志

**实施内容**：
1. 创建全局Steering规则
   - 代码修改协议：修改前复述理解并确认
   - 开发日志规则：自动记录所有开发活动

2. 创建项目记忆系统（分层Steering）
   - 00-project-overview.md：项目基本信息和目录结构
   - 01-architecture-knowledge.md：架构组件和调用关系
   - 02-key-findings.md：已解决问题和已知机制
   - 03-conversation-history.md：对话历史总结
   
3. 创建模块级指南（条件加载）
   - gateway-guide.md：Gateway主程序指南
   - scps-protocol.md：SCPS协议模块指南
   - dpdk-integration.md：DPDK集成指南

4. 配置自动化Hook
   - auto-conversation-summary.json：agentStop时自动总结

**效果**：
- 建立了完整的项目知识库
- 实现了自动化的记忆和日志系统
- 编辑不同文件时会自动加载对应模块指南
- 每次对话结束会自动总结重要内容

**文件**：
- ~/.kiro/steering/code-modification-protocol.md
- ~/.kiro/steering/development-log-rules.md
- .kiro/steering/00-project-overview.md
- .kiro/steering/01-architecture-knowledge.md
- .kiro/steering/02-key-findings.md
- .kiro/steering/03-conversation-history.md
- .kiro/steering/modules/*.md
- .kiro/hooks/auto-conversation-summary.json
- DEVELOPMENT_LOG.md（本文件）

---

---

## 2026-06-08 20:45 - 完成文档整合重组

**任务**：整合根目录零散MD文档，建立清晰的文档结构

**执行内容**：
1. 创建docs目录结构
   - docs/architecture/ - 架构相关文档
   - docs/troubleshooting/ - 故障排查文档
   - docs/development/ - 开发指南文档
   - docs/implementation/ - 实现细节文档

2. 整合文档内容
   - Segfault分析 → docs/troubleshooting/segfault-and-crash.md
   - 多线程架构 → docs/architecture/multi-threading.md
   - Gateway流程 → docs/architecture/gateway-flow.md
   - 日志系统 → docs/troubleshooting/log-system.md
   - MCORE指南 → docs/development/mcore-guide.md

3. 创建steering references（精简快速参考）
   - .kiro/steering/references/multi-threading-architecture.md
   - .kiro/steering/references/gateway-flow.md
   - .kiro/steering/references/troubleshooting-guide.md
   - .kiro/steering/references/index.md

4. 清理根目录
   - 删除14个已整合的旧MD文件
   - 创建新的README.md
   - 保留DEVELOPMENT_LOG.md

**清理的文件**：
- CPU_AFFINITY_CHANGES.md
- CPU_LOG_EXPLANATION.md
- CRASH_CALL_CHAIN_ANALYSIS.md
- GATEWAY_MAIN_FUNCTION_FLOW.md
- LOG_CONTROL_SUMMARY.md
- LOG_LIMIT_ANALYSIS.md
- MCORE_IMPLEMENTATION_SUMMARY.md
- MCORE_QUICK_REFERENCE.md
- MCORE_USAGE.md
- SEGFAULT_ROOT_CAUSE_ANALYSIS.md
- RIZHI_LOG_CONTROL.md
- 三个日志限制的详细内容.md
- 日志限制快速参考.md
- MULTI_TP_ARCHITECTURE.md

**最终结构**：
```
根目录：
├── README.md（新建）
├── DEVELOPMENT_LOG.md（保留）
├── docs/（新建完整文档目录）
└── .kiro/steering/references/（新建快速参考）
```

**效果**：
- 根目录清爽，只有README和开发日志
- 完整文档统一在docs/目录
- 快速参考在steering自动加载
- 文档结构清晰易于维护

**文件统计**：
- 删除：14个旧MD
- 新建：9个整合后的文档
- 根目录MD：从15+个减少到2个

## 2026-06-09 - 建立 Cursor Agent 配置

**问题/任务**：参考 Kiro 配置（.kiro/ 只读）和全局规范（~/.kiro/steering/），为 Cursor 建立项目级 Agent 配置

**原因/分析**：
- Kiro 与 Cursor 需并行运行，各自维护记忆写入目标
- 全局规范使用绝对路径引用，模块规则用 globs 指向 .kiro/steering/modules/

**解决/结论**：
- 新建 AGENTS.md 作为 Cursor 入口
- 新建 .cursor/rules/（00-global、01-project-memory、10/11/12 模块规则）
- 新建 .cursor/hooks.json（stop 时写 DEVELOPMENT_LOG + 提示更新 docs/）
- 更新 docs/README.md 补充 Cursor/Kiro 分工说明

**文件**：
- AGENTS.md
- .cursor/rules/*.mdc
- .cursor/hooks.json
- docs/README.md

---

## 2026-06-09 - 修复 TLS 内存宏导出与 cluster_id 命名冲突

**任务**：排查并修复与 sys_memory / cluster_id 编译错误同类的 TLS 接入问题

**原因/分析**：
- `sys_memory` 等宏仅定义在 buffer.c，其它 .c 无法解析符号
- `#define cluster_id` 与 `mbcluster.cluster_id` 成员同名，宏展开破坏 `cluster->cluster_id`
- tp.c 残留 `extern clust_mem_map` 与宏模式冲突
- multi_tp_legacy_bridge.c / scps_runtime_context.c 访问 `runtime->sys_memory` 须先 #undef 宏

**解决/结论**：
- 在 scps_runtime_context.h 末尾统一导出 `sys_memory` / `clust_mem_map` / `cluster_id_counter` 宏
- buffer.c 仅保留 `_sys_memory_global` 等回退全局；计数器改用 `cluster_id_counter`
- 补充 #undef、去除过时 extern、tp_outseq.c 增加头文件包含

**文件**：
- source/scps_runtime_context.h
- source/scps_runtime_context.c
- source/buffer.c
- source/buffer.h
- source/multi_tp_legacy_bridge.c
- source/tp.c
- source/tp_outseq.c

---

## 2026-06-09 - 修复 multi-TP 启动时默认路由创建失败

**现象**：`rt_alloc.c:65 route_sock == -1`，随后 `Error on creating default routes I/II`

**调用链**：`multi_tp_legacy_do_init_once()` 绑定模板 TLS → `scps_Init()` → `init_default_routes()` → `route_create_default()` → `scps_socket(SOCK_ROUTE)` → `tp_Common()` → `alloc_mbuff()` 失败 → 返回 -1

**根因**：模板 `g_multi_tp_legacy_template_runtime.sys_memory` 仅 memset 为 0，未调用 `init_sys_memory()`；TLS 宏使分配落到空内存池。

**修复**：在 `scps_Init()` 前对模板 runtime 调用 `init_sys_memory` / `init_clust_mem_map`；修正 `scps_globalr.c` 中 `other_route` 赋值括号错误；改进 `rt_alloc.c` 报错文案。
