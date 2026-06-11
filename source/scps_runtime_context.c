#include "scps_runtime_context.h"
#include <string.h>

#undef scheduler
#undef tp_allsocs
#undef udp_allsocs
#undef route_list_head
#undef def_route
#undef other_route
#undef in_data
#undef out_data
#undef out_msg
#undef tp_now
#undef tp_id
#undef udp_id
#undef global_conn_ID
#undef socs_to_reset
#undef gateway_mega_udp_socket
#undef end_time
#undef elapsed_time
#undef rate_timer
#undef delayed_requested
#undef delayed_sent
#undef sigprocmask_count
#undef alarm_handler_sign
#undef timer_fn
#undef TS_ARRAY_LEN
#undef ts_array
#undef ts_index
#undef reset_rate_condition
#undef cluster_check
#undef tp_is_running
#undef local_addr
#undef ll_read_avail
#undef route_sock
#undef route_sock2
#undef route_socket_list
#undef sock_interface
#undef divert_interface
#undef timer_wheel
#undef timer_interval
#undef trans_loopback
#undef scps_udp_port
#undef scps_udp_port1
#ifdef GATEWAY_DUAL_INTERFACE
#undef special_port_number
#undef special_ip_addr
#endif
#ifdef GATEWAY
#undef gw_ifs
#undef other_proto
#undef other_proto_non_ip
#undef other_proto_ipv6
#undef other_proto_initialized
#endif
#ifdef FAIRER_GATEWAY
#undef start_s
#undef init_s
#undef current_s
#undef num_loops
#undef rate_condition
#endif
#undef sys_memory
#undef clust_mem_map
#undef cluster_id_counter

tp_Socket *tp_allsocs;
udp_Socket *udp_allsocs;
route *route_list_head;
route *def_route;
route *other_route;
struct _ll_queue_element *in_data;
byte out_data[MAX_MTU];
struct msghdr out_msg;
struct iovec out_iov[20];
unsigned short tp_id;
unsigned short udp_id;
short global_conn_ID;
reset_Socket *socs_to_reset;
scps_np_addr local_addr;
int gateway_mega_udp_socket = -1;
int ls;
int ll_read_avail;
struct timeval end_time;
float elapsed_time;
struct _timer rate_timer;
int write_count;
int send_count;
int udp_write_count;
int udp_send_count;
int delayed_requested;
int delayed_sent;
extern unsigned int sigprocmask_count;
extern unsigned int alarm_handler_sign;
procref timer_fn[TIMER_COUNT];
int TS_ARRAY_LEN = SCPS_TS_ARRAY_LEN_DEFAULT;
struct _times ts_array[SCPS_TS_ARRAY_LEN_DEFAULT];
int ts_index;
int reset_rate_condition = RESET_LOST_AND_REGAINED_RATE;
int cluster_check = 1;
int tp_is_running;
uint32_t tp_now;
uint32_t last_cluster_check;
scps_np_rqts rqts_in;
extern __thread struct _interface *sock_interface;
extern __thread struct _interface *divert_interface;
struct scps_timer_wheel timer_wheel;
int32_t timer_interval;
extern int trans_loopback;
extern int scps_udp_port;
extern int scps_udp_port1;
#ifdef GATEWAY_DUAL_INTERFACE
extern __thread int special_port_number;
extern __thread uint32_t special_ip_addr;
#endif
#ifdef FAIRER_GATEWAY
tp_Socket *start_s = NIL;
tp_Socket *init_s = NIL;
tp_Socket *current_s = NIL;
int num_loops;
int rate_condition = GW_LOST_AND_REGAINED_RATE;
#endif
#ifdef GATEWAY
#ifdef LOW_CPU_IDLE
int gw_no_delay;
#endif
extern __thread GW_ifs gw_ifs;
other_proto_q_t other_proto[2];
other_proto_q_t other_proto_non_ip[2];
other_proto_q_t other_proto_ipv6[2];
int other_proto_initialized;
#endif
int route_sock;
int route_sock2;
int route_socket_list[ROUTE_SOCKET_LIST_MAX];

