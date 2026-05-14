#include "multi_tp_legacy_bridge.h"

#include <pthread.h>
#include <string.h>

#include <rte_byteorder.h>
#include <rte_ether.h>
#include <rte_ip.h>

#ifndef RTE_ETHER_TYPE_IPV4
#define RTE_ETHER_TYPE_IPV4 ETHER_TYPE_IPv4
#define rte_ether_hdr ether_hdr
#define rte_ipv4_hdr ipv4_hdr
#endif

#include "ll.h"
#include "my_malloc_free.h"
#include "other_proto_handler.h"
#include "scps_runtime_context.h"
#include "scpsudp.h"
#include "thread.h"
#include "../include/dpdkinit.h"

#undef scheduler
#undef tp_allsocs
#undef udp_allsocs
#undef route_list_head
#undef def_route
#undef other_route
#undef in_data
#undef out_msg
#undef tp_now
#undef rqts_in
#undef rate_timer
#undef route_sock
#undef route_sock2
#undef route_socket_list
#undef sock_interface
#undef divert_interface
#undef timer_wheel
#undef timer_interval
#ifdef GATEWAY
#undef gw_ifs
#undef other_proto
#undef other_proto_non_ip
#undef other_proto_ipv6
#undef other_proto_initialized
#endif

extern struct _scheduler scheduler;
extern struct threads dummyStartupThread;
extern __thread struct _interface *sock_interface;
extern __thread struct _interface *divert_interface;
extern struct scps_timer_wheel timer_wheel;
extern int32_t timer_interval;
extern uint32_t get_time_us(void);
#ifdef GATEWAY
extern __thread GW_ifs gw_ifs;
#endif

static const uint64_t MULTI_TP_MAINTENANCE_INTERVAL_US = 10000;
static pthread_once_t g_multi_tp_legacy_once = PTHREAD_ONCE_INIT;
static int g_multi_tp_legacy_initialized;
static int g_multi_tp_legacy_init_failed;
static multi_tp_legacy_stats g_multi_tp_legacy_stats;
static scps_runtime_context g_multi_tp_legacy_template_runtime;

typedef int (*multi_tp_legacy_bound_fn)(multi_tp_worker_ctx *worker,
                                        scps_runtime_context *worker_runtime,
                                        void *opaque);

static struct threads *multi_tp_remap_thread_ptr(
    const scps_runtime_context *template_runtime,
    const scps_runtime_context *worker_runtime,
    struct threads *source);
void multi_tp_legacy_bridge_release_worker(multi_tp_worker_ctx *worker);

static scps_runtime_context *multi_tp_legacy_runtime_from_worker(
    multi_tp_worker_ctx *worker)
{
    if (worker == NULL)
    {
        return NULL;
    }

    return (scps_runtime_context *)worker->legacy_runtime;
}

static struct _interface *multi_tp_clone_interface(
    const struct _interface *source)
{
    struct _interface *copy;

    if (source == NULL)
    {
        return NULL;
    }

    copy = (struct _interface *)my_malloc(sizeof(*copy));
    if (copy == NULL)
    {
        return NULL;
    }

    *copy = *source;
    return copy;
}

static route *multi_tp_clone_route_chain(const route *source_head)
{
    const route *source_it;
    route *cloned_head = NULL;
    route *cloned_prev = NULL;
    unsigned depth = 0;

    for (source_it = source_head; source_it != NULL; source_it = source_it->next)
    {
        route *cloned_it;

        if (++depth > 256)
        {
            break;
        }

        cloned_it = (route *)my_malloc(sizeof(*cloned_it));
        if (cloned_it == NULL)
        {
            route *to_free = cloned_head;

            while (to_free != NULL)
            {
                route *next = to_free->next;
                my_free(to_free);
                to_free = next;
            }
            return NULL;
        }

        *cloned_it = *source_it;
        cloned_it->next = NULL;
        if (cloned_prev != NULL)
        {
            cloned_prev->next = cloned_it;
        }
        else
        {
            cloned_head = cloned_it;
        }
        cloned_prev = cloned_it;
    }

    return cloned_head;
}

