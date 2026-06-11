# SCPS Gateway (DPDK Multi-Threading)

SCPS协议网络网关，基于DPDK的高性能数据转发实现。

## 快速开始

### 编译

```bash
# 编译source
cd source
make clean && make IPV4_PASSTHROUGH=0 MCORE=0

# 编译apps
cd ../apps
make clean && make IPV4_PASSTHROUGH=0 MCORE=0
```

### 运行

```bash
cd apps/build/app
sudo ./gateway --no-pci \
  --vdev=net_af_packet0,iface=tap0 \
  --vdev=net_af_packet1,iface=tap1 \
  -- -p 3 --multi-tp-workers=3
```

---

## 编译参数

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `IPV4_PASSTHROUGH` | 1 | 0=走SCPS协议栈, 1=IPv4直通 |
| `MCORE` | 0 | 0=不绑定CPU, 1=启用多核绑定 |
| `RIZHI` | 0 | 0=最小日志, 1=详细日志 |

常用组合：

```bash
# 开发测试
make IPV4_PASSTHROUGH=0

# 生产环境（高性能）
make IPV4_PASSTHROUGH=0 MCORE=1

# 调试模式
make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1
```

---

## 架构

### 多线程模型

- **RX线程**：接收数据包并分发到worker
- **TX线程**：统一发送数据包
- **Worker线程**：处理协议逻辑（可配置数量）

### 关键特性

- ✅ 基于DPDK的高性能包处理
- ✅ 多线程并行处理（flow亲和性）
- ✅ 每个worker独立的协议栈上下文
- ✅ 可选的CPU核心绑定（MCORE）
- ✅ SCPS协议支持

---

## 文档

### 快速参考

位于 `.kiro/steering/references/`：
- **multi-threading-architecture.md** - 多线程架构
- **gateway-flow.md** - Gateway流程
- **troubleshooting-guide.md** - 故障排查

### 详细文档

位于 `docs/` 目录：

**架构**：
- `docs/architecture/multi-threading.md` - 多线程详细架构
- `docs/architecture/gateway-flow.md` - Gateway详细流程

**故障排查**：
- `docs/troubleshooting/segfault-and-crash.md` - Segfault分析
- `docs/troubleshooting/log-system.md` - 日志系统

**开发指南**：
- `docs/development/mcore-guide.md` - MCORE使用指南

---

## 目录结构

```
scps-dpdk-auto424xiugai/
├── apps/           # 应用程序（gateway入口）
├── source/         # 核心协议实现
├── include/        # 头文件
├── FP/             # 功能协议
├── utils/          # 工具程序
├── docs/           # 详细文档
│   ├── architecture/
│   ├── troubleshooting/
│   ├── development/
│   └── implementation/
└── .kiro/          # Kiro配置和记忆系统
    ├── steering/   # 自动加载的项目知识
    └── hooks/      # 自动化钩子
```

---

## 开发日志

完整的开发活动记录在 `DEVELOPMENT_LOG.md`

---

## 许可证

[项目许可证信息]

---

## 贡献

[贡献指南]
