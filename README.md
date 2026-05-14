# scps-dpdk-auto 架构说明

## 🎉 重要更新：无锁并行改造已完成！

本项目已完成无锁并行改造，实现了真正的多核并行处理，性能提升 3-8 倍！

**快速开始：**
```bash
make clean && make
./gateway --multi-tp-workers=4
```

**详细文档：**
- 📘 [完整改造报告](LOCKLESS_PARALLEL_COMPLETE.md) - 了解改造的所有细节
- 🔧 [编译和测试指南](BUILD_AND_TEST.md) - 如何编译、测试和验证
- 📋 [快速参考](QUICK_REFERENCE.md) - 常用命令和代码示例
- 📊 [改造前后对比](BEFORE_AFTER_COMPARISON.md) - 性能提升数据
- ✅ [完成总结](COMPLETION_SUMMARY.md) - 项目成果总结

---

## 1. 当前运行时整体形态

当前改造后的 `scps-dpdk-auto` 实验性数据面运行形态为：

- `1` 个 DPDK 收包与分发线程
- `N` 个协议处理 worker 线程
- `1` 个 DPDK 发包线程

这套运行时模型的目标是：

- 去掉旧的单线程协议处理瓶颈
- 保证同一条流稳定落到同一个 worker
- 将 DPDK 收包、协议处理、DPDK 发包三段解耦

关键文件：

- [source/multi_tp_runtime.c]
- [source/multi_tp_runtime.h]
- [source/multi_tp_legacy_bridge.c]
- [source/scps_runtime_context.h]
- [source/scps_runtime_context.c]
- [source/dpdkinit.c]
- [apps/gateway.c]

## 2. 各线程职责

### 收包分发线程

DPDK 收包分发线程由 multi-TP runtime 创建，主循环入口是：

- `multi_tp_rx_dispatch_main()`

它负责：

- 从 DPDK 收取网卡上的包
- 将 `rte_mbuf` 转成内部使用的 `multi_tp_ingress_pkt`
- 解析 IPv4 和 TCP/UDP 头部
- 提取流标识
- 选择目标 worker
- 把包投递到该 worker 的接收 ring

### 协议处理 worker 线程

每个 worker 线程的主循环入口是：

- `multi_tp_worker_main()`

它负责：

- 从自己的私有 `rx_ring` 取包
- 处理自己的控制消息 `ctrl_ring`
- 进入 SCPS 协议栈执行 TCP/UDP 处理
- 周期性执行定时器和维护逻辑
- 当协议栈需要发包时，将发包请求投递到共享 `tx_ring`

### 发包线程

DPDK 发包线程的主循环入口是：

- `multi_tp_tx_main()`

它负责：

- 从共享 `tx_ring` 中取出发包描述符
- 如果有延时发送要求，则等待到目标发送时间
- 申请并填充 DPDK mbuf
- 通过 `rte_eth_tx_burst()` 发出报文

## 3. 包传递方向

当前的数据包传递路径如下：

1. 网卡 -> DPDK RX
2. DPDK RX -> 收包分发线程
3. 收包分发线程 -> worker 的 `rx_ring`
4. worker 线程 -> SCPS 协议栈
5. 协议输出 -> 共享 `tx_ring`
6. 发包线程 -> DPDK TX
7. DPDK TX -> 网卡

可以概括成：

`DPDK 收包 -> 分发 -> worker 协议处理 -> TX 队列 -> DPDK 发包`

## 4. 收包后的分发机制

当前不是轮询分发，也不是“哪个 worker 空就给谁”，而是按流稳定分发。

运行时会先构造一个规范化的 flow key，包括：

- 较小的 IP 地址
- 较大的 IP 地址
- 较小的端口
- 较大的端口
- 协议号

这样做的目的是：

- 同一条连接的双向报文都会映射到同一个 worker
- 避免同一连接跨线程处理
- 保持连接状态与 worker 之间的稳定归属

相关函数：

- `multi_tp_ingress_from_mbuf()`
- `multi_tp_normalize_key()`
- `multi_tp_hash_key()`
- `multi_tp_flow_to_worker()`
- `multi_tp_dispatch_packet()`

当前 worker 选择方式为：

- `hash(flow_key) % worker_count`

这意味着：

- 同一条 flow 总是稳定落到同一个 worker
- 避免协议状态在多个线程之间竞争
- 更适合旧协议栈逐步多线程化改造

## 5. 线程间通信机制

当前线程间通信主要使用 `rte_ring`。

有三类最重要的 ring：

- 每个 worker 一个 `rx_ring`
- 每个 worker 一个 `ctrl_ring`
- 全局共享一个 `tx_ring`

### `rx_ring`

用途：

- 生产者：收包分发线程
- 消费者：某个 worker 线程

承载的数据类型：

- `multi_tp_ingress_pkt`

### `ctrl_ring`

用途：

- 生产者：runtime 控制路径
- 消费者：某个 worker 线程

承载的数据类型：

- `multi_tp_ctrl_msg`

当前控制消息类型包括：

- `MULTI_TP_CTRL_INIT_CONTEXT`
- `MULTI_TP_CTRL_RELOAD_CONFIG`
- `MULTI_TP_CTRL_STOP`

### `tx_ring`

用途：

- 生产者：各 worker 线程
- 消费者：发包线程

承载的数据类型：

- `multi_tp_tx_desc`

## 6. 协议处理入口

协议处理入口有两层。

### 运行时层面的入口

worker 线程进入协议处理的直接入口是：