static void multi_tp_free_route_chain(route *head)
{
    while (head != NULL)
    {
        route *next = head->next;
        my_free(head);
        head = next;
    }
}

static route *multi_tp_find_cloned_route(const route *template_head,
                                         const route *cloned_head,
                                         const route *source)
{
    const route *template_it;
    const route *cloned_it;

    if (template_head == NULL || cloned_head == NULL || source == NULL)
    {
        return (route *)source;
    }

    template_it = template_head;
    cloned_it = cloned_head;
    while (template_it != NULL && cloned_it != NULL)
    {
        if (template_it == source)
        {
            return (route *)cloned_it;
        }
        template_it = template_it->next;
        cloned_it = cloned_it->next;
    }

    return (route *)source;
}

static void multi_tp_remap_socket_route(struct sock_ent *sock_ent,
                                        const route *template_routes,
                                        const route *worker_routes)
{
    tp_Socket *socket;

    if (sock_ent == NULL || sock_ent->ptr == NULL)
    {
        return;
    }

    socket = (tp_Socket *)sock_ent->ptr;
    if (socket->rt_route != NULL)
    {
        socket->rt_route = multi_tp_find_cloned_route(template_routes,
                                                      worker_routes,
                                                      socket->rt_route);
    }
}

static tp_Socket *multi_tp_clone_route_socket(const tp_Socket *source,
                                              const scps_runtime_context *template_runtime,
                                              const scps_runtime_context *worker_runtime)
{
    tp_Socket *clone;

    if (source == NULL || template_runtime == NULL || worker_runtime == NULL)
    {
        return NULL;
    }

    clone = (tp_Socket *)my_malloc(sizeof(*clone));
    if (clone == NULL)
    {
        return NULL;
    }

    *clone = *source;
    clone->thread = multi_tp_remap_thread_ptr(template_runtime,
                                              worker_runtime,
                                              source->thread);
    clone->rt_route = multi_tp_find_cloned_route(template_runtime->route_list_head,
                                                 worker_runtime->route_list_head,
                                                 source->rt_route);
    clone->rt_route_def = multi_tp_find_cloned_route(template_runtime->route_list_head,
                                                     worker_runtime->route_list_head,
                                                     source->rt_route_def);
    return clone;
}

static int multi_tp_clone_worker_route_sockets(
    const scps_runtime_context *template_runtime,
    scps_runtime_context *worker_runtime)
{
    route *worker_route;
    unsigned char cloned[MAX_SCPS_SOCKET];

    if (template_runtime == NULL || worker_runtime == NULL)
    {
        return -1;
    }

    memset(cloned, 0, sizeof(cloned));
    for (worker_route = worker_runtime->route_list_head;
         worker_route != NULL;
         worker_route = worker_route->next)
    {
        unsigned int sockid = worker_route->route_sock_id;
        tp_Socket *source_socket;
        tp_Socket *cloned_socket;

        if (sockid >= MAX_SCPS_SOCKET || cloned[sockid])
        {
            continue;
        }
        if (template_runtime->scheduler.sockets[sockid].ptr == NULL)
        {
            continue;
        }

        source_socket = (tp_Socket *)template_runtime->scheduler.sockets[sockid].ptr;
        cloned_socket = multi_tp_clone_route_socket(source_socket,
                                                    template_runtime,
                                                    worker_runtime);
        if (cloned_socket == NULL)
        {
            return -1;
        }

        worker_runtime->scheduler.sockets[sockid].ptr = (caddr_t)cloned_socket;
        worker_runtime->scheduler.sockets[sockid].read = 0;
        worker_runtime->scheduler.sockets[sockid].write = 0;
        worker_runtime->scheduler.num_of_socket++;
        cloned[sockid] = 1;
    }

    return 0;
}

