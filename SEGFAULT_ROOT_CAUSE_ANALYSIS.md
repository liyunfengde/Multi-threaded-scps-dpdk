# 段错误根本原因分析与 TLS 解决方案

## 一、`sys_memory.fclist` 是什么？

### 1.1 定义位置
```c
// source/buffer.c:31
struct _sys_memory sys_memory = {
    // ...
    .fclist = {  /* fclist = Free Cluster List (空闲cluster列表) */
        .max_elements = (TOTAL_SYSTEM_BUFFERS / SMCLBYTES + 2),
        .num_elements = 0,
        .start = NULL,
        .last = NULL,
        // ...
    }
};
```

### 1.2 作用
**`fclist` 是一个内存池（Memory Pool）**，用于复用 `mbcluster` 对象：

1. **分配内存**（`alloc_mbclus`）：
   - 首先从 `fclist` 获取空闲的 cluster
   - 如果 `fclist` 为空，才调用 `malloc` 创建新的

2. **释放内存**（`free_mclus`）：
   - 不直接 `free`，而是放回 `fclist` 供后续复用
   - 只有当 `fclist` 满了才真正 `free`

3. **目的**：
   - 减少频繁 malloc/free 的开销
   - 提高内存分配性能

---

## 二、问题出现在哪个过程？

### 2.1 崩溃调用栈
```
Thread 33924 (worker 线程)
  ↓
enq_mclus(cluster=0x7fffdc042b70, q=0x7fffec030970)
  ↓
第 235 行: q->last->c_next = cluster;  // q->last 是 NULL！
```

### 2.2 问题根源

**`sys_memory.fclist` 是全局共享的，但在 MCORE=1 多线程模式下没有任何保护！**

#### 线程配置（multi_tp_runtime.c）：
```c
- RX 线程（CPU 0）  ─┐
- TX 线程（CPU 1）  ├─→ 都会访问全局 sys_memory.fclist
- Worker 0（CPU 2） │
- Worker 1（CPU 3） │
- Worker 2（CPU 4） ┘
```

#### 竞态条件示例：

| 时间 | Worker 线程 A | Worker 线程 B |
|------|--------------|--------------|
| T1 | 检查 `fclist.num_elements == 1` | - |
| T2 | 准备执行 `q->last->c_next = cluster` | 调用 `deq_mclus(fclist)` |
| T3 | - | `fclist.last = NULL` |
| T4 | **访问 `q->last->c_next` 崩溃！** | - |

### 2.3 具体触发场景

1. **数据包处理流程**：
   - RX 线程接收数据包 → 需要 `alloc_mbclus()`
   - Worker 线程处理数据 → 需要 `alloc_mbclus()`
   - TX 线程发送后 → 调用 `free_mclus()` 归还到 fclist

2. **所有线程并发访问同一个 `fclist`**：
   - `alloc_mbclus()` → `deq_mclus(&sys_memory.fclist)`
   - `free_mclus()` → `enq_mclus(cluster, &sys_memory.fclist)`

3. **没有任何锁保护** → 数据结构被破坏 → 段错误

---

## 三、为什么不能用锁？

你说得对！**加锁会破坏真并行**：

```c
// 如果加锁
pthread_mutex_lock(&fclist_lock);
cluster = deq_mclus(&sys_memory.fclist);  // 所有线程串行化
pthread_mutex_unlock(&fclist_lock);
```

**问题**：
- 5 个线程（RX、TX、3个Worker）全部阻塞在锁上
- 失去了多核并行的意义
- 性能退化到单线程水平

---

## 四、TLS 解决方案（推荐）

### 4.1 设计思路

**每个线程拥有自己的 `sys_memory`，包括独立的 `fclist`！**

