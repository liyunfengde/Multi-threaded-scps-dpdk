#include "multi_tp_runtime.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <rte_byteorder.h>
#include <rte_ether.h>
#include <rte_ip.h>
#include <rte_tcp.h>
#include <rte_udp.h>

#ifndef RTE_ETHER_TYPE_IPV4
#define RTE_ETHER_TYPE_IPV4 ETHER_TYPE_IPv4
#define rte_ether_hdr ether_hdr
#define rte_ipv4_hdr ipv4_hdr
#define rte_tcp_hdr tcp_hdr
#define rte_udp_hdr udp_hdr
#endif

#include "bbr.h"
#include "multi_tp_legacy_bridge.h"
#include "my_malloc_free.h"
#include "scps_runtime_context.h"

/* 多核CPU绑定功能开关
 * 通过 Makefile 中的 MCORE 参数控制：
 *   make MCORE=0  - 禁用多核CPU绑定（默认）
 *   make MCORE=1  - 启用多核CPU绑定
 * 不要在此处手动定义 MCORE 宏 */

static unsigned g_multi_tp_requested_workers;
static multi_tp_runtime *g_multi_tp_active_runtime;
extern unsigned int portmask;
extern struct rte_mempool *l2fwd_pktmbuf_pool;

#ifdef MCORE
/* CPU亲和性设置函数：将线程绑定到指定的CPU核心 */
static int set_thread_affinity(pthread_t thread, int cpu_id)
{
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);
    
    int rc = pthread_setaffinity_np(thread, sizeof(cpu_set_t), &cpuset);
    if (rc != 0) {
        printf("Failed to set thread affinity to CPU %d: %s\n", 
               cpu_id, strerror(rc));
        return -1;
    }
    printf("Thread bound to CPU %d\n", cpu_id);
    return 0;
}
#endif /* MCORE */

/* 设置当前线程名，便于 top -H / ps -T / pidstat -t 区分 Multi-TP 业务线程。
 * Linux comm 最长 15 字节（不含结尾 \0）。 */
static void multi_tp_set_current_thread_name(const char *name)
{
    int rc = pthread_setname_np(pthread_self(), name);
    if (rc != 0)
    {
        printf("Warning: pthread_setname_np(%s) failed: %s\n",
               name, strerror(rc));
    }
}

/* 概念定义：
 * 1. runtime：multi_tp_runtime，表示外层多线程调度框架本身，管理 RX/TX
 *    线程、worker 线程、各类 ring 和全局统计。
 * 2. active runtime：当前正在对全进程生效的 multi_tp_runtime，通过
 *    g_multi_tp_active_runtime 暴露给旧发送路径和配置刷新路径。
 * 3. context：协议栈运行时上下文。对 legacy TP/UDP 来说，一份 context
 *    就是一套独立的 socket、route、timer、scheduler 状态。
 * 4. legacy runtime：某个 worker 私有的一份 scps_runtime_context，
 *    专门供旧协议栈代码运行。 */

/* 收包分发阶段的 flow 归一化工具
 * 1. 功能：
 *    把双向 TCP/UDP 流归一化为同一个 key，避免正反方向落到不同 worker。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_ingress_from_mbuf() 调用。
 * 3. 调用者功能：
 *    multi_tp_ingress_from_mbuf() 负责把 DPDK mbuf 转成运行时统一的 ingress 包。 */
static void multi_tp_normalize_key(multi_tp_flow_key *key,
                                   uint32_t src_addr,
                                   uint32_t dst_addr,
                                   uint16_t src_port,
                                   uint16_t dst_port,
                                   uint8_t proto)
{
    if ((src_addr < dst_addr) ||
        (src_addr == dst_addr && src_port <= dst_port))
    {
        key->addr_lo = src_addr;
        key->addr_hi = dst_addr;
        key->port_lo = src_port;
        key->port_hi = dst_port;
    }
    else
    {
        key->addr_lo = dst_addr;
        key->addr_hi = src_addr;
        key->port_lo = dst_port;
        key->port_hi = src_port;
    }
    key->proto = proto;
}

