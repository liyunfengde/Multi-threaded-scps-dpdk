#include "multi_tp_legacy_bridge.h"

#include <pthread.h>
#include <string.h>
#ifdef __linux__
#include <sched.h>
#endif

#include <rte_byteorder.h>
#include <rte_ether.h>
#include <rte_ip.h>

#ifndef RTE_ETHER_TYPE_IPV4
#define RTE_ETHER_TYPE_IPV4 ETHER_TYPE_IPv4
#define rte_ether_hdr ether_hdr
#define rte_ipv4_hdr ipv4_hdr
#endif

#ifndef GW_IPV4_PASSTHROUGH
#define GW_IPV4_PASSTHROUGH 0
#endif

#include "ll.h"
#include "my_malloc_free.h"
#include "other_proto_handler.h"
#include "scps_ri_rules.h"
#include "buffer.h"
#include "scps_runtime_context.h"
#include "scpsudp.h"
#include "tap.h"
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
#undef sys_memory
#undef clust_mem_map
#undef cluster_id_counter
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

static int multi_tp_bridge_current_cpu(void)
{
#ifdef __linux__
    return sched_getcpu();
#else
    unsigned lcore_id = rte_lcore_id();
    return (lcore_id == LCORE_ID_ANY) ? -1 : (int)lcore_id;
#endif
}

static void multi_tp_bridge_format_ipv4_addr(uint32_t addr,
                                             char *buffer,
                                             size_t buffer_len)
{
    if (buffer == NULL || buffer_len == 0)
    {
        return;
    }

    snprintf(buffer,
             buffer_len,
             "%u.%u.%u.%u",
             (unsigned)((addr >> 24) & 0xff),
             (unsigned)((addr >> 16) & 0xff),
             (unsigned)((addr >> 8) & 0xff),
             (unsigned)(addr & 0xff));
}

static int multi_tp_bridge_extract_ipv4_endpoints(const multi_tp_ingress_pkt *pkt,
                                                  uint32_t *src_addr,
                                                  uint32_t *dst_addr)
{
    const struct rte_ipv4_hdr *ipv4_hdr;

    if (pkt == NULL || src_addr == NULL || dst_addr == NULL)
    {
        return -1;
    }
    if (!pkt->is_ipv4)
    {
        return -1;
    }
    if (pkt->pkt_len < (sizeof(struct rte_ether_hdr) + sizeof(*ipv4_hdr)))
    {
        return -1;
    }

    ipv4_hdr = (const struct rte_ipv4_hdr *)(pkt->data + sizeof(struct rte_ether_hdr));
    *src_addr = rte_be_to_cpu_32(ipv4_hdr->src_addr);
    *dst_addr = rte_be_to_cpu_32(ipv4_hdr->dst_addr);
    return 0;
}

static void multi_tp_bridge_log_ipv4_rx(const multi_tp_worker_ctx *worker,
                                        const multi_tp_ingress_pkt *pkt)
{
    static int rx_log_count = 0;
    int cpu;
    uint32_t src_addr = 0;
    uint32_t dst_addr = 0;
    char src_ip[16];
    char dst_ip[16];

    if (pkt == NULL)
    {
        return;
    }

    cpu = multi_tp_bridge_current_cpu();
    if (multi_tp_bridge_extract_ipv4_endpoints(pkt, &src_addr, &dst_addr) == 0)
    {
        multi_tp_bridge_format_ipv4_addr(src_addr, src_ip, sizeof(src_ip));
        multi_tp_bridge_format_ipv4_addr(dst_addr, dst_ip, sizeof(dst_ip));
    }
    else
    {
        strcpy(src_ip, "?.?.?.?");
        strcpy(dst_ip, "?.?.?.?");
    }

    printf("multi-TP bridge RX worker=%u cpu=%d %s->%s port=%u proto=%u len=%u\n",
           worker != NULL ? worker->worker_id : 0U,
           cpu,
           src_ip,
           dst_ip,
           pkt->ingress_port,
           (unsigned)pkt->flow.proto,
           pkt->pkt_len);
    rx_log_count++;
}

