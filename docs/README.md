# 文档目录

本目录包含SCPS Gateway项目的详细技术文档。

## 目录结构

```
docs/
├── architecture/      # 架构设计文档
├── troubleshooting/   # 故障排查文档
├── development/       # 开发指南文档
└── implementation/    # 实现细节文档
```

---

## architecture/ - 架构设计

### multi-threading.md
多线程架构详细说明：
- 线程模型（RX/TX/Worker）
- 核心数据流（接收/发送路径）
- 关键数据结构
- 上下文隔离机制
- 指针重映射详解

### gateway-flow.md
Gateway主流程详细说明：
- main()函数流程
- multi_tp_runtime_start()详细流程
- 线程主循环逻辑
- 信号处理机制
- 资源清理流程

---

## troubleshooting/ - 故障排查

### segfault-and-crash.md
Segfault问题详细分析：
- 崩溃点定位
- 完整调用链
- 竞态条件时序分析
- TLS解决方案详解

### log-system.md
日志系统详细说明：
- RIZHI宏控制（编译时）
- 静态计数器限制（运行时）
- 日志使用建议
- 日志对比表

---

## development/ - 开发指南

### mcore-guide.md
MCORE多核绑定完整指南：
- 快速使用方法
- CPU分配方案
- 验证方法
- 性能优势
- 使用建议
- 参数组合

---

## implementation/ - 实现细节

（待补充）

计划添加的文档：
- log-control.md - 日志控制实现细节
- buffer-management.md - 内存管理实现
- dpdk-integration.md - DPDK集成细节

---

## 快速查阅

如果您需要快速参考，请查看 `.kiro/steering/references/` 目录：
- 精简的架构参考
- 快速故障排查指南
- 核心流程速查

详细内容请查看本目录下的完整文档。

---

## 文档维护

### 归档规则

新的分析和发现会自动归档到对应的文档：
- 架构相关 → `architecture/`
- 故障排查 → `troubleshooting/`
- 开发指南 → `development/`
- 实现细节 → `implementation/`

### 更新方式

1. **手动更新**：直接编辑对应的MD文件
2. **自动追加**：重要内容会通过AI自动追加
3. **版本控制**：所有文档纳入Git版本管理

---

## 相关资源

- **项目README**：`../README.md`
- **开发日志**：`../DEVELOPMENT_LOG.md`
- **Steering记忆**：`../.kiro/steering/`
- **快速参考**：`../.kiro/steering/references/`
- **Cursor Agent 入口**：../AGENTS.md
- **Cursor 规则**：../.cursor/rules/

### Cursor 与 Kiro 分工

| 系统 | 配置位置 | 写入 |
|------|----------|------|
| Cursor | AGENTS.md、.cursor/rules/、.cursor/hooks.json | DEVELOPMENT_LOG.md、docs/ |
| Kiro | .kiro/steering/、.kiro/hooks/ | 由 Kiro 维护，Cursor 不修改 |

