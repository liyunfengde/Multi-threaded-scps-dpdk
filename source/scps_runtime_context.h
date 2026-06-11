#ifndef SCPS_RUNTIME_CONTEXT_H
#define SCPS_RUNTIME_CONTEXT_H

#include "scpstp.h"
#include "scpsudp.h"
#include "other_proto_types.h"
#include "../include/route.h"

struct _interface;

#ifdef GATEWAY
#include "rs_config.h"
#endif

struct _times {
    struct timeval t;
    uint32_t rtt;
};

#define SCPS_TS_ARRAY_LEN_DEFAULT 16

typedef struct scps_runtime_context {
    struct _scheduler scheduler;
    struct threads startup_thread;
    tp_Socket *tp_allsocs;
    udp_Socket *udp_allsocs;
    route *route_list_head;
    route *def_route;
    route *other_route;
    uint64_t config_generation;
    struct _ll_queue_element *in_data;
    byte out_data[MAX_MTU];
    struct msghdr out_msg;
    struct iovec out_iov[20];
    uint32_t tp_now;
    unsigned short tp_id;
    unsigned short udp_id;
    short global_conn_ID;
    reset_Socket *socs_to_reset;
    scps_np_addr local_addr;
    int gateway_mega_udp_socket;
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
    unsigned int sigprocmask_count;
    unsigned int alarm_handler_sign;
    procref timer_fn[TIMER_COUNT];
    int TS_ARRAY_LEN;
    struct _times ts_array[SCPS_TS_ARRAY_LEN_DEFAULT];
    int ts_index;
    int reset_rate_condition;
    int cluster_check;
    int tp_is_running;
    uint32_t last_cluster_check;
    scps_np_rqts rqts_in;
    struct _interface *sock_interface;
    struct _interface *divert_interface;
    struct scps_timer_wheel timer_wheel;
    int32_t timer_interval;
    int trans_loopback;
    int scps_udp_port;
    int scps_udp_port1;
#ifdef GATEWAY_DUAL_INTERFACE
    int special_port_number;
    uint32_t special_ip_addr;
#endif
#ifdef FAIRER_GATEWAY
    tp_Socket *start_s;
    tp_Socket *init_s;
    tp_Socket *current_s;
    int num_loops;
    int rate_condition;
#endif
#ifdef GATEWAY
#ifdef LOW_CPU_IDLE
    int gw_no_delay;
#endif
    GW_ifs gw_ifs;
    other_proto_q_t other_proto[2];
    other_proto_q_t other_proto_non_ip[2];
    other_proto_q_t other_proto_ipv6[2];
    int other_proto_initialized;
#endif
    int route_sock;
    int route_sock2;
    int route_socket_list[ROUTE_SOCKET_LIST_MAX];
    
    /* Thread-local memory management (TLS isolation for MCORE) */
    struct _sys_memory sys_memory;        /* Per-thread memory pool */
    struct _clust_mem_map clust_mem_map;  /* Per-thread cluster map */
    int cluster_id_counter;               /* Per-thread cluster ID generator */
} scps_runtime_context;

scps_runtime_context *scps_runtime_context_current(void);
void scps_runtime_context_set(scps_runtime_context *ctx);
void scps_runtime_context_init_ts(scps_runtime_context *ctx);

struct _scheduler *scps_runtime_scheduler_ref(void);
tp_Socket **scps_runtime_tp_allsocs_ref(void);
udp_Socket **scps_runtime_udp_allsocs_ref(void);
route **scps_runtime_route_list_head_ref(void);
route **scps_runtime_def_route_ref(void);
route **scps_runtime_other_route_ref(void);
struct _ll_queue_element **scps_runtime_in_data_ref(void);
byte *scps_runtime_out_data_ref(void);
struct msghdr *scps_runtime_out_msg_ref(void);
uint32_t *scps_runtime_tp_now_ref(void);
unsigned short *scps_runtime_tp_id_ref(void);
unsigned short *scps_runtime_udp_id_ref(void);
short *scps_runtime_global_conn_id_ref(void);
reset_Socket **scps_runtime_socs_to_reset_ref(void);
int *scps_runtime_gateway_mega_udp_socket_ref(void);
struct timeval *scps_runtime_end_time_ref(void);
float *scps_runtime_elapsed_time_ref(void);
struct _timer *scps_runtime_rate_timer_ref(void);
int *scps_runtime_delayed_requested_ref(void);
int *scps_runtime_delayed_sent_ref(void);
unsigned int *scps_runtime_sigprocmask_count_ref(void);
unsigned int *scps_runtime_alarm_handler_sign_ref(void);
procref *scps_runtime_timer_fn_ref(void);
int *scps_runtime_ts_array_len_ref(void);
struct _times *scps_runtime_ts_array_ref(void);
int *scps_runtime_ts_index_ref(void);
int *scps_runtime_reset_rate_condition_ref(void);
int *scps_runtime_cluster_check_ref(void);
int *scps_runtime_tp_is_running_ref(void);
scps_np_addr *scps_runtime_local_addr_ref(void);
int *scps_runtime_ll_read_avail_ref(void);
int *scps_runtime_route_sock_ref(void);
int *scps_runtime_route_sock2_ref(void);
int *scps_runtime_route_socket_list_ref(void);
struct _interface **scps_runtime_sock_interface_ref(void);
struct _interface **scps_runtime_divert_interface_ref(void);
struct scps_timer_wheel *scps_runtime_timer_wheel_ref(void);
int32_t *scps_runtime_timer_interval_ref(void);
int *scps_runtime_trans_loopback_ref(void);
int *scps_runtime_scps_udp_port_ref(void);
int *scps_runtime_scps_udp_port1_ref(void);
#ifdef GATEWAY_DUAL_INTERFACE
int *scps_runtime_special_port_number_ref(void);
uint32_t *scps_runtime_special_ip_addr_ref(void);
#endif
#ifdef FAIRER_GATEWAY
tp_Socket **scps_runtime_start_s_ref(void);
tp_Socket **scps_runtime_init_s_ref(void);
tp_Socket **scps_runtime_current_s_ref(void);
int *scps_runtime_num_loops_ref(void);
int *scps_runtime_rate_condition_ref(void);
#endif
#ifdef GATEWAY
GW_ifs *scps_runtime_gw_ifs_ref(void);
other_proto_q_t *scps_runtime_other_proto_ref(void);
other_proto_q_t *scps_runtime_other_proto_non_ip_ref(void);
other_proto_q_t *scps_runtime_other_proto_ipv6_ref(void);
int *scps_runtime_other_proto_initialized_ref(void);
#endif

