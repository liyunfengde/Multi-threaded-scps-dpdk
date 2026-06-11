# Gateway 主流程

## main() 入口

```
main()
  ├─ dpdk_init()                    # DPDK初始化
  ├─ multi_tp_is_requested()?       # 检查是否启用multi-TP
  │
  ├─ YES → multi-TP模式
  │   ├─ signal(SIGINT/SIGTERM)    # 注册信号处理器
  │   ├─ multi_tp_runtime_init()   # 初始化runtime结构
  │   ├─ multi_tp_runtime_start()  # 启动多线程系统
  │   ├─ while (!stop) sleep(1)    # 主线程保活
  │   └─ multi_tp_runtime_destroy()# 清理资源
  │
  └─ NO → 传统模式
      └─ init_gateway()             # 单线程网关
```

---

## multi_tp_runtime_start() 详细流程

```
1. multi_tp_legacy_bridge_init()
   └─ pthread_once
      └─ 初始化模板runtime（只执行一次）

2. multi_tp_legacy_bridge_prepare_worker()
   ├─ 深拷贝模板runtime
   ├─ 克隆route链
   ├─ 克隆interface链
   ├─ 克隆route socket
   └─ 重映射所有指针

3. pthread_create(tx_thread)        # CPU 1
4. pthread_create(worker[i])        # CPU 2-4
5. pthread_create(rx_thread)        # CPU 0
6. multi_tp_broadcast_ctrl(INIT)    # 广播初始化
```

---

## 线程主循环

### RX线程

```c
while (!stop) {
    rte_eth_rx_burst()              // 批量收包
    multi_tp_ingress_from_mbuf()    // mbuf转ingress包
    multi_tp_dispatch_packet()      // 分发到worker
}
```

### Worker线程

```c
while (!stop) {
    multi_tp_worker_poll_ctrl()     // 处理控制消息
    rte_ring_dequeue(rx_ring)       // 取包
    multi_tp_worker_handle_packet() // 处理包
    // 空闲时
    multi_tp_legacy_bridge_run_maintenance()
}
```

### TX线程

```c
while (!stop) {
    rte_ring_dequeue(tx_ring)       // 取发送描述符
    rte_pktmbuf_alloc()             // 申请mbuf
    rte_memcpy()                    // 复制数据
    rte_eth_tx_burst()              // 发包
}
```

---

## 信号处理

```c
multi_tp_signal_handler(SIGINT/SIGTERM)
  ↓
multi_tp_runtime_stop()
  ├─ runtime->stop_requested = 1
  └─ multi_tp_broadcast_ctrl(STOP)  // 广播停止消息
```

各线程检测到`stop_requested == 1`后退出循环。

---

## 资源清理

```
multi_tp_runtime_destroy()
  ├─ pthread_join(rx_thread)        # 等待RX线程
  ├─ pthread_join(tx_thread)        # 等待TX线程
  ├─ pthread_join(worker[i])        # 等待所有worker
  ├─ multi_tp_legacy_bridge_release_worker()
  │   ├─ 释放tp/udp socket链
  │   ├─ 释放route socket
  │   ├─ 释放interface链
  │   ├─ 释放route链
  │   └─ my_free(legacy_runtime)
  ├─ multi_tp_drain_worker_rings()  # 清空rx/ctrl ring
  ├─ multi_tp_drain_tx_ring()       # 清空tx ring
  ├─ rte_ring_free()                # 释放所有ring
  └─ multi_tp_dump_stats()          # 打印统计
```

---

## 关键数据流

**接收路径**：
```
物理端口 → RX线程 → mbuf转换 → flow哈希 → 
worker.rx_ring → Worker线程 → legacy协议栈
```

**发送路径**：
```
Worker线程 → enqueue_tx → tx_ring → 
TX线程 → rte_eth_tx_burst → 物理端口
```

**控制路径**：
```
main/signal → broadcast_ctrl → worker.ctrl_ring → 
Worker线程 → 处理控制消息
```
