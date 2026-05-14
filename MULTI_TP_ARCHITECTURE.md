# Multi-TP 多线程架构总结

本文总结当前 `scps-dpdk-auto` 中实验性多线程运行时的实现。目标是把原先大量依赖全局变量的 SCPS/TP 协议栈，包装到一个新的 DPDK 多线程框架里运行。

当前实现的主线是：

- `1` 个收包分发线程
- `N` 个 TP worker 线程
- `1` 个发送线程
- 每个 worker 持有独立的 `scps_runtime_context`
- 协议处理仍复用原有 `tp_Handler()` / `udp_Handler()` / `tp_Timers()` 等 legacy 逻辑

相关核心文件：

- `apps/gateway.c`
- `source/dpdkinit.c`
- `source/multi_tp_runtime.h`
- `source/multi_tp_runtime.c`
- `source/multi_tp_legacy_bridge.h`
- `source/multi_tp_legacy_bridge.c`
- `source/scps_runtime_context.h`
- `source/scps_runtime_context.c`

## 1. 整体架构

新版启动路径在 `apps/gateway.c` 中：

- `main()` 先调用 `dpdk_init(argc, argv)`
- 如果命令行带了 `--multi-tp-workers=N`，则进入多线程运行时
- 然后调用：
  - `multi_tp_runtime_init(&multi_tp_rt, worker_count)`
  - `multi_tp_runtime_start(&multi_tp_rt)`

运行时线程模型：

1. `rx_dispatch_thread`
   负责从 DPDK 端口收包，解析 5 元组并分发到对应 worker。
2. `tp_worker[i]`
   每个 worker 有独立收包 ring、控制 ring、线程私有协议运行时上下文。
3. `dpdk_tx_thread`
   负责把业务线程或协议栈提交的发送描述符重新封装成 `rte_mbuf` 并发给网卡。

数据面核心方向：

- RX: `NIC -> DPDK mbuf -> multi_tp_ingress_pkt -> worker rx ring -> legacy bridge -> tp/udp handler`
- TX: `protocol/output path -> multi_tp_tx_desc -> tx ring -> rte_mbuf -> rte_eth_tx_burst`

## 2. 怎样收包

### 2.1 收包线程入口

收包线程入口函数是：

- `multi_tp_rx_dispatch_main(void *opaque)`

它的主要逻辑：

1. 遍历启用的 DPDK 端口
2. 调用 `rte_eth_rx_burst(portid, 0, pkts_burst, MAX_PKT_BURST)` 批量收包
3. 为每个包分配一个 `multi_tp_ingress_pkt`
4. 调用 `multi_tp_ingress_from_mbuf()` 从 `rte_mbuf` 提取关键信息
5. 调用 `multi_tp_dispatch_packet()` 选择 worker 并入队
6. 原始 `mbuf` 由收包线程释放

### 2.2 收包后的解析

`multi_tp_ingress_from_mbuf()` 负责把 `rte_mbuf` 转成内部统一结构 `multi_tp_ingress_pkt`。

它当前做的事：

- 复制整包数据到 `pkt->data`
- 记录：
  - `ingress_port`
  - `pkt_len`
  - `timestamp_us`
  - `rss_hash`
- 只接受 `IPv4`
- 从 L3/L4 头解析：
  - 源 IP / 目的 IP
  - 源端口 / 目的端口
  - `IPPROTO_TCP` 或 `IPPROTO_UDP`

### 2.3 如何选择 worker

当前采用流哈希分发：

- `multi_tp_normalize_key()`
- `multi_tp_hash_key()`
- `multi_tp_flow_to_worker()`

特点：

- 先把双向流规范化成一个顺序无关的 `multi_tp_flow_key`
- 再做 FNV 风格哈希
- 最后 `hash % worker_count`

这意味着同一条双向 TCP/UDP 流通常会固定落到同一个 worker。

## 3. worker 怎样处理包

### 3.1 worker 线程入口

worker 线程入口函数是：

- `multi_tp_worker_main(void *opaque)`

它的循环逻辑：

1. 先轮询控制 ring：`multi_tp_worker_poll_ctrl()`
2. 再从 `worker->rx_ring` 取 `multi_tp_ingress_pkt`
3. 调用 `multi_tp_worker_handle_packet()`
4. 如果 ring 为空，就跑一次维护逻辑 `multi_tp_legacy_bridge_run_maintenance()`
5. 空闲时 `usleep(1000)`

### 3.2 包如何进入 legacy 协议栈

真正把新 runtime 和旧协议栈接起来的是：

- `multi_tp_legacy_bridge_handle_packet()`

桥接过程：

1. 为当前 worker 准备线程私有 `scps_runtime_context`
2. 把 `multi_tp_ingress_pkt` 转成 legacy 代码能识别的 `_ll_queue_element`
3. 构造 `scps_np_rqts`
4. 设置线程私有上下文：
   - `in_data`
   - `tp_now`
   - `rqts_in`
5. 按协议分发到：
   - `tp_Handler()` for TCP
   - `udp_Handler()` for UDP