/* TLS 指针：每个线程都可以绑定自己当前正在使用的协议上下文。
 * legacy 代码表面上仍在访问“全局变量”，
 * 实际会被下面这些 accessor 重定向到这里指向的 context。 */
/* 概念定义：
 * 1. context：协议运行时上下文。它不是线程本身，而是“某条线程此刻正在使用
 *    的那套协议状态容器”。
 * 2. TLS context 指针：g_scps_runtime_ctx。每个线程各自持有一份，用来告诉
 *    accessor 宏当前应该访问哪份 scps_runtime_context。 */
static __thread scps_runtime_context *g_scps_runtime_ctx;

/* 获取当前线程绑定的 context
 * 1. 功能：
 *    返回当前线程 TLS 中记录的 scps_runtime_context。
 * 2. 被哪个文件哪个函数调用：
 *    供项目内其他模块按需查询，核心绑定动作主要由 bridge 层驱动。
 * 3. 调用者功能：
 *    调用者通常想知道当前 legacy 代码究竟落在哪个 worker 的上下文里。 */
scps_runtime_context *scps_runtime_context_current(void)
{
    return g_scps_runtime_ctx;
}

/* 绑定当前线程的协议上下文
 * 1. 功能：
 *    把当前线程切换到指定 scps_runtime_context；置 NULL 表示解绑。
 * 2. 被哪个文件哪个函数调用：
 *    被 source/multi_tp_legacy_bridge.c 中的 multi_tp_legacy_run_bound()、
 *    multi_tp_legacy_do_init_once() 调用。
 * 3. 调用者功能：
 *    前者在包处理/maintenance 前后完成 worker runtime 绑定与解绑；
 *    后者在启动阶段把 scps_Init() 的初始化结果导入模板 runtime。 */
void scps_runtime_context_set(scps_runtime_context *ctx)
{
    /* bridge 在进入某个 worker 的 legacy runtime 前会调用这里，
     * 处理结束后再置回 NULL。 */
    g_scps_runtime_ctx = ctx;
}

/* 访问 scheduler 的统一入口
 * 1. 功能：
 *    如果当前线程绑定了 context，则返回私有 scheduler；
 *    否则回退到旧的进程级全局 scheduler。
 * 2. 被哪个文件哪个函数调用：
 *    不直接被某个单点调用，而是被 scps_runtime_context.h 中的宏
 *    `scheduler` 间接使用。
 * 3. 调用者功能：
 *    legacy 协议代码表面上在访问全局 `scheduler`，实际上通过这里被重定向。 */
void scps_runtime_context_init_ts(scps_runtime_context *ctx)
{
    if (ctx == NULL) {
        TS_ARRAY_LEN = SCPS_TS_ARRAY_LEN_DEFAULT;
        ts_index = 0;
        memset(ts_array, 0, sizeof(ts_array));
        return;
    }

    ctx->TS_ARRAY_LEN = SCPS_TS_ARRAY_LEN_DEFAULT;
    ctx->ts_index = 0;
    memset(ctx->ts_array, 0, sizeof(ctx->ts_array));
}

struct _scheduler *scps_runtime_scheduler_ref(void)
{
    extern struct _scheduler scheduler;
    /* 未绑定 context 时回退到旧全局；
     * 绑定后则改为访问当前线程私有的 context 字段。 */
    if (!g_scps_runtime_ctx) {
        return &scheduler;
    }
    return &g_scps_runtime_ctx->scheduler;
}

tp_Socket **scps_runtime_tp_allsocs_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &tp_allsocs;
    }
    return &g_scps_runtime_ctx->tp_allsocs;
}

udp_Socket **scps_runtime_udp_allsocs_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &udp_allsocs;
    }
    return &g_scps_runtime_ctx->udp_allsocs;
}

route **scps_runtime_route_list_head_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &route_list_head;
    }
    return &g_scps_runtime_ctx->route_list_head;
}

route **scps_runtime_def_route_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &def_route;
    }
    return &g_scps_runtime_ctx->def_route;
}

route **scps_runtime_other_route_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &other_route;
    }
    return &g_scps_runtime_ctx->other_route;
}

