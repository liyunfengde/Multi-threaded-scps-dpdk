#ifndef OTHER_PROTO_TYPES_H
#define OTHER_PROTO_TYPES_H

#include "../include/scps.h"
#include "q.h"

#define AIF 0
#define BIF 1

#define OTHER_PROTO_QLEN_DEFAULT 5000
#define MAX_MCPC_DST_STA 20

typedef struct other_proto_pkt
{
    unsigned char data[MAX_LL_DATA];
    int length;
    int offset;
    int fd;
    unsigned char src_mac_addr[6];
    unsigned char dst_mac_addr[6];
    unsigned short frame_type;
    unsigned int mpls_depth;
} other_proto_pkt_t;

typedef struct a_rule_and_its_queue
{
    longword sign;
    queue *q;
    route *rt;
} rule_and_queue;

typedef struct other_pkt_q
{
    rule_and_queue r_and_q[MAX_MCPC_DST_STA];
} other_proto_q_t;

#endif