static void multi_tp_free_worker_route_sockets(scps_runtime_context *runtime)
{
    route *worker_route;
    unsigned char freed[MAX_SCPS_SOCKET];

    if (runtime == NULL)
    {
        return;
    }

    memset(freed, 0, sizeof(freed));
    for (worker_route = runtime->route_list_head;
         worker_route != NULL;
         worker_route = worker_route->next)
    {
        unsigned int sockid = worker_route->route_sock_id;

        if (sockid >= MAX_SCPS_SOCKET || freed[sockid])
        {
            continue;
        }
        if (runtime->scheduler.sockets[sockid].ptr == NULL)
        {
            continue;
        }

        my_free(runtime->scheduler.sockets[sockid].ptr);
        runtime->scheduler.sockets[sockid].ptr = NULL;
        runtime->scheduler.sockets[sockid].read = 0;
        runtime->scheduler.sockets[sockid].write = 0;
        if (runtime->scheduler.num_of_socket > 0)
        {
            runtime->scheduler.num_of_socket--;
        }
        freed[sockid] = 1;
    }
}

static void multi_tp_reset_worker_socket_table(scps_runtime_context *runtime)
{
    int i;

    if (runtime == NULL)
    {
        return;
    }

    for (i = 0; i < MAX_SCPS_SOCKET; ++i)
    {
        runtime->scheduler.sockets[i].ptr = NULL;
        runtime->scheduler.sockets[i].read = 0;
        runtime->scheduler.sockets[i].write = 0;
    }
    runtime->scheduler.num_of_socket = 0;
}

static int multi_tp_legacy_release_owned_sockets_cb(
    multi_tp_worker_ctx *unused_worker,
    scps_runtime_context *worker_runtime,
    void *unused_opaque)
{
    tp_Socket *tp_socket;
    udp_Socket *udp_socket;

    (void)unused_worker;
    (void)unused_opaque;

    while (worker_runtime->tp_allsocs != NIL)
    {
        tp_socket = worker_runtime->tp_allsocs;
        tp_Unthread(tp_socket);
    }

    while (worker_runtime->udp_allsocs != NIL)
    {
        udp_socket = worker_runtime->udp_allsocs;
        udp_Unthread(udp_socket);
    }

    return 0;
}

static struct _interface *multi_tp_find_cloned_interface(
    const struct _interface *template_head,
    const struct _interface *cloned_head,
    const struct _interface *source)
{
    const struct _interface *template_it;
    const struct _interface *cloned_it;

    if (template_head == NULL || cloned_head == NULL || source == NULL)
    {
        return NULL;
    }

    template_it = template_head;
    cloned_it = cloned_head;
    while (template_it != NULL && cloned_it != NULL)
    {
        if (template_it == source)
        {
            return (struct _interface *)cloned_it;
        }
        template_it = template_it->next;
        cloned_it = cloned_it->next;
    }

    return NULL;
}

static struct _interface *multi_tp_clone_interface_chain(
    const struct _interface *source_head)
{
    const struct _interface *source_it;
    struct _interface *cloned_head = NULL;
    struct _interface *cloned_prev = NULL;
    unsigned depth = 0;

    for (source_it = source_head; source_it != NULL; source_it = source_it->next)
    {
        struct _interface *cloned_it;

        if (++depth > 64)
        {
            break;
        }

        cloned_it = multi_tp_clone_interface(source_it);
        if (cloned_it == NULL)
        {
            struct _interface *to_free = cloned_head;

            while (to_free != NULL)
            {
                struct _interface *next = to_free->next;
                my_free(to_free);
                to_free = next;
            }
            return NULL;
        }

        cloned_it->next = NULL;
        if (cloned_prev != NULL)
        {
            cloned_prev->next = cloned_it;
        }
        else
        {
            cloned_head = cloned_it;
        }
        cloned_prev = cloned_it;
    }

    return cloned_head;
}

static void multi_tp_free_interface_chain(struct _interface *head)
{
    while (head != NULL)
    {
        struct _interface *next = head->next;
        my_free(head);
        head = next;
    }
}

