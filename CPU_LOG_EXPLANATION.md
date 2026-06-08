# CPU日志显示说明

## 问题
日志中的 `cpu=` 字段是否会自动显示正确的CPU核心号？

```
multi-TP bridge RX worker=1 cpu=0 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
```

## 答案：会自动显示正确的CPU号，无需修改

### 原因

日志中的 `cpu` 值是通过 `sched_getcpu()` 系统调用获取的：

```c
static int multi_tp_bridge_current_cpu(void)
{
#ifdef __linux__
    return sched_getcpu();  // 返回当前线程正在运行的CPU核心号
#else
    unsigned lcore_id = rte_lcore_id();
    return (lcore_id == LCORE_ID_ANY) ? -1 : (int)lcore_id;
#endif
}
```

### 工作原理

1. **线程绑定**：我们使用 `pthread_setaffinity_np()` 将线程绑定到特定CPU核心
   - Worker 0 → CPU 2
   - Worker 1 → CPU 3
   - Worker 2 → CPU 4
   - RX线程 → CPU 0
   - TX线程 → CPU 1

2. **CPU查询**：`sched_getcpu()` 会返回**调用线程当前正在运行的CPU核心号**

3. **自动同步**：由于线程已经被绑定到特定CPU，`sched_getcpu()` 会自动返回绑定的CPU号

### 预期日志输出

当 Worker 1 处理数据包时：
```
multi-TP bridge RX worker=1 cpu=3 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
                          ↑      ↑
                    worker ID  CPU核心号
```

当 Worker 0 处理数据包时：
```
multi-TP bridge RX worker=0 cpu=2 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
```

当 Worker 2 处理数据包时：
```
multi-TP bridge RX worker=2 cpu=4 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
```

### 验证方法

运行程序后，观察日志输出：

1. **Worker ID 和 CPU 号的对应关系**：
   - worker=0 应该总是显示 cpu=2
   - worker=1 应该总是显示 cpu=3
   - worker=2 应该总是显示 cpu=4

2. **如果看到不一致**（例如 worker=1 但 cpu=2），说明：
   - CPU绑定失败
   - 系统CPU核心不足
   - 或者有其他调度问题

### 代码位置

日志输出位置：`source/multi_tp_legacy_bridge.c`

```c
static void multi_tp_bridge_log_ipv4_rx(const multi_tp_worker_ctx *worker,
                                        const multi_tp_ingress_pkt *pkt)
{
    // ...
    cpu = multi_tp_bridge_current_cpu();  // 获取当前CPU号
    // ...
    printf("multi-TP bridge RX worker=%u cpu=%d %s->%s port=%u proto=%u len=%u\n",
           worker != NULL ? worker->worker_id : 0U,
           cpu,  // 这里会显示实际运行的CPU核心号
           src_ip,
           dst_ip,
           pkt->ingress_port,
           (unsigned)pkt->flow.proto,
           pkt->pkt_len);
}
```

## 总结

✅ **无需修改日志代码**

日志中的 `cpu=` 字段会自动显示线程当前运行的CPU核心号。由于我们已经通过 `pthread_setaffinity_np()` 绑定了线程，`sched_getcpu()` 会自动返回正确的CPU号。

这是一个很好的验证机制，可以通过日志确认CPU绑定是否成功！