```
线程模型：
┌──────────────┐  ┌──────────────┐  ┌──────────────┐
│ RX 线程      │  │ TX 线程      │  │ Worker 0     │
│ sys_memory_0 │  │ sys_memory_1 │  │ sys_memory_2 │
│   fclist_0   │  │   fclist_1   │  │   fclist_2   │
└──────────────┘  └──────────────┘  └──────────────┘
     ↓ 无竞争          ↓ 无竞争          ↓ 无竞争
  真并行            真并行            真并行
```

### 4.2 代码已有的 TLS 基础设施

项目已经实现了 TLS 框架（`scps_runtime_context`）：

```c
// source/scps_runtime_context.c:142
static __thread scps_runtime_context *g_scps_runtime_ctx;

scps_runtime_context *scps_runtime_context_current(void) {
    return g_scps_runtime_ctx;
}
```

**现在只需要将 `sys_memory` 也加入 TLS！**

### 4.3 具体实现步骤

#### 步骤 1：将 `sys_memory` 移入运行时上下文

```c
// source/scps_runtime_context.h
typedef struct scps_runtime_context {
    // ... 现有字段 ...
    
    // 新增：每个线程独立的内存管理
    struct _sys_memory sys_memory;  // ← 添加这个！
    struct _clust_mem_map clust_mem_map;
} scps_runtime_context;
```

#### 步骤 2：修改 buffer.c 的全局变量声明

```c
// source/buffer.c
// 旧代码（删除）：
// struct _sys_memory sys_memory = { ... };

// 新代码：通过 TLS 访问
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
    // ... 初始化 fclist ...
    ctx->sys_memory.fclist.num_elements = 0;
    ctx->sys_memory.fclist.start = NULL;
    ctx->sys_memory.fclist.last = NULL;
    // ...
}
```

---

## 五、TLS 方案的优势

### 5.1 真并行
```
- RX 线程：使用 runtime_rx->sys_memory.fclist
- TX 线程：使用 runtime_tx->sys_memory.fclist
- Worker 0：使用 runtime_w0->sys_memory.fclist
- Worker 1：使用 runtime_w1->sys_memory.fclist
- Worker 2：使用 runtime_w2->sys_memory.fclist

→ 5 个线程完全独立，零竞争！
```

### 5.2 与现有架构一致
项目已经对以下变量使用了 TLS：
```c
extern __thread struct _interface *sock_interface;
extern __thread struct _interface *divert_interface;
extern __thread GW_ifs gw_ifs;
```

`sys_memory` 应该采用相同模式。

### 5.3 无需修改业务逻辑
- `alloc_mbclus()` / `free_mclus()` 的调用代码完全不变
- 通过宏定义自动重定向到 TLS 版本
- 对调用者完全透明

---

## 六、实现注意事项

### 6.1 内存总量需要调整
如果原来是 10000 个 cluster：
```c
// 旧方案：全局共享 10000
TOTAL_SYSTEM_BUFFERS = 10000

// TLS 方案：每个线程需要自己的池
// 5 个线程 × 2000 = 10000（总量不变）
每个线程：TOTAL_SYSTEM_BUFFERS / NUM_THREADS
```

### 6.2 调试统计需要聚合
如果需要全局统计（如监控面板）：
```c
int get_total_clusters_in_use() {
    int total = 0;
    for (each thread's runtime) {
        total += runtime->sys_memory.clust_in_use;
    }
    return total;
}
```

---

## 七、总结

| 对比项 | 加锁方案 ❌ | TLS 方案 ✅ |
|--------|------------|------------|
| 并发性能 | 串行化，单线程瓶颈 | 真并行，无竞争 |
| 实现难度 | 简单 | 中等（需重构） |
| 与现有架构一致性 | 不一致 | 一致（已有 TLS 基础） |
| 扩展性 | 线程越多越慢 | 线程数无影响 |

**推荐方案：使用 TLS，将 `sys_memory` 移入 `scps_runtime_context`！**

这样每个线程拥有独立的内存池，完全消除竞态条件，实现真正的并行处理。