static uint32_t multi_tp_hash_key(const multi_tp_flow_key *key)
{
    uint32_t hash = 2166136261u;
    const uint8_t *bytes = (const uint8_t *)key;
    size_t i;

    for (i = 0; i < sizeof(*key); i++)
    {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static void multi_tp_ring_name(char *buffer,
                               size_t buffer_len,
                               const char *prefix,
                               unsigned worker_id)
{
    snprintf(buffer, buffer_len, "%s_%u", prefix, worker_id);
}

static multi_tp_ctrl_msg *multi_tp_alloc_ctrl_msg(multi_tp_ctrl_type type,
                                                  uint64_t config_generation)
{
    multi_tp_ctrl_msg *msg;

    msg = (multi_tp_ctrl_msg *)my_malloc(sizeof(*msg));
    if (msg == NULL)
    {
        return NULL;
    }

    msg->type = type;
    msg->config_generation = config_generation;
    return msg;
}

/* worker 控制面初始化
 * 1. 功能：
 *    初始化 worker 的轻量级 proto_ctx，标记 worker 已经可工作，并保存
 *    当前配置快照。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_worker_poll_ctrl() 调用。
 * 3. 调用者功能：
 *    multi_tp_worker_poll_ctrl() 负责消费 ctrl_ring 上的 INIT/RELOAD/STOP
 *    控制消息。 */
static void multi_tp_proto_ctx_init(multi_tp_worker_ctx *worker,
                                    uint64_t config_generation)
{
    scps_runtime_context *runtime;
    scps_runtime_context *saved_runtime;
    GW_ifs *src_gw_cfg;

    if (worker == NULL)
    {
        return;
    }

    /* 这里只初始化 worker 的轻量级运行摘要：
     * 标记该 worker 已可接收业务包，并记录当前配置快照。 */
    memset(&worker->proto_ctx, 0, sizeof(worker->proto_ctx));
    worker->proto_ctx.worker_id = worker->worker_id;
    worker->proto_ctx.initialized = true;
    worker->proto_ctx.config_generation = config_generation;
    src_gw_cfg = multi_tp_legacy_bridge_template_gw_ifs_ref();
    memcpy(&worker->proto_ctx.gw_cfg,
           src_gw_cfg,
           sizeof(worker->proto_ctx.gw_cfg));
    printf("PROTO_CTX_INIT: worker=%u gen=%" PRIu64 " src_aif=%d src_bif=%d dst_aif=%d dst_bif=%d\n",
           worker->worker_id,
           config_generation,
           src_gw_cfg->aif_divport,
           src_gw_cfg->bif_divport,
           worker->proto_ctx.gw_cfg.aif_divport,
           worker->proto_ctx.gw_cfg.bif_divport);
    runtime = (scps_runtime_context *)worker->legacy_runtime;
    if (runtime != NULL)
    {
        saved_runtime = scps_runtime_context_current();
        scps_runtime_context_set(runtime);
        gw_ifs = worker->proto_ctx.gw_cfg;
        printf("PROTO_CTX_INIT_APPLY: worker=%u gen=%" PRIu64 " runtime_aif=%d runtime_bif=%d\n",
               worker->worker_id,
               config_generation,
               gw_ifs.aif_divport,
               gw_ifs.bif_divport);
        scps_runtime_context_set(saved_runtime);
        runtime->config_generation = config_generation;
    }
}

static void multi_tp_proto_ctx_reload(multi_tp_worker_ctx *worker,
                                      uint64_t config_generation)
{
    scps_runtime_context *runtime;
    scps_runtime_context *saved_runtime;
    GW_ifs *src_gw_cfg;

    if (worker == NULL)
    {
        return;
    }

    worker->proto_ctx.config_generation = config_generation;
    src_gw_cfg = multi_tp_legacy_bridge_template_gw_ifs_ref();
    memcpy(&worker->proto_ctx.gw_cfg,
           src_gw_cfg,
           sizeof(worker->proto_ctx.gw_cfg));
    printf("PROTO_CTX_RELOAD: worker=%u gen=%" PRIu64 " src_aif=%d src_bif=%d dst_aif=%d dst_bif=%d\n",
           worker->worker_id,
           config_generation,
           src_gw_cfg->aif_divport,
           src_gw_cfg->bif_divport,
           worker->proto_ctx.gw_cfg.aif_divport,
           worker->proto_ctx.gw_cfg.bif_divport);
    runtime = (scps_runtime_context *)worker->legacy_runtime;
    if (runtime != NULL)
    {
        saved_runtime = scps_runtime_context_current();
        scps_runtime_context_set(runtime);
        gw_ifs = worker->proto_ctx.gw_cfg;
        printf("PROTO_CTX_RELOAD_APPLY: worker=%u gen=%" PRIu64 " runtime_aif=%d runtime_bif=%d\n",
               worker->worker_id,
               config_generation,
               gw_ifs.aif_divport,
               gw_ifs.bif_divport);
        scps_runtime_context_set(saved_runtime);
        runtime->config_generation = config_generation;
    }
}

/* worker 控制消息处理入口
 * 1. 功能：
 *    从 ctrl_ring 读取控制消息，完成 worker 初始化、配置刷新和停止控制。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_worker_main() 调用。
 * 3. 调用者功能：
 *    multi_tp_worker_main() 是 worker 主循环，负责调度控制消息、业务包和
 *    维护逻辑。 */
static void multi_tp_worker_poll_ctrl(multi_tp_worker_ctx *worker)
{
    multi_tp_ctrl_msg *msg = NULL;

    if (worker == NULL || worker->ctrl_ring == NULL)
    {
        return;
    }

    /* ctrl_ring 不是走数据包，而是走控制消息：
     * 例如初始化上下文、刷新配置、通知停止。 */
    while (rte_ring_dequeue(worker->ctrl_ring, (void **)&msg) == 0)
    {
        if (msg == NULL)
        {
            continue;
        }

        worker->ctrl_messages++;
        worker->proto_ctx.ctrl_messages_seen++;

        switch (msg->type)
        {
        case MULTI_TP_CTRL_INIT_CONTEXT:
            multi_tp_proto_ctx_init(worker, msg->config_generation);
            break;
        case MULTI_TP_CTRL_RELOAD_CONFIG:
            multi_tp_proto_ctx_reload(worker, msg->config_generation);
            break;
        case MULTI_TP_CTRL_STOP:
            if (worker->stop_requested != NULL)
            {
                *(worker->stop_requested) = 1;
            }
            break;
        default:
            break;
        }

        my_free(msg);
        msg = NULL;
    }
}

/* worker 数据面处理入口
 * 1. 功能：
 *    统计包类型，然后通过 bridge 把包送入当前 worker 的 legacy runtime。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_worker_main() 调用。
 * 3. 调用者功能：
 *    multi_tp_worker_main() 从 rx_ring 取包并调度该 worker 的整个处理流程。 */
static void multi_tp_worker_handle_packet(multi_tp_worker_ctx *worker,
                                          multi_tp_ingress_pkt *pkt)
{
    int rc;

    if (worker == NULL || pkt == NULL)
    {
        return;
    }

    if (!worker->proto_ctx.initialized)
    {
        return;
    }

    worker->proto_ctx.packets_seen++;

    if (pkt->flow.proto == IPPROTO_TCP)
    {
        worker->tcp_packets++;
    }
    else if (pkt->flow.proto == IPPROTO_UDP)
    {
        worker->udp_packets++;
    }
    else
    {
        worker->other_packets++;
    }

    /* 真正的协议处理不在 runtime 里直接展开，
     * 而是通过 bridge 进入该 worker 私有的 legacy runtime。 */
    rc = multi_tp_legacy_bridge_handle_packet(worker, pkt);
    if (rc != 0)
    {
        worker->dropped_packets++;
    }
    else
    {
        multi_tp_legacy_bridge_run_maintenance(worker, false);
    }
}

/* 运行时广播控制消息
 * 1. 功能：
 *    向所有 worker 的 ctrl_ring 广播统一控制消息。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_runtime_start()、
 *    multi_tp_runtime_stop()、multi_tp_runtime_reload_active_config() 调用。
 * 3. 调用者功能：
 *    它们分别负责启动后初始化 worker、通知 worker 停止、广播配置刷新。 */
static int multi_tp_broadcast_ctrl(multi_tp_runtime *runtime,
                                   multi_tp_ctrl_type type)
{
    unsigned i;

    if (runtime == NULL)
    {
        return -1;
    }

    for (i = 0; i < runtime->worker_count; i++)
    {
        /* 给每个 worker 预先克隆私有上下文，避免等包到了再临时建协议栈状态。 */
        multi_tp_ctrl_msg *msg;

        msg = multi_tp_alloc_ctrl_msg(type, runtime->config_generation);
        if (msg == NULL)
        {
            return -1;
        }

        if (rte_ring_enqueue(runtime->workers[i].ctrl_ring, msg) < 0)
        {
            my_free(msg);
            runtime->workers[i].dropped_packets++;
            return -1;
        }
    }

    return 0;
}

int multi_tp_runtime_reload_active_config(void)
{
    multi_tp_runtime *runtime = g_multi_tp_active_runtime;

    if (runtime == NULL)
    {
        return 0;
    }

    multi_tp_legacy_bridge_sync_template_gw_ifs();
    runtime->config_generation++;
    if (multi_tp_broadcast_ctrl(runtime, MULTI_TP_CTRL_RELOAD_CONFIG) != 0)
    {
        return -1;
    }

    return 0;
}

static void multi_tp_free_tx_desc(multi_tp_tx_desc *desc)
{
    if (desc == NULL)
    {
        return;
    }

    if (desc->pkt_data != NULL)
    {
        my_free(desc->pkt_data);
    }
    my_free(desc);
}

static void multi_tp_drain_worker_rings(multi_tp_worker_ctx *worker)
{
    multi_tp_ingress_pkt *pkt = NULL;
    multi_tp_ctrl_msg *msg = NULL;

    if (worker == NULL)
    {
        return;
    }

    if (worker->rx_ring != NULL)
    {
        while (rte_ring_dequeue(worker->rx_ring, (void **)&pkt) == 0)
        {
            if (pkt != NULL)
            {
                my_free(pkt);
            }
            pkt = NULL;
        }
    }

    if (worker->ctrl_ring != NULL)
    {
        while (rte_ring_dequeue(worker->ctrl_ring, (void **)&msg) == 0)
        {
            if (msg != NULL)
            {
                my_free(msg);
            }
            msg = NULL;
        }
    }
}

static void multi_tp_drain_tx_ring(multi_tp_runtime *runtime)
{
    multi_tp_tx_desc *desc = NULL;

    if (runtime == NULL || runtime->tx_ring == NULL)
    {
        return;
    }

    while (rte_ring_dequeue(runtime->tx_ring, (void **)&desc) == 0)
    {
        multi_tp_free_tx_desc(desc);
        desc = NULL;
    }
}

static void multi_tp_dump_stats(const multi_tp_runtime *runtime)
{
    unsigned i;
    multi_tp_legacy_stats legacy_stats;

    if (runtime == NULL)
    {
        return;
    }

    printf("multi-tp runtime stats:\n");
    for (i = 0; i < runtime->worker_count; i++)
    {
        const multi_tp_worker_ctx *worker = &runtime->workers[i];

        printf("  worker %u: rx=%" PRIu64 " tcp=%" PRIu64 " udp=%" PRIu64
               " other=%" PRIu64 " dropped=%" PRIu64
               " ctrl=%" PRIu64 " proto_pkts=%" PRIu64
               " delivered=%" PRIu64 " maint=%" PRIu64 " gen=%" PRIu64 "\n",
               worker->worker_id,
               worker->rx_packets,
               worker->tcp_packets,
               worker->udp_packets,
               worker->other_packets,
               worker->dropped_packets,
               worker->ctrl_messages,
               worker->proto_ctx.packets_seen,
               worker->proto_ctx.packets_delivered,
               worker->proto_ctx.maintenance_runs,
               worker->proto_ctx.config_generation);
    }

    multi_tp_legacy_bridge_get_stats(&legacy_stats);
    printf("  legacy bridge: init=%" PRIu64 " tcp=%" PRIu64 " udp=%" PRIu64
           " other=%" PRIu64 " maint=%" PRIu64
           " init_fail=%" PRIu64 " pkt_fail=%" PRIu64 "\n",
           legacy_stats.init_calls,
           legacy_stats.tcp_calls,
           legacy_stats.udp_calls,
           legacy_stats.other_calls,
           legacy_stats.maintenance_calls,
           legacy_stats.init_failures,
           legacy_stats.packet_failures);
    printf("  tx path: enqueued=%" PRIu64 " sent=%" PRIu64 " dropped=%" PRIu64 "\n",
           runtime->tx_enqueued,
           runtime->tx_sent,
           runtime->tx_dropped);
}

/* worker 主循环
 * 1. 功能：
 *    处理 ctrl_ring、处理本 worker 名下的 ingress 包、空闲时跑 maintenance。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_runtime_start() 通过
 *    pthread_create() 启动。
 * 3. 调用者功能：
 *    multi_tp_runtime_start() 负责把整个 multi-TP runtime 从“已初始化”
 *    推进到“线程已启动”的工作状态。 */
static void *multi_tp_worker_main(void *opaque)
{
    multi_tp_worker_ctx *worker = (multi_tp_worker_ctx *)opaque;
    bool init_wait_logged = false;
    char thread_name[16];

    snprintf(thread_name, sizeof(thread_name), "mt-w%u", worker->worker_id);
    multi_tp_set_current_thread_name(thread_name);

    /* worker 主循环：
     * 1. 先处理控制消息
     * 2. 再处理分配给自己的 flow 分片
     * 3. 空闲时驱动定时器/维护逻辑 */
    while (worker->stop_requested == NULL || !(*worker->stop_requested))
    {
        multi_tp_ingress_pkt *pkt = NULL;

        multi_tp_worker_poll_ctrl(worker);

        if (rte_ring_dequeue(worker->rx_ring, (void **)&pkt) < 0)
        {
            multi_tp_legacy_bridge_run_maintenance(worker, false);
            if (!worker->proto_ctx.initialized && !init_wait_logged)
            {
                printf("multi-TP worker %u waiting for INIT_CONTEXT\n",
                       worker->worker_id);
                init_wait_logged = true;
            }
            usleep(1000);
            continue;
        }

        if (pkt == NULL)
        {
            continue;
        }

        worker->rx_packets++;
        if (worker->rx_packets == 1)
        {
            printf("multi-TP worker %u received first packet on port %u\n",
                   worker->worker_id,
                   pkt->ingress_port);
        }
        multi_tp_worker_handle_packet(worker, pkt);
        my_free(pkt);
    }

    multi_tp_worker_poll_ctrl(worker);
    return NULL;
}

/* TX 专用线程入口
 * 1. 功能：
 *    从共享 tx_ring 取出发送描述符，申请 mbuf，并统一调用 DPDK TX 发包。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_runtime_start() 通过
 *    pthread_create() 启动。
 * 3. 调用者功能：
 *    multi_tp_runtime_start() 在启动阶段先拉起 TX 线程，保证 worker 后续
 *    只要入队发送请求，就一定有消费者处理。 */
static void *multi_tp_tx_main(void *opaque)
{
    multi_tp_runtime *runtime = (multi_tp_runtime *)opaque;
    bool first_tx_logged = false;

    multi_tp_set_current_thread_name("mt-tx");
    bool first_tx_drop_logged = false;
    bool first_ipv4_tx_logged = false;

    /* TX 被集中到一个线程里统一处理：
     * worker 只负责提交发送描述符，不直接碰 DPDK TX。 */
    while (!runtime->stop_requested)
    {
        multi_tp_tx_desc *desc = NULL;
        struct rte_mbuf *mbuf;
        int sent;

        if (rte_ring_dequeue(runtime->tx_ring, (void **)&desc) < 0)
        {
            usleep(1000);
            continue;
        }

        if (desc == NULL)
        {
            continue;
        }

        if (desc->pkt_data == NULL || desc->pkt_len == 0)
        {
            my_free(desc);
            continue;
        }

        if (desc->send_time_us > 0)
        {
            uint64_t now_us = get_time_us();

            if (desc->send_time_us > now_us)
            {
                uint64_t delay_us = desc->send_time_us - now_us;

                if (delay_us > 1000)
                {
                    usleep((useconds_t)delay_us);
                }
            }
        }

        mbuf = rte_pktmbuf_alloc(l2fwd_pktmbuf_pool);
        if (mbuf == NULL)
        {
            runtime->tx_dropped++;
            multi_tp_free_tx_desc(desc);
            continue;
        }

        rte_memcpy(rte_pktmbuf_mtod(mbuf, void *), desc->pkt_data, desc->pkt_len);
        mbuf->nb_segs = 1;
        mbuf->next = NULL;
        mbuf->pkt_len = desc->pkt_len;
        mbuf->data_len = desc->pkt_len;

        sent = rte_eth_tx_burst(desc->egress_port, 0, &mbuf, 1);
        if (unlikely(sent < 1))
        {
            runtime->tx_dropped++;
            if (!first_tx_drop_logged)
            {
                printf("multi-TP TX failed first send on port %u len=%u\n",
                       desc->egress_port,
                       desc->pkt_len);
                first_tx_drop_logged = true;
            }
            rte_pktmbuf_free(mbuf);
        }
        else
        {
            uint16_t ether_type = 0;

            runtime->tx_sent += (uint64_t)sent;
            if (desc->pkt_len >= 14)
            {
                ether_type = (uint16_t)(((uint16_t)desc->pkt_data[12] << 8) |
                                        (uint16_t)desc->pkt_data[13]);
            }
            if (!first_tx_logged)
            {
                printf("multi-TP TX sent first packet on port %u len=%u\n",
                       desc->egress_port,
                       desc->pkt_len);
                first_tx_logged = true;
            }
            if (!first_ipv4_tx_logged && ether_type == 0x0800)
            {
                printf("multi-TP TX sent first IPv4 packet on port %u len=%u\n",
                       desc->egress_port,
                       desc->pkt_len);
                first_ipv4_tx_logged = true;
            }
        }

        multi_tp_free_tx_desc(desc);
    }

    return NULL;
}

/* TX 描述符入队
 * 1. 功能：
 *    把待发包描述符放入 active runtime 的共享 tx_ring。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_runtime_enqueue_tx_copy()、
 *    multi_tp_runtime_enqueue_tx_owned()、multi_tp_runtime_enqueue_tx_owned_at()
 *    调用。
 * 3. 调用者功能：
 *    这三个函数分别负责“复制数据后入队”“移交 buffer 所有权后入队”
 *    “指定发送时刻后入队”。 */
static int multi_tp_runtime_enqueue_tx_desc(multi_tp_runtime *runtime,
                                            multi_tp_tx_desc *desc)
{
    static int first_tx_enqueue_logged = 0;
    static int tx_enqueue_fail_logged = 0;
    static int tx_enqueue_log_count = 0;

    if (runtime == NULL || desc == NULL || runtime->tx_ring == NULL)
    {
        return -1;
    }

    if (tx_enqueue_log_count < 300)
    {
        printf("MULTI_TP_TX_ENQUEUE: port=%u len=%u send_time=%" PRIu64 "\n",
               desc->egress_port,
               desc->pkt_len,
               desc->send_time_us);
        tx_enqueue_log_count++;
    }

    if (__sync_bool_compare_and_swap(&first_tx_enqueue_logged, 0, 1))
    {
        printf("multi-TP TX enqueued first packet for port %u len=%u\n",
               desc->egress_port,
               desc->pkt_len);
    }

    if (rte_ring_enqueue(runtime->tx_ring, desc) < 0)
    {
        runtime->tx_dropped++;
        if (__sync_bool_compare_and_swap(&tx_enqueue_fail_logged, 0, 1))
        {
            printf("multi-TP TX enqueue failed for port %u len=%u\n",
                   desc->egress_port,
                   desc->pkt_len);
        }
        return -1;
    }
    runtime->tx_enqueued++;
    return 0;
}

/* RX 分发线程入口
 * 1. 功能：
 *    从 DPDK 收包，构造 ingress 包，按 flow 选择 worker 并入其 rx_ring。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_runtime_start() 通过
 *    pthread_create() 启动。
 * 3. 调用者功能：
 *    multi_tp_runtime_start() 在 worker 和 TX 路径准备好之后，再启动 RX，
 *    避免启动阶段收包先于消费者就绪。 */
static void *multi_tp_rx_dispatch_main(void *opaque)
{
    multi_tp_runtime *runtime = (multi_tp_runtime *)opaque;
    struct rte_mbuf *pkts_burst[MAX_PKT_BURST];
    bool first_rx_logged = false;

    multi_tp_set_current_thread_name("mt-rx");

    /* RX 线程尽量保持“薄”：
     * 只负责收包、提取 flow 身份、选择 worker、入队。
     * 具体协议处理放到 worker 中完成。 */
    while (!runtime->stop_requested)
    {
        uint16_t portid;
        bool received_any = false;

        RTE_ETH_FOREACH_DEV(portid)
        {
            uint16_t nb_rx_pkts;
            uint16_t j;

            if ((portmask & (1u << portid)) == 0)
            {
                continue;
            }

            nb_rx_pkts = rte_eth_rx_burst(portid, 0, pkts_burst, MAX_PKT_BURST);
            if (nb_rx_pkts == 0)
            {
                continue;
            }

            received_any = true;
            if (!first_rx_logged)
            {
                printf("multi-TP RX received first burst on port %u\n", portid);
                first_rx_logged = true;
            }
            for (j = 0; j < nb_rx_pkts; j++)
            {
                struct rte_mbuf *mbuf = pkts_burst[j];
                multi_tp_ingress_pkt *pkt;

                pkt = (multi_tp_ingress_pkt *)my_malloc(sizeof(*pkt));
                if (pkt == NULL)
                {
                    rte_pktmbuf_free(mbuf);
                    continue;
                }

                if (multi_tp_ingress_from_mbuf(mbuf, pkt) == 0)
                {
                    if (multi_tp_dispatch_packet(runtime, mbuf, pkt) < 0)
                    {
                        my_free(pkt);
                    }
                }
                else
                {
                    my_free(pkt);
                }
                rte_pktmbuf_free(mbuf);
            }
        }

        if (!received_any)
        {
            usleep(1000);
        }
    }

    return NULL;
}

int multi_tp_parse_workers_arg(const char *arg)
{
    const char *value = NULL;
    int workers = 0;

    if (arg == NULL)
    {
        return 0;
    }

    if (strncmp(arg, "--multi-tp-workers=", 19) == 0)
    {
        value = arg + 19;
    }
    else if (strcmp(arg, "--multi-tp-workers") == 0)
    {
        /*
         * The two-token form will be handled by the caller.
         */
        return -1;
    }
    else
    {
        return 0;
    }

    if (value == NULL || *value == '\0')
    {
        return -1;
    }

    while (*value)
    {
        if (!isdigit((unsigned char)*value))
        {
            return -1;
        }
        workers = (workers * 10) + (*value - '0');
        value++;
    }

    if (workers < 0 || workers > MULTI_TP_MAX_WORKERS)
    {
        return -1;
    }

    g_multi_tp_requested_workers = (unsigned)workers;
    return workers;
}

/* 命令行开关写入点
 * 1. 功能：
 *    记录用户请求的 worker 数量，等 main() 判断是否进入 multi-TP 模式。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/dpdkinit.c 中的 parse_args() 调用。
 * 3. 调用者功能：
 *    parse_args() 负责解析 --multi-tp-workers=N 等命令行参数。 */
void multi_tp_set_requested_workers(unsigned worker_count)
{
    if (worker_count > MULTI_TP_MAX_WORKERS)
    {
        worker_count = MULTI_TP_MAX_WORKERS;
    }
    g_multi_tp_requested_workers = worker_count;
}

bool multi_tp_is_requested(void)
{
    return g_multi_tp_requested_workers > 0;
}

unsigned multi_tp_requested_workers(void)
{
    return g_multi_tp_requested_workers;
}

unsigned multi_tp_flow_to_worker(const multi_tp_runtime *runtime,
                                 const multi_tp_flow_key *key)
{
    uint32_t hash;

    if (runtime == NULL || key == NULL || runtime->worker_count == 0)
    {
        return 0;
    }

    hash = multi_tp_hash_key(key);
    return hash % runtime->worker_count;
}

/* 收包阶段：mbuf 到 ingress 包的翻译器
 * 1. 功能：
 *    从 DPDK mbuf 中抽取端口、时间戳、IPv4/L4 信息，并生成 flow key。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_rx_dispatch_main() 调用。
 * 3. 调用者功能：
 *    multi_tp_rx_dispatch_main() 负责批量收包后逐个构造内部 ingress 表示。 */
int multi_tp_ingress_from_mbuf(struct rte_mbuf *mbuf, multi_tp_ingress_pkt *pkt)
{
    struct rte_ether_hdr *eth_hdr;
    struct rte_ipv4_hdr *ipv4_hdr;
    uint8_t *l4_hdr;
    uint16_t ether_type;
    uint32_t src_addr;
    uint32_t dst_addr;
    uint16_t src_port = 0;
    uint16_t dst_port = 0;
    static int short_pkt_logged = 0;
    static int non_ipv4_logged = 0;
    static int bad_ipv4_logged = 0;
    static int first_ipv4_logged = 0;

    if (mbuf == NULL || pkt == NULL)
    {
        return -1;
    }

    /* 先把 DPDK mbuf 转成运行时统一的 ingress 包表示，
     * 后续 worker 都围绕这个结构体处理。 */
    memset(pkt, 0, sizeof(*pkt));
    pkt->ingress_port = mbuf->port;
    pkt->divert_port_number = -1;
    pkt->pkt_len = (uint16_t)RTE_MIN((uint32_t)rte_pktmbuf_pkt_len(mbuf),
                                     (uint32_t)sizeof(pkt->data));
    pkt->timestamp_us = get_time_us();
    pkt->rss_hash = mbuf->hash.rss;

    rte_memcpy(pkt->data, rte_pktmbuf_mtod(mbuf, void *), pkt->pkt_len);

    if (pkt->pkt_len < sizeof(*eth_hdr))
    {
        if (__sync_bool_compare_and_swap(&short_pkt_logged, 0, 1))
        {
            printf("multi-TP RX dropped short L2 packet len=%u on port %u\n",
                   pkt->pkt_len,
                   pkt->ingress_port);
        }
        return -1;
    }

    eth_hdr = (struct rte_ether_hdr *)pkt->data;
    rte_memcpy(pkt->dst_mac_addr,
               eth_hdr->d_addr.addr_bytes,
               sizeof(pkt->dst_mac_addr));
    rte_memcpy(pkt->src_mac_addr,
               eth_hdr->s_addr.addr_bytes,
               sizeof(pkt->src_mac_addr));
    ether_type = rte_be_to_cpu_16(eth_hdr->ether_type);
    pkt->ether_type = ether_type;
    if (ether_type != RTE_ETHER_TYPE_IPV4)
    {
        if (__sync_bool_compare_and_swap(&non_ipv4_logged, 0, 1))
        {
            printf("multi-TP RX saw non-IPv4 ether_type=0x%04x on port %u\n",
                   ether_type,
                   pkt->ingress_port);
        }
        return 0;
    }

    if (pkt->pkt_len < sizeof(*eth_hdr) + sizeof(*ipv4_hdr))
    {
        if (__sync_bool_compare_and_swap(&bad_ipv4_logged, 0, 1))
        {
            printf("multi-TP RX dropped runt IPv4 frame len=%u on port %u\n",
                   pkt->pkt_len,
                   pkt->ingress_port);
        }
        return -1;
    }

    ipv4_hdr = (struct rte_ipv4_hdr *)(pkt->data + sizeof(*eth_hdr));
    if ((ipv4_hdr->version_ihl >> 4) != 4)
    {
        if (__sync_bool_compare_and_swap(&bad_ipv4_logged, 0, 1))
        {
            printf("multi-TP RX dropped invalid IPv4 version=0x%x on port %u\n",
                   (unsigned)(ipv4_hdr->version_ihl >> 4),
                   pkt->ingress_port);
        }
        return -1;
    }

    l4_hdr = ((uint8_t *)ipv4_hdr) + ((ipv4_hdr->version_ihl & 0x0f) * 4);
    if (l4_hdr > (pkt->data + pkt->pkt_len))
    {
        return -1;
    }

    src_addr = rte_be_to_cpu_32(ipv4_hdr->src_addr);
    dst_addr = rte_be_to_cpu_32(ipv4_hdr->dst_addr);

    if (ipv4_hdr->next_proto_id == IPPROTO_TCP)
    {
        struct rte_tcp_hdr *tcp_hdr;

        if ((size_t)(pkt->data + pkt->pkt_len - l4_hdr) < sizeof(*tcp_hdr))
        {
            return -1;
        }
        tcp_hdr = (struct rte_tcp_hdr *)l4_hdr;
        src_port = rte_be_to_cpu_16(tcp_hdr->src_port);
        dst_port = rte_be_to_cpu_16(tcp_hdr->dst_port);
    }
    else if (ipv4_hdr->next_proto_id == IPPROTO_UDP)
    {
        struct rte_udp_hdr *udp_hdr;

        if ((size_t)(pkt->data + pkt->pkt_len - l4_hdr) < sizeof(*udp_hdr))
        {
            return -1;
        }
        udp_hdr = (struct rte_udp_hdr *)l4_hdr;
        src_port = rte_be_to_cpu_16(udp_hdr->src_port);
        dst_port = rte_be_to_cpu_16(udp_hdr->dst_port);
    }

    /* 这里把双向 flow 归一化为同一个 key，
     * 这样连接正反两个方向通常都会落到同一个 worker。 */
    pkt->is_ipv4 = true;
    if (__sync_bool_compare_and_swap(&first_ipv4_logged, 0, 1))
    {
        printf("multi-TP RX parsed first IPv4 packet proto=%u sport=%u dport=%u\n",
               (unsigned)ipv4_hdr->next_proto_id,
               src_port,
               dst_port);
    }
    multi_tp_normalize_key(&pkt->flow,
                           src_addr,
                           dst_addr,
                           src_port,
                           dst_port,
                           ipv4_hdr->next_proto_id);
    return 0;
}

/* 收包阶段：按 flow 分发到 worker
 * 1. 功能：
 *    用一致性哈希选择目标 worker，并把 ingress 包放入该 worker 的 rx_ring。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_runtime.c 中的 multi_tp_rx_dispatch_main() 调用。
 * 3. 调用者功能：
 *    multi_tp_rx_dispatch_main() 在完成 mbuf 解析后，把包真正投递给 worker。 */
int multi_tp_dispatch_packet(multi_tp_runtime *runtime,
                             const struct rte_mbuf *mbuf,
                             multi_tp_ingress_pkt *pkt)
{
    unsigned worker_id;
    int rc;
    static int first_dispatch_logged = 0;
    static int dispatch_fail_logged = 0;

    (void)mbuf;

    if (runtime == NULL || pkt == NULL || runtime->worker_count == 0)
    {
        return -1;
    }

    /* 按 flow 一致性哈希选择目标 worker。 */
    worker_id = multi_tp_flow_to_worker(runtime, &pkt->flow);
    if (__sync_bool_compare_and_swap(&first_dispatch_logged, 0, 1))
    {
        printf("multi-TP dispatch mapped first packet to worker %u\n",
               worker_id);
    }
    rc = rte_ring_enqueue(runtime->workers[worker_id].rx_ring, pkt);
    if (rc < 0)
    {
        runtime->workers[worker_id].dropped_packets++;
        if (__sync_bool_compare_and_swap(&dispatch_fail_logged, 0, 1))
        {
            printf("multi-TP dispatch failed enqueue to worker %u\n",
                   worker_id);
        }
        return -1;
    }
    return 0;
}

/* 启动阶段：runtime 外壳初始化
 * 1. 功能：
 *    创建共享 tx_ring，以及每个 worker 私有的 rx_ring/ctrl_ring。
 * 2. 被哪个文件哪个函数调用：
 *    被 apps/gateway.c 中的 main() 调用。
 * 3. 调用者功能：
 *    main() 在确认开启 multi-TP 后，先初始化 runtime 结构体外壳。 */
int multi_tp_runtime_init(multi_tp_runtime *runtime, unsigned worker_count)
{
    char ring_name[64];
    unsigned i;

    if (runtime == NULL || worker_count == 0 ||
        worker_count > MULTI_TP_MAX_WORKERS)
    {
        return -1;
    }

    /* 先搭最外层 runtime 外壳：
     * 一个共享 tx_ring，每个 worker 各自一对 rx/ctrl ring。 */
    /* 先整体清零，保证后续如果半路失败，destroy 看到的也是可安全回收的状态。 */
    memset(runtime, 0, sizeof(*runtime));

    /* 记录 worker 数量；后续会据此创建同样数量的线程和私有 ring。 */
    /* 保存 worker 数量，后面创建线程和私有 ring 都按这个数量展开。 */
    runtime->worker_count = worker_count;

    /* 配置代号从 1 起步；后续如果有配置热更新，会通过 generation 递增区分。 */
    /* 配置版本从 1 起步，后续 reload 用 generation 递增区分新旧配置。 */
    runtime->config_generation = 1;

    snprintf(ring_name, sizeof(ring_name), "multi_tp_tx_ring");

    /* 全局共享 tx_ring：
     * 所有 worker 都往这里提交发送描述符，由专门的 TX 线程统一出队发包。 */
    /* 创建全局共享 tx_ring：所有 worker 的发包请求都先汇聚到这里。 */
    runtime->tx_ring = rte_ring_create(ring_name,
                                       MULTI_TP_RING_SIZE,
                                       rte_socket_id(),
                                       0);
    if (runtime->tx_ring == NULL)
    {
        return -1;
    }

    for (i = 0; i < worker_count; i++)
    {
        multi_tp_worker_ctx *worker = &runtime->workers[i];

        /* 初始化每个 worker 的基础元数据。
         * 注意此时只是“搭壳”，还没有启动线程，也还没有准备 legacy runtime。 */
        /* 这里只搭 worker 外壳，还没有启动线程，也还没准备私有协议栈上下文。 */
        worker->worker_id = i;
        worker->stop_requested = &runtime->stop_requested;
        worker->tx_ring = runtime->tx_ring;
        worker->proto_ctx.worker_id = i;

        multi_tp_ring_name(ring_name, sizeof(ring_name), "multi_tp_rx", i);

        /* rx_ring：RX 分发线程按 flow 选择 worker 后，把 ingress 包投递到这里。 */
        /* RX 分发线程按 flow 选中该 worker 后，把 ingress 包投递到它的 rx_ring。 */
        worker->rx_ring = rte_ring_create(ring_name,
                                          MULTI_TP_RING_SIZE,
                                          rte_socket_id(),
                                          0);
        if (worker->rx_ring == NULL)
        {
            /* 失败时走统一 destroy，回收前面已经建好的 ring。 */
            multi_tp_runtime_destroy(runtime);
            return -1;
        }

        multi_tp_ring_name(ring_name, sizeof(ring_name), "multi_tp_ctrl", i);

        /* ctrl_ring：runtime 用它给 worker 发初始化、重载配置、停止等控制消息。 */
        /* ctrl_ring 专门走 INIT/RELOAD/STOP 这类控制消息，不承载业务包。 */
        worker->ctrl_ring = rte_ring_create(ring_name,
                                            MULTI_TP_RING_SIZE,
                                            rte_socket_id(),
                                            0);
        if (worker->ctrl_ring == NULL)
        {
            /* 同样回到统一清理路径，避免半初始化泄漏。 */
            multi_tp_runtime_destroy(runtime);
            return -1;
        }
    }

    return 0;
}

/* 启动阶段：真正拉起 multi-TP runtime
 * 1. 功能：
 *    发布 active runtime、初始化模板 legacy runtime、为每个 worker 克隆
 *    私有 runtime，并启动 TX/worker/RX 线程。
 * 2. 被哪个文件哪个函数调用：
 *    被 apps/gateway.c 中的 main() 调用。
 * 3. 调用者功能：
 *    main() 在 runtime 外壳创建完成后，调用这里让多线程系统进入运行态。 */
int multi_tp_runtime_start(multi_tp_runtime *runtime)
{
    unsigned i;
#ifdef MCORE
    int available_cpus;
    int required_cpus;
#endif

    if (runtime == NULL || runtime->worker_count == 0)
    {
        return -1;
    }

#ifdef MCORE
    /* 检查可用的CPU核心数量 */
    available_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    required_cpus = 2 + runtime->worker_count; /* RX + TX + workers */
    
    printf("CPU affinity setup: available=%d, required=%d (RX + TX + %u workers)\n",
           available_cpus, required_cpus, runtime->worker_count);
    
    if (available_cpus < required_cpus)
    {
        printf("Warning: Need %d CPUs but only %d available. "
               "Some threads will share CPUs.\n",
               required_cpus, available_cpus);
    }
#else
    printf("Multi-core CPU affinity is DISABLED (MCORE not defined)\n");
#endif

    /* active runtime 一旦发布出去，旧发送路径就能检测到：
     * 当前已进入 multi-TP 模式，应改走 tx_ring，而不是直接发包。 */
    /* start 前先清掉停止标记，允许线程主循环真正跑起来。 */
    runtime->stop_requested = 0;
    g_multi_tp_active_runtime = runtime;

    /* 先构造一份“模板 legacy runtime”，
     * 再为每个 worker 克隆出私有 runtime；
     * 这样真正收包前，每个 worker 都已经有自己的协议上下文。 */
    /* 先准备 legacy bridge 模板，worker 的私有 runtime/context 都从这里派生。 */
    if (multi_tp_legacy_bridge_init() != 0)
    {
        g_multi_tp_active_runtime = NULL;
        return -1;
    }
    printf("multi-TP: legacy bridge template initialized,907\n");
    for (i = 0; i < runtime->worker_count; i++)
    {
        /* 这里为每个 worker 预先克隆一份私有 scps_runtime_context。
         * 后面包真正到来时，tp_Handler()/udp_Handler() 就会绑定到这份 context 上运行。 */
        if (multi_tp_legacy_bridge_prepare_worker(&runtime->workers[i]) != 0)
        {
            g_multi_tp_active_runtime = NULL;
            return -1;
        }
    }
    printf("multi-TP: all legacy workers initialized,916\n");
    /* 启动顺序刻意安排为：
     * TX -> worker -> RX
     * 这样 RX 真正放流量进来时，消费者和发包路径都已经准备好了。 */
    /* 启动顺序是 TX -> worker -> RX，确保收包前发送和消费路径都已经就绪。 */
    /* 创建并绑定TX线程到CPU 1 */
    if (pthread_create(&runtime->tx_thread, NULL, multi_tp_tx_main, runtime) != 0)
    {
        g_multi_tp_active_runtime = NULL;
        return -1;
    }
    runtime->tx_thread_started = true;
#ifdef MCORE
    if (set_thread_affinity(runtime->tx_thread, 1) != 0)
    {
        printf("Warning: Failed to bind TX thread to CPU 1\n");
    }
#endif
    printf("multi-TP: TX thread  has started,926\n");

    for (i = 0; i < runtime->worker_count; i++)
    {
        /* 启动 worker 线程。它们起来后会先看 ctrl_ring，
         * 收到 INIT_CONTEXT 后才正式进入稳定工作状态。 */
        /* worker 线程先起来，但要收到 INIT_CONTEXT 后才算正式进入可工作状态。 */
        if (pthread_create(&runtime->workers[i].thread,
                           NULL,
                           multi_tp_worker_main,
                           &runtime->workers[i]) != 0)
        {
            /* 启动中途失败时只拉起停止标记，已启动线程后续由 destroy/join 收尾。 */
            runtime->stop_requested = 1;
            g_multi_tp_active_runtime = NULL;
            return -1;
        }
        runtime->workers[i].thread_started = true;
        
#ifdef MCORE
        /* 绑定worker i到CPU (i + 2) */
        if (set_thread_affinity(runtime->workers[i].thread, i + 2) != 0)
        {
            printf("Warning: Failed to bind worker %u to CPU %u\n", i, i + 2);
        }
#endif
    }
    printf("multi-TP: all worker threads have started,943\n");

    /* RX 最后启动。此时 worker 和 TX 都已经准备好，避免包先到而消费者未就绪。 */
    /* RX 最后启动，避免包先到而 worker/TX 还没准备好。 */
    /* 创建并绑定RX线程到CPU 0 */
    if (pthread_create(&runtime->rx_thread, NULL, multi_tp_rx_dispatch_main, runtime) != 0)
    {
        runtime->stop_requested = 1;
        g_multi_tp_active_runtime = NULL;
        return -1;
    }
    runtime->rx_thread_started = true;
#ifdef MCORE
    if (set_thread_affinity(runtime->rx_thread, 0) != 0)
    {
        printf("Warning: Failed to bind RX thread to CPU 0\n");
    }
#endif
    printf("multi-TP: RX thread has started,953\n");

    /* 所有线程就绪后，再广播 INIT_CONTEXT，
     * 正式把 worker 标记为“可工作”状态。 */
    /* 等线程都已经在位后，再广播 INIT_CONTEXT，统一切到“可处理业务”状态。 */
    if (multi_tp_broadcast_ctrl(runtime, MULTI_TP_CTRL_INIT_CONTEXT) != 0)
    {
        runtime->stop_requested = 1;
        g_multi_tp_active_runtime = NULL;
        return -1;
    }
    printf("multi-TP: all threads initialized,963\n");
    
#ifdef MCORE
    /* 打印CPU绑定信息 */
    printf("Multi-TP runtime started with CPU affinity:\n");
    printf("  RX thread  -> CPU 0\n");
    printf("  TX thread  -> CPU 1\n");
    for (i = 0; i < runtime->worker_count; i++)
    {
        printf("  Worker %u   -> CPU %u\n", i, i + 2);
    }
#endif
    
    return 0;
}

/* 运行时停止请求入口
 * 1. 功能：
 *    广播 STOP 控制消息并置位 stop_requested。
 * 2. 被哪个文件哪个函数调用：
 *    被 apps/gateway.c 中的 multi_tp_signal_handler() 调用。
 * 3. 调用者功能：
 *    multi_tp_signal_handler() 响应 SIGINT/SIGTERM，把进程从运行态推进到停止态。 */
void multi_tp_runtime_stop(multi_tp_runtime *runtime)
{
    if (runtime == NULL)
    {
        return;
    }
    multi_tp_broadcast_ctrl(runtime, MULTI_TP_CTRL_STOP);
    /* destroy 既承担正常退出，也承担启动失败回滚，所以先统一发出停止意图。 */
    runtime->stop_requested = 1;
}

/* 运行时销毁入口
 * 1. 功能：
 *    回收线程、drain 各类 ring、释放 worker 的 legacy runtime 和统计输出。
 * 2. 被哪个文件哪个函数调用：
 *    被 apps/gateway.c 中的 main() 调用。
 * 3. 调用者功能：
 *    main() 在启动失败或收到停止信号后，通过这里完成清理收尾。 */
void multi_tp_runtime_destroy(multi_tp_runtime *runtime)
{
    unsigned i;

    if (runtime == NULL)
    {
        return;
    }

    runtime->stop_requested = 1;

    /* runtime 要销毁时，先撤销 active runtime 身份，
     * 防止旧发送路径继续误以为当前仍处于 multi-TP 模式。 */
    /* 先撤销 active runtime 身份，防止旧发送路径继续往这里投递 tx_desc。 */
    if (g_multi_tp_active_runtime == runtime)
    {
        g_multi_tp_active_runtime = NULL;
    }

    /* 先等待线程退出，再回收资源，避免线程仍在访问将被释放的 ring/context。 */
    /* 必须先等线程退出，再释放 ring/context，避免线程访问悬空资源。 */
    if (runtime->rx_thread_started)
    {
        pthread_join(runtime->rx_thread, NULL);
        runtime->rx_thread_started = false;
    }
    if (runtime->tx_thread_started)
    {
        pthread_join(runtime->tx_thread, NULL);
        runtime->tx_thread_started = false;
    }
    for (i = 0; i < runtime->worker_count; i++)
    {
        if (runtime->workers[i].thread_started)
        {
            pthread_join(runtime->workers[i].thread, NULL);
            runtime->workers[i].thread_started = false;
        }
    }

    for (i = 0; i < MULTI_TP_MAX_WORKERS; i++)
    {
        /* 先清空 ring 中残留对象，再释放该 worker 的私有 legacy runtime。 */
        /* 清空残留包和控制消息，再释放该 worker 的私有 runtime 与 ring。 */
        multi_tp_drain_worker_rings(&runtime->workers[i]);
        multi_tp_legacy_bridge_release_worker(&runtime->workers[i]);
        if (runtime->workers[i].rx_ring != NULL)
        {
            rte_ring_free(runtime->workers[i].rx_ring);
            runtime->workers[i].rx_ring = NULL;
        }
        if (runtime->workers[i].ctrl_ring != NULL)
        {
            rte_ring_free(runtime->workers[i].ctrl_ring);
            runtime->workers[i].ctrl_ring = NULL;
        }
    }

    if (runtime->tx_ring != NULL)
    {
        /* 回收尚未发出的 tx_desc，然后释放共享 tx_ring。 */
        /* 共享 tx_ring 里可能还有未发送描述符，先 drain 再 free。 */
        multi_tp_drain_tx_ring(runtime);
        rte_ring_free(runtime->tx_ring);
        runtime->tx_ring = NULL;
    }

    /* 销毁前输出一次统计，便于观察 worker/bridge/TX 路径的运行情况。 */
    /* 最后打印一次统计，便于回看整个 multi-TP 运行过程。 */
    multi_tp_dump_stats(runtime);
    runtime->worker_count = 0;
}

/* 旧发送路径开关判断
 * 1. 功能：
 *    告诉旧发送路径当前是否启用了 multi-TP runtime。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/tap.c 中的 ll_tap_qk_send() 及相关发送分支调用。
 * 3. 调用者功能：
 *    这些发送函数会根据返回值决定“直接 rte_eth_tx_burst”还是“改走 tx_ring”。 */
bool multi_tp_runtime_tx_path_active(void)
{
    /* 这是旧发送路径判断“当前是否启用 multi-TP runtime”的总开关。 */
    return g_multi_tp_active_runtime != NULL &&
           g_multi_tp_active_runtime->tx_ring != NULL;
}

/* 发送阶段：复制数据后入 tx_ring
 * 1. 功能：
 *    复制一份待发数据，封装成 tx_desc，交给 TX 线程异步发出。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/tap.c 中的 ll_tap_qk_send() 调用。
 * 3. 调用者功能：
 *    ll_tap_qk_send() 是 legacy 快速发送路径，在 multi-TP 模式下改为异步入队。 */
int multi_tp_runtime_enqueue_tx_copy(uint16_t egress_port,
                                     const void *pkt_data,
                                     uint16_t pkt_len)
{
    multi_tp_tx_desc *desc;

    if (pkt_data == NULL || pkt_len == 0 || !multi_tp_runtime_tx_path_active())
    {
        return -1;
    }

    desc = (multi_tp_tx_desc *)my_malloc(sizeof(*desc));
    if (desc == NULL)
    {
        return -1;
    }

    memset(desc, 0, sizeof(*desc));
    desc->pkt_data = (uint8_t *)my_malloc(pkt_len);
    if (desc->pkt_data == NULL)
    {
        my_free(desc);
        return -1;
    }

    rte_memcpy(desc->pkt_data, pkt_data, pkt_len);
    desc->egress_port = egress_port;
    desc->pkt_len = pkt_len;
    desc->send_time_us = get_time_us();
    if (multi_tp_runtime_enqueue_tx_desc(g_multi_tp_active_runtime, desc) != 0)
    {
        my_free(desc->pkt_data);
        my_free(desc);
        return -1;
    }

    return 0;
}

/* 发送阶段：移交 buffer 所有权后入 tx_ring
 * 1. 功能：
 *    不再复制数据，直接把已有 buffer 的所有权交给 runtime 统一发送。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/tap.c 中的相关发送分支调用。
 * 3. 调用者功能：
 *    这些分支在线性化报文后，希望直接把 buffer 移交给 TX 线程消费。 */
int multi_tp_runtime_enqueue_tx_owned(uint16_t egress_port,
                                      uint8_t *pkt_data,
                                      uint16_t pkt_len)
{
    multi_tp_tx_desc *desc;

    if (pkt_data == NULL || pkt_len == 0 || !multi_tp_runtime_tx_path_active())
    {
        return -1;
    }

    desc = (multi_tp_tx_desc *)my_malloc(sizeof(*desc));
    if (desc == NULL)
    {
        return -1;
    }

    memset(desc, 0, sizeof(*desc));
    desc->egress_port = egress_port;
    desc->pkt_len = pkt_len;
    desc->send_time_us = get_time_us();
    desc->pkt_data = pkt_data;
    if (multi_tp_runtime_enqueue_tx_desc(g_multi_tp_active_runtime, desc) != 0)
    {
        my_free(desc);
        return -1;
    }

    return 0;
}

/* 发送阶段：指定发送时刻的异步入队
 * 1. 功能：
 *    把待发 buffer 和 send_time_us 一起交给 TX 线程，支持延迟发送。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/tap.c 中的定时发送分支调用。
 * 3. 调用者功能：
 *    该发送分支根据 next_send_time 控制报文节奏或整形发送时机。 */
int multi_tp_runtime_enqueue_tx_owned_at(uint16_t egress_port,
                                         uint8_t *pkt_data,
                                         uint16_t pkt_len,
                                         uint64_t send_time_us)
{
    multi_tp_tx_desc *desc;

    if (pkt_data == NULL || pkt_len == 0 || !multi_tp_runtime_tx_path_active())
    {
        return -1;
    }

    desc = (multi_tp_tx_desc *)my_malloc(sizeof(*desc));
    if (desc == NULL)
    {
        return -1;
    }

    memset(desc, 0, sizeof(*desc));
    desc->egress_port = egress_port;
    desc->pkt_len = pkt_len;
    desc->send_time_us = send_time_us;
    desc->pkt_data = pkt_data;
    if (multi_tp_runtime_enqueue_tx_desc(g_multi_tp_active_runtime, desc) != 0)
    {
        my_free(desc);
        return -1;
    }

    return 0;
}