static struct threads *multi_tp_remap_thread_ptr(
    const scps_runtime_context *template_runtime,
    const scps_runtime_context *worker_runtime,
    struct threads *source)
{
    if (template_runtime == NULL || worker_runtime == NULL || source == NULL)
    {
        return source;
    }

    if (source == &template_runtime->startup_thread ||
        source == &dummyStartupThread)
    {
        return (struct threads *)&worker_runtime->startup_thread;
    }

    return source;
}

static int multi_tp_legacy_run_bound(multi_tp_worker_ctx *worker,
                                     multi_tp_legacy_bound_fn fn,
                                     void *opaque)
{
    scps_runtime_context *worker_runtime;
    struct _interface *saved_sock_interface;
    struct _interface *saved_divert_interface;
#ifdef GATEWAY
    GW_ifs saved_gw_ifs;
#endif
    int rc;

    if (worker == NULL || fn == NULL)
    {
        return -1;
    }

    worker_runtime = multi_tp_legacy_runtime_from_worker(worker);
    if (worker_runtime == NULL)
    {
        return -1;
    }

    /* 进入 legacy 代码前，先把“当前线程正在使用的协议上下文”
     * 切换到该 worker 的私有 runtime。 */
    worker_runtime->out_msg.msg_iov = worker_runtime->out_iov;
    saved_sock_interface = sock_interface;
    saved_divert_interface = divert_interface;
#ifdef GATEWAY
    saved_gw_ifs = gw_ifs;
    gw_ifs = worker_runtime->gw_ifs;
#endif
    sock_interface = worker_runtime->sock_interface;
    divert_interface = worker_runtime->divert_interface;
    scps_runtime_context_set(worker_runtime);
#ifdef GATEWAY
    if (!worker_runtime->other_proto_initialized)
    {
        other_proto_init();
    }
#endif
    rc = fn(worker, worker_runtime, opaque);
    scps_runtime_context_set(NULL);
#ifdef GATEWAY
    gw_ifs = saved_gw_ifs;
#endif
    divert_interface = saved_divert_interface;
    sock_interface = saved_sock_interface;
    return rc;
}

static int multi_tp_legacy_build_rqts(const multi_tp_ingress_pkt *pkt,
                                      struct _ll_queue_element *ll_pkt,
                                      scps_np_rqts *rqts,
                                      tp_Header **l4_hdr,
                                      int *l4_len)
{
    struct rte_ipv4_hdr *ipv4_hdr;
    uint16_t ip_len;
    uint16_t ip_hdr_len;
    uint8_t *l4_start;

    if (pkt == NULL || ll_pkt == NULL || rqts == NULL ||
        l4_hdr == NULL || l4_len == NULL)
    {
        return -1;
    }

    if (pkt->pkt_len < (sizeof(struct rte_ether_hdr) + sizeof(*ipv4_hdr)))
    {
        return -1;
    }

    ipv4_hdr = (struct rte_ipv4_hdr *)ll_pkt->data;
    ip_hdr_len = (uint16_t)((ipv4_hdr->version_ihl & 0x0f) * 4);
    if (ip_hdr_len < sizeof(*ipv4_hdr))
    {
        return -1;
    }

    ip_len = rte_be_to_cpu_16(ipv4_hdr->total_length);
    if (ip_len < ip_hdr_len)
    {
        return -1;
    }
    if ((sizeof(struct rte_ether_hdr) + ip_len) > pkt->pkt_len)
    {
        return -1;
    }

    memset(rqts, 0, sizeof(*rqts));
    rqts->nl_protocol = NL_PROTOCOL_IPV4;
    rqts->ipv4_src_addr = rte_be_to_cpu_32(ipv4_hdr->src_addr);
    rqts->ipv4_dst_addr = rte_be_to_cpu_32(ipv4_hdr->dst_addr);
    rqts->interface = ll_pkt->interface;
    rqts->cksum = TRUE;
    rqts->CRC_cksum = TRUE;
    rqts->DSCP = ipv4_hdr->type_of_service;

    if (ipv4_hdr->next_proto_id == IPPROTO_TCP)
    {
        rqts->tpid = SCPSTP;
    }
    else if (ipv4_hdr->next_proto_id == IPPROTO_UDP)
    {
        rqts->tpid = SCPSUDP;
    }
    else
    {
        rqts->tpid = ipv4_hdr->next_proto_id;
    }

    l4_start = ((uint8_t *)ipv4_hdr) + ip_hdr_len;
    *l4_hdr = (tp_Header *)l4_start;
    *l4_len = (int)(ip_len - ip_hdr_len);
    return 0;
}

