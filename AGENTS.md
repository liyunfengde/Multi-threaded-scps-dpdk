# SCPS Gateway — Cursor Agent 指南

本文件是 Cursor Agent 的项目入口。Kiro 配置（`.kiro/`）只读参考，不在此重复维护。

## 启动顺序

1. **全局规范**（每次会话优先遵守，按路径回退顺序读取）

   每个文件先尝试相对路径，不存在时再读绝对路径：

   | 规范 | 优先（相对） | 回退（绝对） |
   |------|--------------|--------------|
   | 改码前确认协议 | `~/.kiro/steering/code-modification-protocol.md` | `C:\Users\p'c\.kiro\steering\code-modification-protocol.md` |
   | 文档与开发日志纪律 | `~/.kiro/steering/development-log-rules.md` | `C:\Users\p'c\.kiro\steering\development-log-rules.md` |

2. **项目上下文**（需要了解项目时读取）
   - `.kiro/steering/00-project-overview.md` — 项目概览
   - `.kiro/steering/01-architecture-knowledge.md` — 架构知识
   - `.kiro/steering/02-key-findings.md` — 关键发现与已知问题

3. **模块指南**（编辑对应文件前读取，由 `.cursor/rules/` 按 globs 触发）
   - `.kiro/steering/modules/gateway-guide.md`
   - `.kiro/steering/modules/scps-protocol.md`
   - `.kiro/steering/modules/dpdk-integration.md`

4. **详细文档**（深入理解时读取，`docs/` 为项目记忆正式载体）
   - 导航：`docs/README.md`
   - 架构：`docs/architecture/`
   - 排障：`docs/troubleshooting/`
   - 开发：`docs/development/`
   - 实现：`docs/implementation/`

## 写入规则

| 内容类型 | 写入位置 | 禁止 |
|----------|----------|------|
| 会话时间线 | `DEVELOPMENT_LOG.md` | — |
| 架构理解 | `docs/architecture/` 已有文件 | 新建顶层目录 |
| 问题与修复 | `docs/troubleshooting/` 已有文件 | 根目录 `XXX_ANALYSIS.md` |
| 开发操作 | `docs/development/` 已有文件 | 未经要求新建 MD |
| 实现细节 | `docs/implementation/` 已有文件 | 修改 `docs/` 目录结构 |
| Kiro 记忆 | `.kiro/` | **禁止 Cursor 修改** |

## 文档归档映射

- 架构相关 → `docs/architecture/`
- 故障排查 → `docs/troubleshooting/`
- 开发指南 → `docs/development/`
- 实现细节 → `docs/implementation/`

## 相关配置

- Cursor 规则：`.cursor/rules/`
- Cursor 钩子：`.cursor/hooks.json`（对话结束时自动记录）
- Kiro 配置：`.kiro/`（只读，由 Kiro 维护）
- 开发日志：`DEVELOPMENT_LOG.md`