static void multi_tp_bridge_log_ipv4_tx(const multi_tp_worker_ctx *worker,
                                        const char *tag,
                                        const multi_tp_ingress_pkt *pkt,
                                        uint16_t port,
                                        uint16_t len,
                                        uint8_t proto)
{
    static int tx_log_count = 0;
    int cpu;
    uint32_t src_addr = 0;
    uint32_t dst_addr = 0;
    char src_ip[16];
    char dst_ip[16];

    if (tag == NULL || tx_log_count >= 1000)
    {
        return;
    }

    cpu = multi_tp_bridge_current_cpu();
    if (multi_tp_bridge_extract_ipv4_endpoints(pkt, &src_addr, &dst_addr) == 0)
    {
        multi_tp_bridge_format_ipv4_addr(src_addr, src_ip, sizeof(src_ip));
        multi_tp_bridge_format_ipv4_addr(dst_addr, dst_ip, sizeof(dst_ip));
    }
    else
    {
        strcpy(src_ip, "?.?.?.?");
        strcpy(dst_ip, "?.?.?.?");
    }

    printf("multi-TP bridge TX worker=%u cpu=%d tag=%s %s->%s port=%u proto=%u len=%u\n",
           worker != NULL ? worker->worker_id : 0U,
           cpu,
           tag,
           src_ip,
           dst_ip,
           port,
           (unsigned)proto,
           len);
    tx_log_count++;
}

static void multi_tp_legacy_flush_passthrough_queues(void)
{
    other_proto_emit();
#ifdef TAP_INTERFACE
    other_proto_non_ip_emit();
    other_proto_ipv6_emit();
#endif
}

static inline uint32_t multi_tp_csum16_add(uint32_t sum, uint16_t v)
{
    return sum + (uint32_t)v;
}

static inline uint32_t multi_tp_csum16_add_bytes(uint32_t sum,
                                                 const uint8_t *buf,
                                                 uint32_t len)
{
    uint32_t i = 0;

    while ((i + 1) < len)
    {
        uint16_t w = ((uint16_t)buf[i] << 8) | (uint16_t)buf[i + 1];
        sum = multi_tp_csum16_add(sum, w);
        i += 2;
    }
    if (i < len)
    {
        uint16_t w = ((uint16_t)buf[i] << 8);
        sum = multi_tp_csum16_add(sum, w);
    }
    return sum;
}

static inline uint16_t multi_tp_csum16_fold(uint32_t sum)
{
    while (sum >> 16)
    {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)sum;
}

static inline uint16_t multi_tp_csum16_finish(uint32_t sum)
{
    return (uint16_t)(~multi_tp_csum16_fold(sum));
}

