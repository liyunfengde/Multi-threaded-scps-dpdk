# Segfault 和崩溃问题分析

## 问题概述

**根本原因**：`sys_memory.fclist`（Free Cluster List）是全局共享内存池，在 MCORE=1 多线程模式下被多个线程并发访问，无任何同步保护，导致竞态条件引发段错误。

## 崩溃点

```c
// source/buffer.c:235
enq_mclus(cluster, &sys_memory.fclist)
    q->last->c_next = cluster;  // ← q->last 可能被其他线程设置为 NULL
```

**崩溃线程**：Worker 线程  
**崩溃函数**：`enq_mclus()` - 将 cluster 归还到空闲列表时

---

## 完整调用链

```
pthread_create() [主函数创建 Worker 线程]
  ↓
multi_tp_worker_main()
  ↓
multi_tp_worker_handle_packet()
  ↓
multi_tp_legacy_bridge_handle_packet()
  ↓
tp_Handler()
  ↓
[多个可能路径: tp_process / tp_output / ...]
  ↓
free_mbuff() → free_mclus() → enq_mclus()  ← 崩溃
```

---

## 竞态条件详细时序

**初始状态**：`fclist` 只有一个 cluster

| 时刻 | Worker Thread 1 | Worker Thread 2 | fclist 状态 |
|------|----------------|----------------|------------|
| T0   | -              | -              | `start=A, last=A, num=1` |
| T3   | 检查 `num_elements > 0` | - | - |
| T4   | 进入 else 分支 | 调用 `deq_mclus()` | - |
| T5   | **准备执行** `q->last->c_next = B` | - | - |
| T9   | -              | **`q->last = NULL`** | `last=NULL` |
| T13  | **执行** `q->last->c_next = B` | - | - |
| T14  | **💥 SEGFAULT!** | - | `q->last` 是 NULL |

**TOCTOU 问题**（Time-of-Check to Time-of-Use）：
- 检查时（T3）：`num_elements > 0`
- 使用时（T13）：`q->last` 已被另一线程清空

---

## 根本原因分析

### 1. 全局共享 + 无保护

```c
// source/buffer.c:31
struct _sys_memory sys_memory = {
    .fclist = { ... }  // ← 全局变量，5个线程共享
};

// 并发访问：
// - RX 线程（CPU 0）
// - TX 线程（CPU 1）
// - Worker 0-2（CPU 2-4）
// 完全没有 pthread_mutex 保护！
```

### 2. 非原子操作

`deq_mclus()` 由多个步骤组成：

```c
temp = q->start;              // 步骤 1
q->start = q->start->c_next;  // 步骤 2
if (q->start == NULL)         // 步骤 3
    q->last = NULL;           // 步骤 4 ← 这里修改 q->last
q->num_elements--;            // 步骤 5
```

**这些步骤之间，其他线程可能读取 `q->last`！**

---

## 为什么不能用锁？

加锁会破坏真并行：

```c
pthread_mutex_lock(&fclist_lock);
cluster = deq_mclus(&sys_memory.fclist);  // 所有线程串行化
pthread_mutex_unlock(&fclist_lock);
```

**问题**：
- 5 个线程全部阻塞在锁上
- 失去多核并行的意义
- 性能退化到单线程水平

---

## TLS 解决方案（推荐）

### 设计思路

**每个线程拥有自己的 `sys_memory`，包括独立的 `fclist`！**

```
┌──────────────┐  ┌──────────────┐  ┌──────────────┐
│ RX 线程      │  │ TX 线程      │  │ Worker 0     │
│ sys_memory_0 │  │ sys_memory_1 │  │ sys_memory_2 │
│   fclist_0   │  │   fclist_1   │  │   fclist_2   │
└──────────────┘  └──────────────┘  └──────────────┘
     ↓ 无竞争          ↓ 无竞争          ↓ 无竞争
  真并行            真并行            真并行
```

### 实现步骤

#### 步骤 1：将 `sys_memory` 移入运行时上下文

```c
// source/scps_runtime_context.h
typedef struct scps_runtime_context {
    // ... 现有字段 ...
    
    // 新增：每个线程独立的内存管理
    struct _sys_memory sys_memory;
    struct _clust_mem_map clust_mem_map;
} scps_runtime_context;
```

#### 步骤 2：修改 buffer.c 的全局变量

```c
// source/buffer.c
// 删除：
// struct _sys_memory sys_memory = { ... };

// 新增：通过 TLS 访问
#define sys_memory (scps_runtime_context_current()->sys_memory)
#define clust_mem_map (scps_runtime_context_current()->clust_mem_map)
```

#### 步骤 3：初始化每个线程的 sys_memory

```c
// source/multi_tp_runtime.c
void init_worker_memory(scps_runtime_context *ctx) {
    ctx->sys_memory.total = TOTAL_SYSTEM_BUFFERS;
    ctx->sys_memory.mbuff_in_use = 0;
    ctx->sys_memory.clust_in_use = 0;
    ctx->sys_memory.fclist.num_elements = 0;
    ctx->sys_memory.fclist.start = NULL;
    ctx->sys_memory.fclist.last = NULL;
}
```

### TLS 方案优势

| 对比项 | 加锁方案 ❌ | TLS 方案 ✅ |
|--------|-----------|-----------|
| 并发性能 | 串行化，单线程瓶颈 | 真并行，无竞争 |
| 实现难度 | 简单 | 中等（需重构） |
| 与现有架构一致性 | 不一致 | 一致（已有 TLS 基础） |
| 扩展性 | 线程越多越慢 | 线程数无影响 |

---

## 典型触发场景

```
RX 线程接收大量数据包
  → 分发给 Worker 0/1/2
    → 每个 Worker 处理 TCP 流
      → 不断 alloc_mbclus() / free_mclus()
        → 竞争访问 sys_memory.fclist
          → 概率性触发竞态
            → 段错误！
```

---

## 总结

**问题根源**：
1. 全局共享资源 `sys_memory.fclist`
2. 无同步保护
3. 非原子操作
4. TOCTOU 竞态条件

**推荐方案**：使用 TLS，将 `sys_memory` 移入 `scps_runtime_context`，实现真正的线程隔离和并行处理。