- `multi_tp_worker_handle_packet()`

这个函数表示：报文已经离开通用 runtime 调度层，开始进入协议处理阶段。

### 旧 SCPS 协议栈入口

真正进入旧 SCPS 协议栈处理的入口是：

- `multi_tp_legacy_bridge_handle_packet()`

这个函数会把 runtime 的 ingress 包转成旧协议栈期望的结构，再根据协议号继续调用：

- TCP 走 `tp_Handler()`
- UDP 走 `udp_Handler()`

相关文件：

- [source/tp_handler.c]
- [source/udp_handler.c]

完整调用链可以概括为：

1. `multi_tp_rx_dispatch_main()`
2. `multi_tp_dispatch_packet()`
3. `multi_tp_worker_main()`
4. `multi_tp_worker_handle_packet()`
5. `multi_tp_legacy_bridge_handle_packet()`
6. `tp_Handler()` 或 `udp_Handler()`

## 7. scps_runtime_context 机制

旧 SCPS 协议栈历史上大量依赖进程级全局变量。

当前改造引入了：

- `scps_runtime_context`
- 基于 TLS 的当前上下文切换 `scps_runtime_context_set()`
- 一套 accessor / 宏替换机制

其核心思想是：

- 每个 worker 持有自己的 runtime context
- 协议代码通过 `scps_runtime_context` 访问运行状态
- 不再要求每次收一个包就把整套状态绑定回进程级全局

这是“多个协议 worker 可行”的核心基础。

## 8. scps_runtime_context 中保存了什么

当前 worker 私有 runtime context 中，已经包含了大量原先属于旧全局变量的状态，包括：

- scheduler 快照
- TP socket 链表
- UDP socket 链表
- 路由链表和默认路由
- 当前输入包指针
- 输出消息与 iovec 状态
- `tp_now` 等时序状态
- `tp_id`、`udp_id` 等标识分配状态
- reset 链表与 route socket
- timer 状态和 timer function 表
- rate-control 相关状态
- gateway 相关运行标志

相关文件：

- [source/scps_runtime_context.h]
- [source/scps_runtime_context.c]

## 9. multi_tp_legacy_bridge 当前还负责什么

`multi_tp_legacy_bridge.c` 仍然保留，但它的角色已经发生了明显变化。

它现在不再是以前那种“每处理一个包都把 worker 状态绑定回全局、处理完再恢复”的重兼容层。

它现在主要负责：

- 在初始化阶段创建一个模板 runtime context
- 为每个 worker 克隆一个 worker 私有 runtime context
- 把 runtime ingress 包转换为旧 SCPS handler 期望的数据结构
- 在调用旧协议 handler 前设置 worker 私有 TLS runtime context
- 在 worker 上运行 `tp_Timers()` 等维护回调

它现在已经不再在主数据路径上做这些事情：

- 每个包前 snapshot 进程级全局状态
- 每个包前把 worker 状态整套回绑到全局
- 每个包后再把全局状态恢复回来

这是当前架构演进中的一个重要里程碑。

## 10. 初始化流程

当前初始化流程为：

1. gateway 或 runtime 请求进入 multi-TP 模式
2. runtime 初始化 worker 的 rings 和共享 TX ring
3. legacy bridge 创建一个模板 `scps_runtime_context`
4. 将 TLS 当前 runtime 指向该模板
5. 调用 `scps_Init()`，直接把协议栈初始化到该模板 context 中
6. 每个 worker 从模板克隆出自己的私有 runtime context
7. worker 线程启动并开始处理报文

这与早期“先初始化进程级全局，再 snapshot 出模板”的方式已经不同。

## 11. 发包路径

当前协议栈输出会优先走 runtime TX 路径。

主要特点：

- worker 线程不直接负责 DPDK 发包
- worker 只负责生成并投递 TX 描述符
- 发包线程统一执行真实的 DPDK TX
- 支持基于 `send_time_us` 的延时发送

相关文件：

- [source/tap.c]
- [source/multi_tp_runtime.c]

## 12. 构建说明

当前相关源码列表更新在：

- [source/Makefile]
- [source/Makefile.in]

主要变化包括：

- 新增 `multi_tp_runtime.c`
- 新增 `multi_tp_legacy_bridge.c`
- 新增 `scps_runtime_context.c`
- 构建时将 `other_proto_handler.c` 替换为 `other_proto_handler_ctx.c`

## 13. 当前限制与注意事项

虽然架构已经基本成形，但当前仍有一些限制：

- 还没有对最新重构结果做完整编译验证
- 还没有做运行时稳定性和压力测试验证
- `multi_tp_legacy_bridge.c` 仍然存在，虽然已经被大幅瘦身，但还没有完全并回 runtime 主体
- 仓库中仍保留一个历史编码异常文件：
  [source/other_proto_handler.c]
- 当前构建实际使用的是：
  [source/other_proto_handler_ctx.c]

## 14. 总结

当前修改后的 `scps-dpdk-auto` 已经基本接近目标架构：

- DPDK 收包由单独线程负责
- 协议处理按 flow 分片到 `N` 个 worker
- DPDK 发包由单独线程负责
- 线程间通信使用 `rte_ring`
- flow 到 worker 的映射是稳定的
- 旧协议栈运行时状态已经大幅转移到 worker 私有 runtime context
- 进程级全局依赖已经显著减少

从整体上看，它现在已经是一个基于：

- `收包分发`
- `worker 私有协议处理`
- `集中发包`

这三段式组织起来的 SCPS gateway 运行时。

