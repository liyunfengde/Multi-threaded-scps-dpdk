# 多线程架构快速参考

## 线程模型

- **RX线程（CPU 0）**：收包、解析、分发
- **TX线程（CPU 1）**：统一发送
- **Worker线程（CPU 2+）**：处理协议逻辑

启用条件：`--multi-tp-workers=N`

---

## 核心概念

### 上下文隔离

每个worker拥有独立的`scps_runtime_context`：
- 独立的TCP/UDP socket链
- 独立的route链和interface链
- 独立的调度器和定时器

### Flow亲和性

双向flow归一化为同一key → 由同一worker处理 → 避免竞态

### 深拷贝机制

```
模板runtime（初始化一次）
  ↓ 深拷贝
Worker runtime（每个worker一份）
  ↓ 重映射所有指针
完全独立的上下文
```

---

## 数据流

**RX路径**：物理端口 → RX线程 → worker.rx_ring → Worker → legacy协议栈

**TX路径**：Worker → tx_ring → TX线程 → 物理端口

---

## 关键文件

- `source/multi_tp_runtime.c` - runtime管理
- `source/multi_tp_legacy_bridge.c` - legacy桥接
- `apps/gateway.c` - main入口

详细文档：`docs/architecture/multi-threading.md`
