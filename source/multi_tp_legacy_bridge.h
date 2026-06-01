#ifndef MULTI_TP_LEGACY_BRIDGE_H
#define MULTI_TP_LEGACY_BRIDGE_H

#include "multi_tp_runtime.h"

typedef struct multi_tp_legacy_stats {
    uint64_t init_calls;
    uint64_t tcp_calls;
    uint64_t udp_calls;
    uint64_t other_calls;
    uint64_t maintenance_calls;
    uint64_t init_failures;
    uint64_t packet_failures;
} multi_tp_legacy_stats;

int multi_tp_legacy_bridge_init(void);
int multi_tp_legacy_bridge_prepare_worker(multi_tp_worker_ctx *worker);
int multi_tp_legacy_bridge_handle_packet(multi_tp_worker_ctx *worker,
    const multi_tp_ingress_pkt *pkt);
int multi_tp_legacy_bridge_run_maintenance(multi_tp_worker_ctx *worker,
    bool force);
const GW_ifs *multi_tp_legacy_bridge_template_gw_ifs_ref(void);
void multi_tp_legacy_bridge_sync_template_gw_ifs(void);
void multi_tp_legacy_bridge_release_worker(multi_tp_worker_ctx *worker);
void multi_tp_legacy_bridge_get_stats(multi_tp_legacy_stats *stats);

#endif