static void multi_tp_legacy_stats_inc(uint64_t *counter)
{
    __sync_fetch_and_add(counter, 1);
}

static void multi_tp_legacy_do_init_once(void)
{
    /* 这里只做一次：先造出一份模板 runtime。
     * 后续每个 worker 的 legacy runtime 都从这份模板克隆。 */
    memset(&g_multi_tp_legacy_stats, 0, sizeof(g_multi_tp_legacy_stats));
    memset(&g_multi_tp_legacy_template_runtime, 0,
           sizeof(g_multi_tp_legacy_template_runtime));
    set_process_timers_enabled(0);
    init_scheduler();
    g_multi_tp_legacy_template_runtime.scheduler = scheduler;
    g_multi_tp_legacy_template_runtime.startup_thread = dummyStartupThread;
    g_multi_tp_legacy_template_runtime.timer_wheel = timer_wheel;
    g_multi_tp_legacy_template_runtime.timer_interval = timer_interval;
    g_multi_tp_legacy_template_runtime.scheduler.current =
        &g_multi_tp_legacy_template_runtime.startup_thread;
    g_multi_tp_legacy_template_runtime.out_msg.msg_iov =
        g_multi_tp_legacy_template_runtime.out_iov;
    /* 利用 TLS 绑定模板上下文，让 scps_Init() 的初始化结果
     * 落到模板 runtime 中，而不是旧的进程级全局变量上。 */
    scps_runtime_context_set(&g_multi_tp_legacy_template_runtime);
    scps_Init();
    g_multi_tp_legacy_template_runtime.sock_interface = sock_interface;
    g_multi_tp_legacy_template_runtime.divert_interface = divert_interface;
    scps_runtime_context_set(NULL);
    set_process_timers_enabled(1);
    g_multi_tp_legacy_initialized = 1;
    g_multi_tp_legacy_init_failed = 0;
    multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.init_calls);
}

int multi_tp_legacy_bridge_init(void)
{
    if (pthread_once(&g_multi_tp_legacy_once, multi_tp_legacy_do_init_once) != 0)
    {
        g_multi_tp_legacy_init_failed = 1;
        return -1;
    }
    if (!g_multi_tp_legacy_initialized || g_multi_tp_legacy_init_failed)
    {
        multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.init_failures);
        return -1;
    }

    return 0;
}