这里的关键点是：legacy 协议栈代码大面积仍然写成“访问全局变量”的风格，但现在这些“全局变量”已经通过 `scps_runtime_context` 的访问宏重定向到线程私有上下文。

## 4. 怎样传包

### 4.1 发送线程入口

发送线程入口函数是：

- `multi_tp_tx_main(void *opaque)`

它的循环逻辑：

1. 从全局 `runtime->tx_ring` 取出 `multi_tp_tx_desc`
2. 如果设置了 `send_time_us`，按需等待
3. 从 `l2fwd_pktmbuf_pool` 申请新的 `rte_mbuf`
4. 把 `pkt_data` 拷进 `mbuf`
5. 调用 `rte_eth_tx_burst(desc->egress_port, 0, &mbuf, 1)` 发包
6. 更新 `tx_sent` / `tx_dropped`
7. 释放 `multi_tp_tx_desc`

### 4.2 发送 API

当前暴露了三种发送入队 API：

- `multi_tp_runtime_enqueue_tx_copy()`
  - 拷贝一份数据，再入队
- `multi_tp_runtime_enqueue_tx_owned()`
  - 调用方把已经分配好的 buffer 所有权交给 runtime
- `multi_tp_runtime_enqueue_tx_owned_at()`
  - 与上面类似，但支持指定发送时间 `send_time_us`

底层都汇总到：

- `multi_tp_runtime_enqueue_tx_desc()`

## 5. 线程函数入口一览

当前主要线程入口函数如下：

- 应用主线程：
  - `main()` in `apps/gateway.c`
- 收包分发线程：
  - `multi_tp_rx_dispatch_main()`
- worker 线程：
  - `multi_tp_worker_main()`
- 发送线程：
  - `multi_tp_tx_main()`

辅助运行逻辑：

- worker 控制消息处理：
  - `multi_tp_worker_poll_ctrl()`
- worker 包处理：
  - `multi_tp_worker_handle_packet()`
- legacy 协议桥接：
  - `multi_tp_legacy_bridge_handle_packet()`
- 定时维护：
  - `multi_tp_legacy_bridge_run_maintenance()`

## 6. 主要数据结构

### 6.1 `multi_tp_runtime`

全局运行时总控结构。

主要字段：

- `worker_count`
- `stop_requested`
- `config_generation`
- `tx_ring`
- `rx_thread`
- `tx_thread`
- `workers[MULTI_TP_MAX_WORKERS]`
- 统计字段：
  - `tx_enqueued`
  - `tx_sent`
  - `tx_dropped`

### 6.2 `multi_tp_worker_ctx`

每个 worker 的私有控制块。

主要字段：

- `worker_id`
- `legacy_runtime`
- `rx_ring`
- `ctrl_ring`
- `tx_ring`
- `thread`
- 统计字段：
  - `rx_packets`
  - `dropped_packets`
  - `ctrl_messages`
  - `tcp_packets`
  - `udp_packets`
  - `other_packets`
- `proto_ctx`

### 6.3 `multi_tp_proto_ctx`

更偏协议层状态摘要，而不是完整协议栈状态。

主要字段：

- `worker_id`
- `initialized`
- `legacy_bridge_ready`
- `config_generation`
- `packets_seen`
- `packets_delivered`
- `maintenance_runs`
- `ctrl_messages_seen`
- `last_maintenance_us`
- `gw_cfg`

`gw_cfg` 是当前资源/网关配置快照，类型为 `GW_ifs`。

### 6.4 `multi_tp_ingress_pkt`

收包线程写入、worker 读取的统一入站包表示。

主要字段：

- `ingress_port`
- `pkt_len`
- `timestamp_us`
- `rss_hash`
- `is_ipv4`
- `flow`
- `data[]`

### 6.5 `multi_tp_flow_key`

用于流一致性分发的 key。

主要字段：

- `addr_lo`
- `addr_hi`
- `port_lo`
- `port_hi`
- `proto`

### 6.6 `multi_tp_tx_desc`

发包线程消费的发送描述符。

主要字段：

- `egress_port`
- `pkt_len`
- `send_time_us`
- `pkt_data`

### 6.7 `multi_tp_ctrl_msg`

worker 控制 ring 上的消息。

消息类型：

- `MULTI_TP_CTRL_INIT_CONTEXT`
- `MULTI_TP_CTRL_RELOAD_CONFIG`
- `MULTI_TP_CTRL_STOP`

### 6.8 `scps_runtime_context`

这是当前多线程方案最重要的兼容层。

作用：

- 把原来 legacy 协议栈里的“全局变量访问”转成线程私有访问
- 每个 worker 绑定自己的 runtime context
- 让 `tp_Handler()` / `udp_Handler()` / `tp_Timers()` 仍能沿用旧代码

主要字段包括：

- `scheduler`
- `tp_allsocs`
- `udp_allsocs`
- `route_list_head`
- `def_route`
- `other_route`
- `in_data`
- `out_data`
- `out_msg`
- `tp_now`
- `rqts_in`
- `route_sock`
- `route_sock2`
- 多个定时器、发送计数、路由和公平网关相关字段

绑定方式：

