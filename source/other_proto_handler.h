#ifndef OTHER_PROTO_HANDLER_H
#define OTHER_PROTO_HANDLER_H 

#include "../include/scps.h"
#include "scpstp.h"
#include "../include/scpserrno.h"
#include "tp_debug.h"
#include "gateway.h"
#include <stdio.h>
#include <math.h>

#ifdef SCPSSP
#include "scps_sp.h"
#endif /* SCPSSP */

#include "rt_alloc.h"

#include "scps_ip.h"
#include "scps_np.h"
#include "rs_config.h"
#include "other_proto_types.h"

#ifndef NO_CVS_IDENTIFY
static char CVSID[] = "$RCSfile: other_proto_handler.h,v $ -- $Revision: 1.4 $\n";
#endif

/*
 * Handler for incoming TP packets.
 */
void other_proto_init ();

void add_route_for_other_proto(route *rt);
void del_route_for_other_proto(int route_sock_id);
void other_proto_Handler (struct _interface *interface, struct _ll_queue_element **buffer, int max_len, int *offset, scps_np_rqts *rqts, unsigned char proto);
void other_proto_emit();

#ifdef TAP_INTERFACE
void other_proto_non_ip_Handler (int interface_side, struct _ll_queue_element **buffer, scps_np_rqts *rqts, int fd);
void other_proto_non_ip_emit();
void other_proto_ipv6_Handler (int interface_side, struct _ll_queue_element **buffer, scps_np_rqts *rqts, int fd);
void other_proto_ipv6_emit();
#endif

#endif /* OTHER_PROTO_HANDLER_H */