int multi_tp_legacy_bridge_prepare_worker(multi_tp_worker_ctx *worker)
{
    scps_runtime_context *runtime;

    if (worker == NULL)
    {
        return -1;
    }
    if (worker->legacy_runtime != NULL)
    {
        runtime = (scps_runtime_context *)worker->legacy_runtime;
        if (runtime->config_generation == worker->proto_ctx.config_generation)
        {
            return 0;
        }

        multi_tp_legacy_bridge_release_worker(worker);
    }

    if (!g_multi_tp_legacy_initialized || g_multi_tp_legacy_init_failed)
    {
        return -1;
    }

    /* 为当前 worker 分配一份私有 scps_runtime_context。
     * 它就是这个 worker 的 legacy runtime。 */
    runtime = (scps_runtime_context *)my_malloc(sizeof(*runtime));
    if (runtime == NULL)
    {
        return -1;
    }

    /* 先以模板为底稿复制，再修正 route/interface/socket 等
     * 不能直接共享的指针和运行时资源。 */
    *runtime = g_multi_tp_legacy_template_runtime;
    runtime->startup_thread = g_multi_tp_legacy_template_runtime.startup_thread;
    runtime->config_generation = worker->proto_ctx.config_generation;
    runtime->tp_allsocs = NIL;
    runtime->udp_allsocs = NIL;
    multi_tp_reset_worker_socket_table(runtime);
    runtime->route_list_head = multi_tp_clone_route_chain(
        g_multi_tp_legacy_template_runtime.route_list_head);
    if (g_multi_tp_legacy_template_runtime.route_list_head != NULL &&
        runtime->route_list_head == NULL)
    {
        my_free(runtime);
        return -1;
    }
    runtime->def_route = multi_tp_find_cloned_route(
        g_multi_tp_legacy_template_runtime.route_list_head,
        runtime->route_list_head,
        g_multi_tp_legacy_template_runtime.def_route);
    runtime->other_route = multi_tp_find_cloned_route(
        g_multi_tp_legacy_template_runtime.route_list_head,
        runtime->route_list_head,
        g_multi_tp_legacy_template_runtime.other_route);
    runtime->scheduler.interface = (void *)multi_tp_clone_interface_chain(
        (const struct _interface *)g_multi_tp_legacy_template_runtime.scheduler.interface);
    if (g_multi_tp_legacy_template_runtime.scheduler.interface != NULL &&
        runtime->scheduler.interface == NULL)
    {
        multi_tp_free_route_chain(runtime->route_list_head);
        my_free(runtime);
        return -1;
    }
    runtime->sock_interface = multi_tp_find_cloned_interface(
        (const struct _interface *)g_multi_tp_legacy_template_runtime.scheduler.interface,
        (const struct _interface *)runtime->scheduler.interface,
        g_multi_tp_legacy_template_runtime.sock_interface);
    runtime->divert_interface = multi_tp_find_cloned_interface(
        (const struct _interface *)g_multi_tp_legacy_template_runtime.scheduler.interface,
        (const struct _interface *)runtime->scheduler.interface,
        g_multi_tp_legacy_template_runtime.divert_interface);
    runtime->scheduler.current = multi_tp_remap_thread_ptr(
        &g_multi_tp_legacy_template_runtime,
        runtime,
        runtime->scheduler.current);
    runtime->scheduler.head = multi_tp_remap_thread_ptr(
        &g_multi_tp_legacy_template_runtime,
        runtime,
        runtime->scheduler.head);
    runtime->scheduler.tail = multi_tp_remap_thread_ptr(
        &g_multi_tp_legacy_template_runtime,
        runtime,
        runtime->scheduler.tail);
    if (multi_tp_clone_worker_route_sockets(&g_multi_tp_legacy_template_runtime,
                                            runtime) != 0)
    {
        multi_tp_free_worker_route_sockets(runtime);
        multi_tp_free_interface_chain((struct _interface *)runtime->scheduler.interface);
        multi_tp_free_route_chain(runtime->route_list_head);
        my_free(runtime);
        return -1;
    }
    if (runtime->rate_timer.socket != NULL)
    {
        runtime->rate_timer.socket = multi_tp_find_cloned_route(
            g_multi_tp_legacy_template_runtime.route_list_head,
            runtime->route_list_head,
            (route *)runtime->rate_timer.socket);
    }
    if ((runtime->route_sock >= 0) && (runtime->route_sock < MAX_SCPS_SOCKET))
    {
        multi_tp_remap_socket_route(&runtime->scheduler.sockets[runtime->route_sock],
                                    g_multi_tp_legacy_template_runtime.route_list_head,
                                    runtime->route_list_head);
    }
    if ((runtime->route_sock2 >= 0) && (runtime->route_sock2 < MAX_SCPS_SOCKET))
    {
        multi_tp_remap_socket_route(&runtime->scheduler.sockets[runtime->route_sock2],
                                    g_multi_tp_legacy_template_runtime.route_list_head,
                                    runtime->route_list_head);
    }
    runtime->in_data = NULL;
    runtime->out_msg.msg_iov = runtime->out_iov;
#ifdef GATEWAY
    runtime->gw_ifs = worker->proto_ctx.gw_cfg;
    memset(runtime->other_proto, 0, sizeof(runtime->other_proto));
    memset(runtime->other_proto_non_ip, 0, sizeof(runtime->other_proto_non_ip));
    memset(runtime->other_proto_ipv6, 0, sizeof(runtime->other_proto_ipv6));
    runtime->other_proto_initialized = 0;
#endif
    worker->legacy_runtime = runtime;
    return 0;
}