static void multi_tp_fix_ipv4_l4_cksum_in_frame(uint8_t *frame,
                                                int frame_len,
                                                int l3_off)
{
    const int ip_min_hlen = 20;
    const int tcp_min_hlen = 20;
    const int udp_hlen = 8;
    const int icmp_min_hlen = 4;
    uint8_t *ip;
    uint8_t ver_ihl;
    int ihl, tot_len, l4_len;
    uint8_t proto;
    uint8_t *l4;

    if (frame == NULL || frame_len <= (l3_off + ip_min_hlen) || l3_off < 0)
    {
        return;
    }

    ip = frame + l3_off;
    ver_ihl = ip[0];
    if ((ver_ihl >> 4) != 4)
    {
        return;
    }

    ihl = (ver_ihl & 0x0F) * 4;
    if (ihl < ip_min_hlen)
    {
        return;
    }
    if (frame_len < (l3_off + ihl))
    {
        return;
    }

    tot_len = ((int)ip[2] << 8) | (int)ip[3];
    if (tot_len < ihl)
    {
        return;
    }
    if (frame_len < (l3_off + tot_len))
    {
        return;
    }

    proto = ip[9];

    ip[10] = 0;
    ip[11] = 0;
    {
        uint16_t ip_ck = multi_tp_csum16_finish(
            multi_tp_csum16_add_bytes(0, ip, (uint32_t)ihl));
        ip[10] = (uint8_t)(ip_ck >> 8);
        ip[11] = (uint8_t)(ip_ck & 0xFF);
    }

    l4 = ip + ihl;
    l4_len = tot_len - ihl;
    if (frame_len < (l3_off + ihl + l4_len))
    {
        return;
    }

    if (proto == 6)
    {
        uint32_t sum = 0;
        uint16_t tcp_ck;

        if (l4_len < tcp_min_hlen)
        {
            return;
        }

        l4[16] = 0;
        l4[17] = 0;
        sum = multi_tp_csum16_add_bytes(sum, ip + 12, 8);
        sum = multi_tp_csum16_add(sum, (uint16_t)proto);
        sum = multi_tp_csum16_add(sum, (uint16_t)l4_len);
        sum = multi_tp_csum16_add_bytes(sum, l4, (uint32_t)l4_len);
        tcp_ck = multi_tp_csum16_finish(sum);
        if (tcp_ck == 0)
        {
            tcp_ck = 0xFFFF;
        }
        l4[16] = (uint8_t)(tcp_ck >> 8);
        l4[17] = (uint8_t)(tcp_ck & 0xFF);
    }
    else if (proto == 17)
    {
        uint32_t sum = 0;
        uint16_t udp_ck;

        if (l4_len < udp_hlen)
        {
            return;
        }

        l4[6] = 0;
        l4[7] = 0;
        sum = multi_tp_csum16_add_bytes(sum, ip + 12, 8);
        sum = multi_tp_csum16_add(sum, (uint16_t)proto);
        sum = multi_tp_csum16_add(sum, (uint16_t)l4_len);
        sum = multi_tp_csum16_add_bytes(sum, l4, (uint32_t)l4_len);
        udp_ck = multi_tp_csum16_finish(sum);
        if (udp_ck == 0)
        {
            udp_ck = 0xFFFF;
        }
        l4[6] = (uint8_t)(udp_ck >> 8);
        l4[7] = (uint8_t)(udp_ck & 0xFF);
    }
    else if (proto == 1)
    {
        uint16_t icmp_ck;

        if (l4_len < icmp_min_hlen)
        {
            return;
        }

        l4[2] = 0;
        l4[3] = 0;
        icmp_ck = multi_tp_csum16_finish(
            multi_tp_csum16_add_bytes(0, l4, (uint32_t)l4_len));
        if (icmp_ck == 0)
        {
            icmp_ck = 0xFFFF;
        }
        l4[2] = (uint8_t)(icmp_ck >> 8);
        l4[3] = (uint8_t)(icmp_ck & 0xFF);
    }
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

static void multi_tp_sanitize_worker_route(route *rt)
{
    uint32_t credit_floor;

    if (rt == NULL)
    {
        return;
    }

    if (rt->MTU == 0)
    {
        rt->MTU = MAX_MTU;
    }
    if (rt->SMTU == 0)
    {
        rt->SMTU = rt->MTU;
    }
    if (rt->max_burst_bytes == 0)
    {
        rt->max_burst_bytes = rt->MTU << 2;
    }

    credit_floor = rt->bytes_per_interval;
    if (credit_floor < (rt->MTU * RATE_BUCKET_FACTOR))
    {
        credit_floor = rt->MTU * RATE_BUCKET_FACTOR;
    }
    if (rt->max_credit < credit_floor)
    {
        rt->max_credit = credit_floor;
    }
    if (rt->current_credit <= 0)
    {
        rt->current_credit = (int)credit_floor;
    }
#ifdef MIN_RATE_THRESH
    if (rt->min_current_credit == 0)
    {
        rt->min_current_credit = credit_floor;
    }
#endif
}

static void multi_tp_sanitize_worker_routes(route *head)
{
    route *rt;
    static int route_fix_log_count = 0;

    for (rt = head; rt != NULL; rt = rt->next)
    {
        int need_log = (rt->MTU == 0 || rt->max_burst_bytes == 0 ||
                        rt->current_credit <= 0);

        multi_tp_sanitize_worker_route(rt);
        if (need_log && route_fix_log_count < 32)
        {
            printf("MULTI_TP_ROUTE_FIX mtu=%u credit=%d burst=%u\n",
                   rt->MTU,
                   rt->current_credit,
                   rt->max_burst_bytes);
            route_fix_log_count++;
        }
    }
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
                                      const GW_ifs *gw_cfg,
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

    ipv4_hdr = (struct rte_ipv4_hdr *)(ll_pkt->data + ll_pkt->offset);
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
    rqts->divert_port_number = ll_pkt->divert_port_number;
    rqts->cksum = TRUE;
    rqts->CRC_cksum = TRUE;
    rqts->DSCP = ipv4_hdr->type_of_service;
    memcpy(rqts->src_mac_addr, pkt->src_mac_addr, MAC_ADDR_SIZE);
    memcpy(rqts->dst_mac_addr, pkt->dst_mac_addr, MAC_ADDR_SIZE);
    rqts->frame_type = pkt->ether_type;
    if (ll_pkt->interface != NULL)
    {
        if (ll_pkt->divert_port_number == ll_pkt->interface->div_a_port)
        {
            rqts->recv_tap_if = ll_pkt->interface->tap_a_fd;
            rqts->peer_tap_if = ll_pkt->interface->tap_b_fd;
            if (gw_cfg != NULL)
            {
                rqts->divert_port_number = gw_cfg->aif_divport;
            }
        }
        else if (ll_pkt->divert_port_number == ll_pkt->interface->div_b_port)
        {
            rqts->recv_tap_if = ll_pkt->interface->tap_b_fd;
            rqts->peer_tap_if = ll_pkt->interface->tap_a_fd;
            if (gw_cfg != NULL)
            {
                rqts->divert_port_number = gw_cfg->bif_divport;
            }
        }
#if RIZHI
        printf("RQTS_MAP: in=%d out=%d div_a=%d div_b=%d cfg_aif=%d cfg_bif=%d tls_aif=%d tls_bif=%d recv_tap=%d peer_tap=%d\n",
               ll_pkt->divert_port_number,
               rqts->divert_port_number,
               ll_pkt->interface->div_a_port,
               ll_pkt->interface->div_b_port,
               gw_cfg != NULL ? gw_cfg->aif_divport : -1,
               gw_cfg != NULL ? gw_cfg->bif_divport : -1,
               gw_ifs.aif_divport,
               gw_ifs.bif_divport,
               rqts->recv_tap_if,
               rqts->peer_tap_if);
#endif
    }

    rqts->tpid = ipv4_hdr->next_proto_id;

    l4_start = ((uint8_t *)ipv4_hdr) + ip_hdr_len;
    *l4_hdr = (tp_Header *)l4_start;
    *l4_len = (int)(ip_len - ip_hdr_len);
    return 0;
}

static int multi_tp_legacy_passthrough_non_ipv4(
    scps_runtime_context *worker_runtime,
    const multi_tp_ingress_pkt *pkt)
{
    struct _interface *ingress_if;
    uint16_t egress_port;
    static int arp_logged = 0;
    static int arp_log_count = 0;

    if (worker_runtime == NULL || pkt == NULL)
    {
        return -1;
    }

    ingress_if = worker_runtime->divert_interface != NULL ?
        worker_runtime->divert_interface :
        (struct _interface *)worker_runtime->scheduler.interface;
    if (ingress_if == NULL)
    {
        return -1;
    }

    if (pkt->ingress_port == (uint16_t)ingress_if->tap_a_fd)
    {
        egress_port = (uint16_t)ingress_if->tap_b_fd;
    }
    else if (pkt->ingress_port == (uint16_t)ingress_if->tap_b_fd)
    {
        egress_port = (uint16_t)ingress_if->tap_a_fd;
    }
    else
    {
        return -1;
    }

    if (pkt->ether_type == 0x0806)
    {
        uint16_t arp_opcode = 0;

        if (pkt->pkt_len >= 22)
        {
            arp_opcode = (uint16_t)(((uint16_t)pkt->data[20] << 8) |
                                    (uint16_t)pkt->data[21]);
        }

        if (__sync_bool_compare_and_swap(&arp_logged, 0, 1))
        {
            printf("multi-TP bridge passthrough first ARP from port %u to port %u opcode=%u\n",
                   pkt->ingress_port,
                   egress_port,
                   arp_opcode);
        }
        if (arp_log_count < 6)
        {
            printf("multi-TP bridge ARP passthrough %u -> %u opcode=%u len=%u\n",
                   pkt->ingress_port,
                   egress_port,
                   arp_opcode,
                   pkt->pkt_len);
            arp_log_count++;
        }
    }

    if (ll_tap_qk_send((int)egress_port,
                       (unsigned char *)pkt->data,
                       (int)pkt->pkt_len) < 1)
    {
        return -1;
    }

    return 0;
}

static int multi_tp_legacy_passthrough_ipv4(
    multi_tp_worker_ctx *worker,
    scps_runtime_context *worker_runtime,
    const multi_tp_ingress_pkt *pkt)
{
    struct _interface *ingress_if;
    uint16_t egress_port;
    uint8_t *frame;
    int frame_len;
    int l3_off;

    if (worker_runtime == NULL || pkt == NULL)
    {
        return -1;
    }

    ingress_if = worker_runtime->divert_interface != NULL ?
        worker_runtime->divert_interface :
        (struct _interface *)worker_runtime->scheduler.interface;
    if (ingress_if == NULL)
    {
        return -1;
    }

    if (pkt->ingress_port == (uint16_t)ingress_if->tap_a_fd)
    {
        egress_port = (uint16_t)ingress_if->tap_b_fd;
    }
    else if (pkt->ingress_port == (uint16_t)ingress_if->tap_b_fd)
    {
        egress_port = (uint16_t)ingress_if->tap_a_fd;
    }
    else
    {
        return -1;
    }

    frame = (uint8_t *)pkt->data;
    frame_len = (int)pkt->pkt_len;
    l3_off = SIZE_OF_ETHER_PART;
    multi_tp_fix_ipv4_l4_cksum_in_frame(frame, frame_len, l3_off);
    multi_tp_bridge_log_ipv4_tx(worker,
                                "ipv4_passthrough",
                                pkt,
                                egress_port,
                                pkt->pkt_len,
                                pkt->flow.proto);
    if (ll_tap_qk_send((int)egress_port,
                       (unsigned char *)pkt->data,
                       (int)pkt->pkt_len) < 1)
    {
        return -1;
    }

    return 0;
}

static void multi_tp_legacy_stats_inc(uint64_t *counter)
{
    __sync_fetch_and_add(counter, 1);
}

const GW_ifs *multi_tp_legacy_bridge_template_gw_ifs_ref(void)
{
    return &g_multi_tp_legacy_template_runtime.gw_ifs;
}

void multi_tp_legacy_bridge_sync_template_gw_ifs(void)
{
    g_multi_tp_legacy_template_runtime.gw_ifs = gw_ifs;
    printf("LEGACY_TEMPLATE_GW_SYNC: aif=%d bif=%d\n",
           g_multi_tp_legacy_template_runtime.gw_ifs.aif_divport,
           g_multi_tp_legacy_template_runtime.gw_ifs.bif_divport);
}

static void multi_tp_legacy_do_init_once(void)
{
    /* 这里只做一次：先造出一份模板 runtime。
     * 后续每个 worker 的 legacy runtime 都从这份模板克隆。 */
    memset(&g_multi_tp_legacy_stats, 0, sizeof(g_multi_tp_legacy_stats));
    memset(&g_multi_tp_legacy_template_runtime, 0,
           sizeof(g_multi_tp_legacy_template_runtime));
    scps_runtime_context_init_ts(&g_multi_tp_legacy_template_runtime);
    printf("MULTI_TP_TS_INIT len=%d\n",
           SCPS_TS_ARRAY_LEN_DEFAULT);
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
    init_sys_memory(&g_multi_tp_legacy_template_runtime.sys_memory, 1);
    init_clust_mem_map(&g_multi_tp_legacy_template_runtime.clust_mem_map);
    g_multi_tp_legacy_template_runtime.cluster_id_counter = -1;
    /* 利用 TLS 绑定模板上下文，让 scps_Init() 的初始化结果
     * 落到模板 runtime 中，而不是旧的进程级全局变量上。 */
    scps_runtime_context_set(&g_multi_tp_legacy_template_runtime);
    scps_Init();
    printf("scps_Init() has done,in multi_tp_legacy_do_init_once\n");
    multi_tp_legacy_bridge_sync_template_gw_ifs();
    g_multi_tp_legacy_template_runtime.sock_interface = sock_interface;
    g_multi_tp_legacy_template_runtime.divert_interface = divert_interface;
    scps_runtime_context_set(NULL);
    set_process_timers_enabled(1);
    g_multi_tp_legacy_initialized = 1;
    g_multi_tp_legacy_init_failed = 0;
    multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.init_calls);
    printf("multi_tp_legacy_do_init_once() has done\n");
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
    printf("multi_tp_legacy_bridge_init() has done,643\n");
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
    multi_tp_sanitize_worker_routes(runtime->route_list_head);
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
    struct _interface *ingress_if;
    bool ingress_port_mapped = false;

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
    if (!pkt->is_ipv4)
    {
        return multi_tp_legacy_passthrough_non_ipv4(worker_runtime, pkt);
    }
    multi_tp_bridge_log_ipv4_rx(worker, pkt);
#if GW_IPV4_PASSTHROUGH
    return multi_tp_legacy_passthrough_ipv4(worker, worker_runtime, pkt);
#endif

    ll_pkt = (struct _ll_queue_element *)my_malloc(sizeof(*ll_pkt));
    if (ll_pkt == NULL)
    {
        return -1;
    }
    if (pkt->pkt_len > MAX_LL_DATA)
    {
        my_free(ll_pkt);
        return -1;
    }

    memset(ll_pkt, 0, sizeof(*ll_pkt));
    ingress_if = worker_runtime->divert_interface != NULL ?
        worker_runtime->divert_interface :
        (struct _interface *)worker_runtime->scheduler.interface;
    ll_pkt->interface = ingress_if;
    memcpy(ll_pkt->data, pkt->data, pkt->pkt_len);
    if (pkt->is_ipv4)
    {
        static int cksum_fix_log_count = 0;

        multi_tp_fix_ipv4_l4_cksum_in_frame((uint8_t *)ll_pkt->data,
                                            (int)pkt->pkt_len,
                                            SIZE_OF_ETHER_PART);
        if (cksum_fix_log_count < 200)
        {
            printf("MULTI_TP_CKSUM_FIX: proto=%u len=%u l3_off=%d\n",
                   (unsigned)pkt->flow.proto,
                   pkt->pkt_len,
                   SIZE_OF_ETHER_PART);
            cksum_fix_log_count++;
        }
    }
    ll_pkt->offset = SIZE_OF_ETHER_PART;
    ll_pkt->size = pkt->pkt_len - SIZE_OF_ETHER_PART;
    memcpy(ll_pkt->src_mac_addr, pkt->src_mac_addr, MAC_ADDR_SIZE);
    memcpy(ll_pkt->dst_mac_addr, pkt->dst_mac_addr, MAC_ADDR_SIZE);
    ll_pkt->frame_type = pkt->ether_type;
    ll_pkt->frame_size = pkt->pkt_len;

    if (pkt->divert_port_number >= 0)
    {
        ll_pkt->divert_port_number = pkt->divert_port_number;
        ingress_port_mapped = true;
    }
    else if (ingress_if != NULL)
    {
        if (pkt->ingress_port == (uint16_t)ingress_if->tap_a_fd)
        {
            ll_pkt->divert_port_number = ingress_if->div_a_port;
            ingress_port_mapped = true;
        }
        else if (pkt->ingress_port == (uint16_t)ingress_if->tap_b_fd)
        {
            ll_pkt->divert_port_number = ingress_if->div_b_port;
            ingress_port_mapped = true;
        }
        else if (pkt->ingress_port == (uint16_t)ingress_if->udp_socket)
        {
            ll_pkt->divert_port_number = ingress_if->div_port;
            ingress_port_mapped = true;
        }
    }

    if (!ingress_port_mapped)
    {
        static int unknown_ingress_logged = 0;

        if (__sync_bool_compare_and_swap(&unknown_ingress_logged, 0, 1))
        {
            printf("multi-TP bridge could not map ingress port %u\n",
                   pkt->ingress_port);
        }
    }

    if (multi_tp_legacy_build_rqts(pkt,
                                   ll_pkt,
                                   &worker_runtime->gw_ifs,
                                   &rqts,
                                   &l4_hdr,
                                   &l4_len) != 0)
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
                static int tcp_dispatch_log_count = 0;
                static int tcp_call_log_count = 0;
                int filter_match;

                if (tcp_dispatch_log_count < 200)
                {
                    printf("MULTI_TP_TCP_DISPATCH_V2: next=filter rqts_div=%d recv_tap=%d peer_tap=%d gw_aif=%d gw_bif=%d l4_len=%d src=0x%x dst=0x%x sport=%u dport=%u\n",
                           packet_call->rqts->divert_port_number,
                           packet_call->rqts->recv_tap_if,
                           packet_call->rqts->peer_tap_if,
                           gw_ifs.aif_divport,
                           gw_ifs.bif_divport,
                           packet_call->l4_len,
                           packet_call->rqts->ipv4_src_addr,
                           packet_call->rqts->ipv4_dst_addr,
                           ntohs(packet_call->l4_hdr->srcPort),
                           ntohs(packet_call->l4_hdr->dstPort));
                    tcp_dispatch_log_count++;
                }
                if (tcp_call_log_count < 200)
                {
                    printf("MULTI_TP_CALL: filter_rule_find_match_rule dst=0x%x:%u src=0x%x:%u\n",
                           packet_call->rqts->ipv4_dst_addr,
                           ntohs(packet_call->l4_hdr->dstPort),
                           packet_call->rqts->ipv4_src_addr,
                           ntohs(packet_call->l4_hdr->srcPort));
                    tcp_call_log_count++;
                }
                filter_match = filter_rule_find_match_rule(
                    packet_call->rqts->ipv4_dst_addr,
                    ntohs(packet_call->l4_hdr->dstPort),
                    packet_call->rqts->ipv4_src_addr,
                    ntohs(packet_call->l4_hdr->srcPort));
                if (tcp_call_log_count < 200)
                {
                    printf("MULTI_TP_CALL_DONE: filter_rule_find_match_rule rc=%d\n",
                           filter_match);
                    tcp_call_log_count++;
                }
                if (-1 != filter_match)
                {
                    multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.other_calls);
                    multi_tp_bridge_log_ipv4_tx(unused_worker,
                                                "other_proto_filter",
                                                packet_call->pkt,
                                                (uint16_t)packet_call->rqts->peer_tap_if,
                                                packet_call->pkt->pkt_len,
                                                packet_call->pkt->flow.proto);
                    if (tcp_call_log_count < 200)
                    {
                        printf("MULTI_TP_CALL: other_proto_Handler reason=tcp_filter tpid=%d rqts_div=%d\n",
                               packet_call->rqts->tpid,
                               packet_call->rqts->divert_port_number);
                        tcp_call_log_count++;
                    }
                    other_proto_Handler(packet_call->rqts->interface,
                                        &worker_runtime->in_data,
                                        MAX_MTU,
                                        NULL,
                                        packet_call->rqts,
                                        packet_call->rqts->tpid);
                    multi_tp_legacy_flush_passthrough_queues();
                    *packet_call->already_freed = 1;
                    return 0;
                }
                multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.tcp_calls);
                if (tcp_call_log_count < 200)
                {
                    printf("MULTI_TP_CALL: tp_Handler l4_len=%d rqts_tpid=%d rqts_div=%d recv_tap=%d peer_tap=%d\n",
                           packet_call->l4_len,
                           packet_call->rqts->tpid,
                           packet_call->rqts->divert_port_number,
                           packet_call->rqts->recv_tap_if,
                           packet_call->rqts->peer_tap_if);
                    tcp_call_log_count++;
                }
                tp_Handler(packet_call->rqts,
                           packet_call->l4_len,
                           packet_call->l4_hdr,
                           packet_call->already_freed);
                if (tcp_call_log_count < 200)
                {
                    printf("MULTI_TP_CALL_DONE: tp_Handler already_freed=%d\n",
                           *packet_call->already_freed);
                    tcp_call_log_count++;
                }
                multi_tp_legacy_flush_passthrough_queues();
                return 0;
            }
            if (packet_call->pkt->flow.proto == SCPSCTP)
            {
                multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.tcp_calls);
                tp_CompressedHandler(packet_call->rqts,
                                     packet_call->l4_len,
                                     packet_call->l4_hdr);
                multi_tp_legacy_flush_passthrough_queues();
                return 0;
            }
            if (packet_call->pkt->flow.proto == IPPROTO_UDP)
            {
                multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.udp_calls);
                udp_Handler(packet_call->rqts,
                            packet_call->l4_len,
                            packet_call->l4_hdr);
                multi_tp_legacy_flush_passthrough_queues();
                return 0;
            }

            multi_tp_legacy_stats_inc(&g_multi_tp_legacy_stats.other_calls);
            multi_tp_bridge_log_ipv4_tx(unused_worker,
                                        "other_proto",
                                        packet_call->pkt,
                                        (uint16_t)packet_call->rqts->peer_tap_if,
                                        packet_call->pkt->pkt_len,
                                        packet_call->pkt->flow.proto);
            other_proto_Handler(packet_call->rqts->interface,
                                &worker_runtime->in_data,
                                MAX_MTU,
                                NULL,
                                packet_call->rqts,
                                packet_call->rqts->tpid);
            multi_tp_legacy_flush_passthrough_queues();
            *packet_call->already_freed = 1;
            return 0;
        }

        rc = multi_tp_legacy_run_bound(worker,
                                       multi_tp_legacy_packet_cb,
                                       &call);
    }

    if (rc == 0)
    {
        worker->proto_ctx.legacy_bridge_ready = true;
        worker->proto_ctx.packets_delivered++;
        if (worker->proto_ctx.packets_delivered == 1)
        {
            printf("multi-TP worker=%u cpu=%d delivered first packet to legacy stack\n",
                   worker->worker_id,
                   multi_tp_bridge_current_cpu());
        }
    }

    if (!already_freed)
    {
        my_free(ll_pkt);
    }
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
