# 多线程架构

## 线程模型

```
main() 主进程
  ↓
├─ RX 线程（CPU 0）      - 收包并分发
├─ TX 线程（CPU 1）      - 统一发送
├─ Worker 0（CPU 2）     - 处理协议逻辑
├─ Worker 1（CPU 3）     - 处理协议逻辑
└─ Worker 2（CPU 4）     - 处理协议逻辑
```

**启用条件**：`--multi-tp-workers=N`

---

## 核心数据流

### 接收路径（RX → Worker）

```
物理端口
  ↓ rte_eth_rx_burst
RX线程
  ↓ multi_tp_ingress_from_mbuf（解析L2/L3/L4）
  ↓ multi_tp_normalize_key（归一化flow key）
  ↓ multi_tp_hash_key（计算哈希）
  ↓ hash % worker_count（选择worker）
  ↓ rte_ring_enqueue(worker->rx_ring)
Worker线程
  ↓ rte_ring_dequeue(rx_ring)
  ↓ multi_tp_worker_handle_packet
  ↓ multi_tp_legacy_bridge_handle_packet
  ↓ tp_Handler / udp_Handler
处理完成
```

### 发送路径（Worker → TX）

```
Worker线程
  ↓ enqueue_tx_copy/owned/owned_at
  ↓ rte_ring_enqueue(tx_ring)
TX线程
  ↓ rte_ring_dequeue(tx_ring)
  ↓ rte_pktmbuf_alloc
  ↓ rte_memcpy
  ↓ rte_eth_tx_burst
物理端口
```

---

## 关键数据结构

### multi_tp_runtime

管理整个运行时系统：

```c
typedef struct multi_tp_runtime {
    unsigned worker_count;           // worker数量
    volatile int stop_requested;     // 停止标志
    uint64_t config_generation;      // 配置版本
    struct rte_ring *tx_ring;        // 全局TX ring
    pthread_t rx_thread;             // RX线程句柄
    pthread_t tx_thread;             // TX线程句柄
    multi_tp_worker_ctx workers[16]; // worker数组
} multi_tp_runtime;
```

### multi_tp_worker_ctx

每个worker的私有上下文：

```c
typedef struct multi_tp_worker_ctx {
    unsigned worker_id;              // worker编号
    void *legacy_runtime;            // 私有scps_runtime_context
    struct rte_ring *rx_ring;        // 接收ring
    struct rte_ring *ctrl_ring;      // 控制ring
    struct rte_ring *tx_ring;        // 发送ring（共享）
    pthread_t thread;                // 线程句柄
    volatile uint64_t rx_packets;    // 统计
    multi_tp_proto_ctx proto_ctx;    // 协议上下文
} multi_tp_worker_ctx;
```

### scps_runtime_context

Worker私有的完整协议栈状态：

```c
typedef struct scps_runtime_context {
    struct _scheduler scheduler;     // 调度器
    tp_Socket *tp_allsocs;           // TCP socket链
    udp_Socket *udp_allsocs;         // UDP socket链
    route *route_list_head;          // 路由链
    struct _interface *sock_interface;
    GW_ifs gw_ifs;                   // 网关配置
    // ... 更多字段
} scps_runtime_context;
```

---

## 上下文隔离机制

### 为什么需要隔离？

Legacy协议栈有大量全局状态，不能被多个worker共享：

```c
// 传统单线程模式（全局变量）
route *route_list_head;
tp_Socket *tp_allsocs;
scheduler sched;

// 多线程模式问题：
// - Worker A 修改 route → Worker B 被影响
// - Worker A 释放 socket → Worker B 还在用
// - 竞态条件 → 崩溃
```

### 解决方案：TLS + 深拷贝

每个worker拥有独立的runtime：

```c
// 1. 模板runtime（只初始化一次）
g_multi_tp_legacy_template_runtime

// 2. 为每个worker深拷贝
*worker_runtime = template_runtime;

// 3. 克隆所有对象
- 克隆 route链
- 克隆 interface链
- 克隆 route socket
- 重映射所有指针
```

### 指针重映射

```c
multi_tp_clone_route_chain()         // 复制route链
multi_tp_find_cloned_route()         // 映射route指针
multi_tp_clone_interface_chain()     // 复制interface链
multi_tp_find_cloned_interface()     // 映射interface指针
multi_tp_remap_thread_ptr()          // 修正thread指针
multi_tp_clone_worker_route_sockets()// 克隆route socket
```

**关键**：浅拷贝后，所有指针必须重定向到worker自己的副本！

---

## 线程启动流程

```
main()
  ↓
multi_tp_runtime_init()              # 创建rings
  ↓
multi_tp_runtime_start()
  ↓
  ├─ multi_tp_legacy_bridge_init()   # 初始化模板runtime
  ├─ multi_tp_legacy_bridge_prepare_worker() # 为每个worker克隆
  ├─ pthread_create(tx_thread)       # 启动TX线程
  ├─ pthread_create(worker[i])       # 启动worker线程
  ├─ pthread_create(rx_thread)       # 启动RX线程
  └─ multi_tp_broadcast_ctrl(INIT)   # 广播初始化消息
  ↓
while (!stop) sleep(1)               # 主线程保活
  ↓
multi_tp_runtime_destroy()           # 清理资源
```

---

## 控制消息

Worker通过ctrl_ring接收控制消息：

```c
typedef enum {
    MULTI_TP_CTRL_INIT_CONTEXT = 1,  // 初始化上下文
    MULTI_TP_CTRL_RELOAD_CONFIG = 2, // 重新加载配置
    MULTI_TP_CTRL_STOP = 3           // 停止
} multi_tp_ctrl_type;
```

---

## 维护逻辑

Worker空闲时运行维护任务：

```c
multi_tp_legacy_bridge_run_maintenance()
  ↓
  ├─ service_timers()  // 处理过期定时器
  └─ tp_Timers()       // 推进TP定时器
```

---

## 性能优化

### Flow归一化

双向流归一化为同一key，确保由同一worker处理：

```c
multi_tp_normalize_key(&flow) {
    if (addr1 > addr2) swap(addr1, addr2);
    if (port1 > port2) swap(port1, port2);
}
```

### CPU亲和性（MCORE=1）

```
RX线程   → CPU 0
TX线程   → CPU 1
Worker 0 → CPU 2
Worker 1 → CPU 3
Worker 2 → CPU 4
```

减少线程迁移和缓存失效。

---

## 关键要点

1. **真并行**：每个worker独立处理flow，无锁竞争
2. **上下文隔离**：每个worker拥有完整的私有协议栈状态
3. **深拷贝**：模板runtime复制到worker，所有指针重映射
4. **Flow亲和性**：同一flow始终由同一worker处理
5. **统一发送**：TX线程避免发送竞争
