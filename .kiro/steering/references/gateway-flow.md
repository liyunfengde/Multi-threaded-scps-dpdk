# Gateway流程快速参考

## 启动流程

```
main()
  → dpdk_init()
  → multi_tp_is_requested()?
     ├─ YES → multi-TP模式
     │   ├─ multi_tp_runtime_init()
     │   ├─ multi_tp_runtime_start()
     │   │   ├─ 初始化模板runtime
     │   │   ├─ 为每个worker克隆
     │   │   ├─ 启动TX/Worker/RX线程
     │   │   └─ 广播INIT消息
     │   ├─ while (!stop) sleep(1)
     │   └─ multi_tp_runtime_destroy()
     └─ NO → init_gateway()
```

---

## 线程主循环

**RX**：收包 → 解析 → 分发到worker

**Worker**：处理控制消息 → 取包 → 处理 → 空闲维护

**TX**：取发送描述符 → 申请mbuf → 复制 → 发包

---

## 信号处理

SIGINT/SIGTERM → 设置stop标志 → 广播STOP → 各线程退出

---

## 资源清理

等待所有线程 → 释放worker runtime → 清空rings → 释放rings → 打印统计

详细文档：`docs/architecture/gateway-flow.md`