- `scps_runtime_context_set(ctx)`
- `scps_runtime_context_current()`

其余 legacy 宏如 `scheduler` / `in_data` / `tp_now` / `route_sock` 等，都通过 accessor 宏重定向到当前线程的 `scps_runtime_context`。

## 7. 主要 API

### 7.1 启动与停止

- `multi_tp_set_requested_workers(unsigned worker_count)`
- `multi_tp_is_requested(void)`
- `multi_tp_requested_workers(void)`
- `multi_tp_runtime_init(multi_tp_runtime *runtime, unsigned worker_count)`
- `multi_tp_runtime_start(multi_tp_runtime *runtime)`
- `multi_tp_runtime_stop(multi_tp_runtime *runtime)`
- `multi_tp_runtime_destroy(multi_tp_runtime *runtime)`

### 7.2 收包与分发

- `multi_tp_ingress_from_mbuf(struct rte_mbuf *mbuf, multi_tp_ingress_pkt *pkt)`
- `multi_tp_flow_to_worker(const multi_tp_runtime *runtime, const multi_tp_flow_key *key)`
- `multi_tp_dispatch_packet(multi_tp_runtime *runtime, const struct rte_mbuf *mbuf, multi_tp_ingress_pkt *pkt)`

### 7.3 发包

- `multi_tp_runtime_tx_path_active(void)`
- `multi_tp_runtime_enqueue_tx_copy(uint16_t egress_port, const void *pkt_data, uint16_t pkt_len)`
- `multi_tp_runtime_enqueue_tx_owned(uint16_t egress_port, uint8_t *pkt_data, uint16_t pkt_len)`
- `multi_tp_runtime_enqueue_tx_owned_at(uint16_t egress_port, uint8_t *pkt_data, uint16_t pkt_len, uint64_t send_time_us)`

### 7.4 legacy 桥接

- `multi_tp_legacy_bridge_init(void)`
- `multi_tp_legacy_bridge_prepare_worker(multi_tp_worker_ctx *worker)`
- `multi_tp_legacy_bridge_handle_packet(multi_tp_worker_ctx *worker, const multi_tp_ingress_pkt *pkt)`
- `multi_tp_legacy_bridge_run_maintenance(multi_tp_worker_ctx *worker, bool force)`
- `multi_tp_legacy_bridge_release_worker(multi_tp_worker_ctx *worker)`
- `multi_tp_legacy_bridge_get_stats(multi_tp_legacy_stats *stats)`

### 7.5 运行时上下文

- `scps_runtime_context_current(void)`
- `scps_runtime_context_set(scps_runtime_context *ctx)`

## 8. 启动时序

当前启动时序大致如下：

1. `gateway main()`
2. `dpdk_init()`
3. `parse_args()` 解析 `--multi-tp-workers=N`
4. `multi_tp_runtime_init()`
   - 创建 `tx_ring`
   - 为每个 worker 创建：
     - `rx_ring`
     - `ctrl_ring`
5. `multi_tp_runtime_start()`
   - `multi_tp_legacy_bridge_init()`
   - 给每个 worker 分配 `legacy_runtime`
   - 启动 `tx_thread`
   - 启动所有 `worker thread`
   - 启动 `rx_thread`
   - 广播 `MULTI_TP_CTRL_INIT_CONTEXT`
6. worker 收到初始化控制消息后，建立自己的协议上下文摘要

## 9. 当前实现特点与限制

### 已实现

- 已经能从 DPDK 收包
- 已经能按流散列分发到多个 worker
- 已经把 legacy TP/UDP 处理桥接到 worker 私有上下文中
- 已经支持独立 TX 线程和统一 TX ring

### 当前限制

- 当前 `multi_tp_ingress_from_mbuf()` 主要处理 `IPv4`
- 非 IPv4 包当前会被丢弃
- legacy 初始化仍然较重，且配置文件 `rfile` 相关路径依赖仍在
- 目前 bridge 仍然是“新 runtime + 旧协议栈”的兼容层，不是完全重写后的纯新栈
- 某些 legacy 全局资源仍由桥接层串行保护，`multi_tp_legacy_bridge.c` 内使用了全局锁 `g_multi_tp_legacy_lock`

### 一个重要现实结论

虽然外层已经是多线程架构，但当前 worker 进入 legacy 协议栈时仍通过桥接层加锁，因此它更接近：

- 多线程收包/分发/排队
- 多 worker 私有 runtime
- 但 legacy 协议核心段仍带一定串行化保护

也就是说，当前版本已经完成了“线程化框架搭建”和“上下文隔离”，但还没有把 legacy 协议处理彻底无锁化。

## 10. 一句话总结

当前多线程设计本质上是：

`DPDK RX 分发线程 + 流一致性哈希 + 多 worker 私有 scps_runtime_context + legacy bridge + 独立 TX 线程`

它已经把旧 SCPS/TP 协议栈包进了一个新的多线程壳里，能跑起来，也能按流把包送到不同 worker；但 bridge 和 legacy 锁保护说明这个架构还处在“兼容迁移阶段”，还不是最终的完全并行协议栈实现。
