#ifndef MULTI_TP_RUNTIME_H
#define MULTI_TP_RUNTIME_H

#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>

#include "../include/scps.h"
#include "../include/dpdkinit.h"
#include "rs_config.h"

#define MULTI_TP_MAX_WORKERS 16
#define MULTI_TP_RING_SIZE 4096
#define MULTI_TP_PKT_DATA_LEN MAX_LL_DATA

typedef struct multi_tp_flow_key {
    uint32_t addr_lo;
    uint32_t addr_hi;
    uint16_t port_lo;
    uint16_t port_hi;
    uint8_t proto;
} multi_tp_flow_key;

typedef struct multi_tp_ingress_pkt {
    uint16_t ingress_port;
    uint16_t pkt_len;
    uint16_t ether_type;
    int32_t divert_port_number;
    uint64_t timestamp_us;
    uint32_t rss_hash;
    bool is_ipv4;
    multi_tp_flow_key flow;
    unsigned char src_mac_addr[6];
    unsigned char dst_mac_addr[6];
    uint8_t data[MULTI_TP_PKT_DATA_LEN];
} multi_tp_ingress_pkt;

typedef struct multi_tp_tx_desc {
    uint16_t egress_port;
    uint16_t pkt_len;
    uint64_t send_time_us;
    uint8_t *pkt_data;
} multi_tp_tx_desc;

typedef enum multi_tp_ctrl_type {
    MULTI_TP_CTRL_INIT_CONTEXT = 1,
    MULTI_TP_CTRL_RELOAD_CONFIG = 2,
    MULTI_TP_CTRL_STOP = 3
} multi_tp_ctrl_type;

typedef struct multi_tp_ctrl_msg {
    multi_tp_ctrl_type type;
    uint64_t config_generation;
} multi_tp_ctrl_msg;

typedef struct multi_tp_proto_ctx {
    unsigned worker_id;
    bool initialized;
    bool legacy_bridge_ready;
    uint64_t config_generation;
    uint64_t packets_seen;
    uint64_t packets_delivered;
    uint64_t maintenance_runs;
    uint64_t ctrl_messages_seen;
    uint64_t last_maintenance_us;
    GW_ifs gw_cfg;
} multi_tp_proto_ctx;

typedef struct multi_tp_worker_ctx {
    unsigned worker_id;
    volatile int *stop_requested;
    void *legacy_runtime;
    struct rte_ring *rx_ring;
    struct rte_ring *ctrl_ring;
    struct rte_ring *tx_ring;
    pthread_t thread;
    bool thread_started;
    volatile uint64_t rx_packets;
    volatile uint64_t dropped_packets;
    volatile uint64_t ctrl_messages;
    volatile uint64_t tcp_packets;
    volatile uint64_t udp_packets;
    volatile uint64_t other_packets;
    multi_tp_proto_ctx proto_ctx;
} multi_tp_worker_ctx;

typedef struct multi_tp_runtime {
    unsigned worker_count;
    volatile int stop_requested;
    uint64_t config_generation;
    volatile uint64_t tx_enqueued;
    volatile uint64_t tx_sent;
    volatile uint64_t tx_dropped;
    pthread_t rx_thread;
    pthread_t tx_thread;
    bool rx_thread_started;
    bool tx_thread_started;
    struct rte_ring *tx_ring;
    multi_tp_worker_ctx workers[MULTI_TP_MAX_WORKERS];
} multi_tp_runtime;

int multi_tp_parse_workers_arg(const char *arg);
void multi_tp_set_requested_workers(unsigned worker_count);
bool multi_tp_is_requested(void);
unsigned multi_tp_requested_workers(void);

int multi_tp_runtime_init(multi_tp_runtime *runtime, unsigned worker_count);
int multi_tp_runtime_start(multi_tp_runtime *runtime);
void multi_tp_runtime_stop(multi_tp_runtime *runtime);
void multi_tp_runtime_destroy(multi_tp_runtime *runtime);
bool multi_tp_runtime_tx_path_active(void);
int multi_tp_runtime_enqueue_tx_copy(uint16_t egress_port,
    const void *pkt_data,
    uint16_t pkt_len);
int multi_tp_runtime_enqueue_tx_owned(uint16_t egress_port,
    uint8_t *pkt_data,
    uint16_t pkt_len);
int multi_tp_runtime_enqueue_tx_owned_at(uint16_t egress_port,
    uint8_t *pkt_data,
    uint16_t pkt_len,
    uint64_t send_time_us);
int multi_tp_runtime_reload_active_config(void);

unsigned multi_tp_flow_to_worker(const multi_tp_runtime *runtime,
    const multi_tp_flow_key *key);
int multi_tp_ingress_from_mbuf(struct rte_mbuf *mbuf,
    multi_tp_ingress_pkt *pkt);
int multi_tp_dispatch_packet(multi_tp_runtime *runtime,
    const struct rte_mbuf *mbuf,
    multi_tp_ingress_pkt *pkt);

#endif