int multi_tp_legacy_bridge_run_maintenance(multi_tp_worker_ctx *worker,
                                           bool force)
{
    uint64_t now_us;

    if (worker == NULL)
    {
        return -1;
    }

    now_us = get_time_us();
    if (!force &&
        worker->proto_ctx.last_maintenance_us != 0 &&
        (now_us - worker->proto_ctx.last_maintenance_us) <
            MULTI_TP_MAINTENANCE_INTERVAL_US)
    {
        return 0;
    }
    if (multi_tp_legacy_bridge_prepare_worker(worker) != 0)
    {
        return -1;
    }

    if (!g_multi_tp_legacy_initialized)
    {
        multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.init_failures);
        return -1;
    }
    {
        int multi_tp_legacy_maintenance_cb(multi_tp_worker_ctx * unused_worker,
                                           scps_runtime_context * worker_runtime,
                                           void *unused_opaque)
        {
            (void)unused_worker;
            (void)unused_opaque;

            /* maintenance 也必须在该 worker 自己的 runtime 中执行，
             * 这样 timer/socket/route 状态才不会串到别的 worker。 */
            worker_runtime->tp_now = clock_ValueRough();
            if (worker_runtime->scheduler.timers.expired_queue.head)
            {
                service_timers();
            }
            tp_Timers();
            return 0;
        }

        if (multi_tp_legacy_run_bound(worker,
                                      multi_tp_legacy_maintenance_cb,
                                      NULL) != 0)
        {
            return -1;
        }
    }

    multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.maintenance_calls);
    worker->proto_ctx.maintenance_runs++;
    worker->proto_ctx.last_maintenance_us = now_us;
    return 0;
}