struct _ll_queue_element **scps_runtime_in_data_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &in_data;
    }
    return &g_scps_runtime_ctx->in_data;
}

byte *scps_runtime_out_data_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return out_data;
    }
    return g_scps_runtime_ctx->out_data;
}

struct msghdr *scps_runtime_out_msg_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &out_msg;
    }
    return &g_scps_runtime_ctx->out_msg;
}

uint32_t *scps_runtime_tp_now_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &tp_now;
    }
    return &g_scps_runtime_ctx->tp_now;
}

unsigned short *scps_runtime_tp_id_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &tp_id;
    }
    return &g_scps_runtime_ctx->tp_id;
}

unsigned short *scps_runtime_udp_id_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &udp_id;
    }
    return &g_scps_runtime_ctx->udp_id;
}

short *scps_runtime_global_conn_id_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &global_conn_ID;
    }
    return &g_scps_runtime_ctx->global_conn_ID;
}

reset_Socket **scps_runtime_socs_to_reset_ref(void)
{
    extern reset_Socket *socs_to_reset;
    if (!g_scps_runtime_ctx) {
        return &socs_to_reset;
    }
    return &g_scps_runtime_ctx->socs_to_reset;
}

int *scps_runtime_gateway_mega_udp_socket_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &gateway_mega_udp_socket;
    }
    return &g_scps_runtime_ctx->gateway_mega_udp_socket;
}

scps_np_addr *scps_runtime_local_addr_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &local_addr;
    }
    return &g_scps_runtime_ctx->local_addr;
}

int *scps_runtime_ll_read_avail_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &ll_read_avail;
    }
    return &g_scps_runtime_ctx->ll_read_avail;
}

struct timeval *scps_runtime_end_time_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &end_time;
    }
    return &g_scps_runtime_ctx->end_time;
}

float *scps_runtime_elapsed_time_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &elapsed_time;
    }
    return &g_scps_runtime_ctx->elapsed_time;
}

struct _timer *scps_runtime_rate_timer_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &rate_timer;
    }
    return &g_scps_runtime_ctx->rate_timer;
}

int *scps_runtime_delayed_requested_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &delayed_requested;
    }
    return &g_scps_runtime_ctx->delayed_requested;
}

int *scps_runtime_delayed_sent_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &delayed_sent;
    }
    return &g_scps_runtime_ctx->delayed_sent;
}

unsigned int *scps_runtime_sigprocmask_count_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &sigprocmask_count;
    }
    return &g_scps_runtime_ctx->sigprocmask_count;
}

unsigned int *scps_runtime_alarm_handler_sign_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &alarm_handler_sign;
    }
    return &g_scps_runtime_ctx->alarm_handler_sign;
}

procref *scps_runtime_timer_fn_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return timer_fn;
    }
    return g_scps_runtime_ctx->timer_fn;
}

int *scps_runtime_ts_array_len_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &TS_ARRAY_LEN;
    }
    return &g_scps_runtime_ctx->TS_ARRAY_LEN;
}

struct _times *scps_runtime_ts_array_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return ts_array;
    }
    return g_scps_runtime_ctx->ts_array;
}

int *scps_runtime_ts_index_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &ts_index;
    }
    return &g_scps_runtime_ctx->ts_index;
}

int *scps_runtime_reset_rate_condition_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &reset_rate_condition;
    }
    return &g_scps_runtime_ctx->reset_rate_condition;
}

int *scps_runtime_cluster_check_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &cluster_check;
    }
    return &g_scps_runtime_ctx->cluster_check;
}

int *scps_runtime_tp_is_running_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &tp_is_running;
    }
    return &g_scps_runtime_ctx->tp_is_running;
}

int *scps_runtime_route_sock_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &route_sock;
    }
    return &g_scps_runtime_ctx->route_sock;
}

int *scps_runtime_route_sock2_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &route_sock2;
    }
    return &g_scps_runtime_ctx->route_sock2;
}

int *scps_runtime_route_socket_list_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return route_socket_list;
    }
    return g_scps_runtime_ctx->route_socket_list;
}