/* Memory management TLS accessors */
struct _sys_memory *scps_runtime_sys_memory_ref(void);
struct _clust_mem_map *scps_runtime_clust_mem_map_ref(void);
int *scps_runtime_cluster_id_counter_ref(void);

#define scheduler (*scps_runtime_scheduler_ref())
#define tp_allsocs (*scps_runtime_tp_allsocs_ref())
#define udp_allsocs (*scps_runtime_udp_allsocs_ref())
#define route_list_head (*scps_runtime_route_list_head_ref())
#define def_route (*scps_runtime_def_route_ref())
#define other_route (*scps_runtime_other_route_ref())
#define in_data (*scps_runtime_in_data_ref())
#define out_data (scps_runtime_out_data_ref())
#define out_msg (*scps_runtime_out_msg_ref())
#define tp_now (*scps_runtime_tp_now_ref())
#define tp_id (*scps_runtime_tp_id_ref())
#define udp_id (*scps_runtime_udp_id_ref())
#define global_conn_ID (*scps_runtime_global_conn_id_ref())
#define socs_to_reset (*scps_runtime_socs_to_reset_ref())
#define gateway_mega_udp_socket (*scps_runtime_gateway_mega_udp_socket_ref())
#define end_time (*scps_runtime_end_time_ref())
#define elapsed_time (*scps_runtime_elapsed_time_ref())
#define rate_timer (*scps_runtime_rate_timer_ref())
#define delayed_requested (*scps_runtime_delayed_requested_ref())
#define delayed_sent (*scps_runtime_delayed_sent_ref())
#define sigprocmask_count (*scps_runtime_sigprocmask_count_ref())
#define alarm_handler_sign (*scps_runtime_alarm_handler_sign_ref())
#define timer_fn (scps_runtime_timer_fn_ref())
#define TS_ARRAY_LEN (*scps_runtime_ts_array_len_ref())
#define ts_array (scps_runtime_ts_array_ref())
#define ts_index (*scps_runtime_ts_index_ref())
#define reset_rate_condition (*scps_runtime_reset_rate_condition_ref())
#define cluster_check (*scps_runtime_cluster_check_ref())
#define tp_is_running (*scps_runtime_tp_is_running_ref())
#define local_addr (*scps_runtime_local_addr_ref())
#define ll_read_avail (*scps_runtime_ll_read_avail_ref())
#define route_sock (*scps_runtime_route_sock_ref())
#define route_sock2 (*scps_runtime_route_sock2_ref())
#define route_socket_list (scps_runtime_route_socket_list_ref())
#define sock_interface (*scps_runtime_sock_interface_ref())
#define divert_interface (*scps_runtime_divert_interface_ref())
#define timer_wheel (*scps_runtime_timer_wheel_ref())
#define timer_interval (*scps_runtime_timer_interval_ref())
#ifdef FAIRER_GATEWAY
#define start_s (*scps_runtime_start_s_ref())
#define init_s (*scps_runtime_init_s_ref())
#define current_s (*scps_runtime_current_s_ref())
#define num_loops (*scps_runtime_num_loops_ref())
#define rate_condition (*scps_runtime_rate_condition_ref())
#endif
#ifdef GATEWAY
#define gw_ifs (*scps_runtime_gw_ifs_ref())
#define other_proto (scps_runtime_other_proto_ref())
#define other_proto_non_ip (scps_runtime_other_proto_non_ip_ref())
#define other_proto_ipv6 (scps_runtime_other_proto_ipv6_ref())
#define other_proto_initialized (*scps_runtime_other_proto_initialized_ref())
#endif

/* 线程局部内存池：与 scheduler 等 TLS 宏同一模式。
 * 注意：宏名 cluster_id_counter 不可叫 cluster_id，会与 mbcluster.cluster_id 冲突。
 * 访问 runtime 结构体成员（runtime->sys_memory 等）的文件须先 #undef 这些宏。 */
#define sys_memory (*(scps_runtime_sys_memory_ref()))
#define clust_mem_map (*(scps_runtime_clust_mem_map_ref()))
#define cluster_id_counter (*(scps_runtime_cluster_id_counter_ref()))

#endif