int multi_tp_legacy_bridge_handle_packet(multi_tp_worker_ctx *worker,
                                         const multi_tp_ingress_pkt *pkt)
{
    typedef struct multi_tp_packet_call
    {
        const multi_tp_ingress_pkt *pkt;
        struct _ll_queue_element *ll_pkt;
        scps_np_rqts *rqts;
        tp_Header *l4_hdr;
        int l4_len;
        int *already_freed;
    } multi_tp_packet_call;
    struct _ll_queue_element *ll_pkt;
    scps_np_rqts rqts;
    tp_Header *l4_hdr = NULL;
    int l4_len = 0;
    int already_freed = 0;
    int rc = -1;
    multi_tp_packet_call call;
    scps_runtime_context *worker_runtime;

    if (worker == NULL || pkt == NULL)
    {
        return -1;
    }
    if (multi_tp_legacy_bridge_prepare_worker(worker) != 0)
    {
        return -1;
    }

    worker_runtime = multi_tp_legacy_runtime_from_worker(worker);
    if (worker_runtime == NULL)
    {
        return -1;
    }

    /* 新 runtime 收到的是统一 ingress 包，
     * 这里把它翻译成 legacy handler 能识别的 ll_pkt + rqts。 */
    ll_pkt = (struct _ll_queue_element *)my_malloc(sizeof(*ll_pkt));
    if (ll_pkt == NULL)
    {
        return -1;
    }

    memset(ll_pkt, 0, sizeof(*ll_pkt));
    ll_pkt->interface = worker_runtime->divert_interface != NULL ? worker_runtime->divert_interface : (struct _interface *)worker_runtime->scheduler.interface;
    memcpy(ll_pkt->data,
           pkt->data + sizeof(struct rte_ether_hdr),
           pkt->pkt_len - sizeof(struct rte_ether_hdr));
    ll_pkt->size = pkt->pkt_len - sizeof(struct rte_ether_hdr);

    if (multi_tp_legacy_build_rqts(pkt, ll_pkt, &rqts, &l4_hdr, &l4_len) != 0)
    {
        my_free(ll_pkt);
        multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.packet_failures);
        return -1;
    }

    if (!g_multi_tp_legacy_initialized)
    {
        multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.init_failures);
        my_free(ll_pkt);
        return -1;
    }
    call.pkt = pkt;
    call.ll_pkt = ll_pkt;
    call.rqts = &rqts;
    call.l4_hdr = l4_hdr;
    call.l4_len = l4_len;
    call.already_freed = &already_freed;
    {
        int multi_tp_legacy_packet_cb(multi_tp_worker_ctx * unused_worker,
                                      scps_runtime_context * worker_runtime,
                                      void *opaque)
        {
            multi_tp_packet_call *packet_call =
                (multi_tp_packet_call *)opaque;

            (void)unused_worker;
            worker_runtime->in_data = packet_call->ll_pkt;
            worker_runtime->tp_now = clock_ValueRough();
            worker_runtime->rqts_in = *packet_call->rqts;

            /* 到这里就真正进入旧协议栈了：
             * TCP 走 tp_Handler，UDP 走 udp_Handler。 */
            if (packet_call->pkt->flow.proto == IPPROTO_TCP)
            {
                multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.tcp_calls);
                tp_Handler(packet_call->rqts,
                           packet_call->l4_len,
                           packet_call->l4_hdr,
                           packet_call->already_freed);
                return 0;
            }
            if (packet_call->pkt->flow.proto == IPPROTO_UDP)
            {
                multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.udp_calls);
                udp_Handler(packet_call->rqts,
                            packet_call->l4_len,
                            packet_call->l4_hdr);
                return 0;
            }

            multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.other_calls);
            return -1;
        }

        rc = multi_tp_legacy_run_bound(worker,
                                       multi_tp_legacy_packet_cb,
                                       &call);
    }

    if (rc == 0)
    {
        worker->proto_ctx.legacy_bridge_ready = true;
        worker->proto_ctx.packets_delivered++;
    }

    my_free(ll_pkt);
    return rc;
}

void multi_tp_legacy_bridge_release_worker(multi_tp_worker_ctx *worker)
{
    scps_runtime_context *runtime;

    if (worker == NULL || worker->legacy_runtime == NULL)
    {
        return;
    }

    runtime = (scps_runtime_context *)worker->legacy_runtime;
    multi_tp_legacy_run_bound(worker,
                              multi_tp_legacy_release_owned_sockets_cb,
                              NULL);
    multi_tp_free_worker_route_sockets(runtime);
    multi_tp_free_interface_chain((struct _interface *)runtime->scheduler.interface);
    multi_tp_free_route_chain(runtime->route_list_head);
    runtime->tp_allsocs = NIL;
    runtime->udp_allsocs = NIL;
    multi_tp_reset_worker_socket_table(runtime);
    runtime->scheduler.interface = NULL;
    runtime->route_list_head = NULL;
    runtime->def_route = NULL;
    runtime->other_route = NULL;
    runtime->sock_interface = NULL;
    runtime->divert_interface = NULL;
    my_free(worker->legacy_runtime);
    worker->legacy_runtime = NULL;
}

void multi_tp_legacy_bridge_get_stats(multi_tp_legacy_stats *stats)
{
    if (stats == NULL)
    {
        return;
    }

    *stats = g_multi_tp_legacy_stats;
}