struct _interface **scps_runtime_sock_interface_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &sock_interface;
    }
    return &g_scps_runtime_ctx->sock_interface;
}

struct _interface **scps_runtime_divert_interface_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &divert_interface;
    }
    return &g_scps_runtime_ctx->divert_interface;
}

struct scps_timer_wheel *scps_runtime_timer_wheel_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &timer_wheel;
    }
    return &g_scps_runtime_ctx->timer_wheel;
}

int32_t *scps_runtime_timer_interval_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &timer_interval;
    }
    return &g_scps_runtime_ctx->timer_interval;
}

int *scps_runtime_trans_loopback_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &trans_loopback;
    }
    return &g_scps_runtime_ctx->trans_loopback;
}

int *scps_runtime_scps_udp_port_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &scps_udp_port;
    }
    return &g_scps_runtime_ctx->scps_udp_port;
}

int *scps_runtime_scps_udp_port1_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &scps_udp_port1;
    }
    return &g_scps_runtime_ctx->scps_udp_port1;
}

#ifdef GATEWAY_DUAL_INTERFACE
int *scps_runtime_special_port_number_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &special_port_number;
    }
    return &g_scps_runtime_ctx->special_port_number;
}

uint32_t *scps_runtime_special_ip_addr_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &special_ip_addr;
    }
    return &g_scps_runtime_ctx->special_ip_addr;
}
#endif

#ifdef FAIRER_GATEWAY
tp_Socket **scps_runtime_start_s_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &start_s;
    }
    return &g_scps_runtime_ctx->start_s;
}

tp_Socket **scps_runtime_init_s_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &init_s;
    }
    return &g_scps_runtime_ctx->init_s;
}

tp_Socket **scps_runtime_current_s_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &current_s;
    }
    return &g_scps_runtime_ctx->current_s;
}

int *scps_runtime_num_loops_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &num_loops;
    }
    return &g_scps_runtime_ctx->num_loops;
}

int *scps_runtime_rate_condition_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &rate_condition;
    }
    return &g_scps_runtime_ctx->rate_condition;
}
#endif

#ifdef GATEWAY
GW_ifs *scps_runtime_gw_ifs_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &gw_ifs;
    }
    return &g_scps_runtime_ctx->gw_ifs;
}

other_proto_q_t *scps_runtime_other_proto_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return other_proto;
    }
    return g_scps_runtime_ctx->other_proto;
}

other_proto_q_t *scps_runtime_other_proto_non_ip_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return other_proto_non_ip;
    }
    return g_scps_runtime_ctx->other_proto_non_ip;
}

other_proto_q_t *scps_runtime_other_proto_ipv6_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return other_proto_ipv6;
    }
    return g_scps_runtime_ctx->other_proto_ipv6;
}

int *scps_runtime_other_proto_initialized_ref(void)
{
    if (!g_scps_runtime_ctx) {
        return &other_proto_initialized;
    }
    return &g_scps_runtime_ctx->other_proto_initialized;
}
#endif

/* Memory management TLS accessors for MCORE threading */

struct _sys_memory *scps_runtime_sys_memory_ref(void)
{
    if (!g_scps_runtime_ctx) {
        /* Fallback to static global (single-threaded mode) */
        extern struct _sys_memory _sys_memory_global;
        return &_sys_memory_global;
    }
    return &g_scps_runtime_ctx->sys_memory;
}

struct _clust_mem_map *scps_runtime_clust_mem_map_ref(void)
{
    if (!g_scps_runtime_ctx) {
        /* Fallback to static global (single-threaded mode) */
        extern struct _clust_mem_map _clust_mem_map_global;
        return &_clust_mem_map_global;
    }
    return &g_scps_runtime_ctx->clust_mem_map;
}

int *scps_runtime_cluster_id_counter_ref(void)
{
    if (!g_scps_runtime_ctx) {
        /* Fallback to static global (single-threaded mode) */
        extern int _cluster_id_global;
        return &_cluster_id_global;
    }
    return &g_scps_runtime_ctx->cluster_id_counter;
}
