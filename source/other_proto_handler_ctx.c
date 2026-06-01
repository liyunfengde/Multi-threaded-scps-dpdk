#ifdef GATEWAY

#include "../include/scps.h"
#include "scpstp.h"
#include "../include/scpserrno.h"
#include "tp_debug.h"
#include "gateway.h"
#include <stdio.h>
#include <math.h>

#include "other_proto_handler.h"

#ifdef SCPSSP
#include "scps_sp.h"
#endif /* SCPSSP */

#ifdef GATEWAY_ROUTER
#include "rt_alloc.h"
#endif /* GATEWAY_ROUTER */

#ifdef TAP_INTERFACE
#include "tap.h"
#endif /* TAP_INTERFACE */

#include "scps_ip.h"
#include "scps_np.h"
#include "scps_defines.h"
#include "scps_runtime_context.h"

int scps_np_get_template (scps_np_rqts * rqts, scps_np_template * templ);
 
#ifdef GATEWAY
#include "rs_config.h"
int init_port_number_offset;
#endif /* GATEWAY */

#ifdef Sparc
#ifndef SOLARIS
extern int gettimeofday (struct timeval *tp, struct timezone *tzp);
#endif /* SOLARIS */
#endif /* Sparc */

extern struct _interface *sock_interface;
extern struct _interface *divert_interface;

#ifndef NO_CVS_IDENTIFY
static char CVSID[] = "$RCSfile: other_proto_handler.c,v $ -- $Revision: 1.10 $\n";
#endif

int abs (int i);		/* test function prototype */

static inline uint32_t
other_proto_csum16_add(uint32_t sum, uint16_t v)
{
	return sum + (uint32_t)v;
}

static inline uint32_t
other_proto_csum16_add_bytes(uint32_t sum, const uint8_t *buf, uint32_t len)
{
	uint32_t i = 0;

	while ((i + 1) < len)
	{
		uint16_t w = ((uint16_t)buf[i] << 8) | (uint16_t)buf[i + 1];
		sum = other_proto_csum16_add(sum, w);
		i += 2;
	}
	if (i < len)
	{
		uint16_t w = ((uint16_t)buf[i] << 8);
		sum = other_proto_csum16_add(sum, w);
	}
	return sum;
}

static inline uint16_t
other_proto_csum16_fold(uint32_t sum)
{
	while (sum >> 16)
	{
		sum = (sum & 0xFFFFu) + (sum >> 16);
	}
	return (uint16_t)sum;
}

static inline uint16_t
other_proto_csum16_finish(uint32_t sum)
{
	return (uint16_t)(~other_proto_csum16_fold(sum));
}

static void
other_proto_fix_ipv4_l4_cksum_in_frame(uint8_t *frame, int frame_len, int l3_off)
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

	if (frame == NULL || l3_off < 0 || frame_len <= (l3_off + ip_min_hlen))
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
	if (ihl < ip_min_hlen || frame_len < (l3_off + ihl))
	{
		return;
	}

	tot_len = ((int)ip[2] << 8) | (int)ip[3];
	if (tot_len < ihl || frame_len < (l3_off + tot_len))
	{
		return;
	}

	proto = ip[9];

	ip[10] = 0;
	ip[11] = 0;
	{
		uint16_t ip_ck = other_proto_csum16_finish(
			other_proto_csum16_add_bytes(0, ip, (uint32_t)ihl));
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
		sum = other_proto_csum16_add_bytes(sum, ip + 12, 8);
		sum = other_proto_csum16_add(sum, (uint16_t)proto);
		sum = other_proto_csum16_add(sum, (uint16_t)l4_len);
		sum = other_proto_csum16_add_bytes(sum, l4, (uint32_t)l4_len);
		tcp_ck = other_proto_csum16_finish(sum);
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
		sum = other_proto_csum16_add_bytes(sum, ip + 12, 8);
		sum = other_proto_csum16_add(sum, (uint16_t)proto);
		sum = other_proto_csum16_add(sum, (uint16_t)l4_len);
		sum = other_proto_csum16_add_bytes(sum, l4, (uint32_t)l4_len);
		udp_ck = other_proto_csum16_finish(sum);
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
		icmp_ck = other_proto_csum16_finish(
			other_proto_csum16_add_bytes(0, l4, (uint32_t)l4_len));
		l4[2] = (uint8_t)(icmp_ck >> 8);
		l4[3] = (uint8_t)(icmp_ck & 0xFF);
	}
}

//other_proto_pkt_t *pkt;
/*
 * Handler for incoming TP packets.
 */
void other_proto_init()
{
    	int i, j, k;

	other_proto_initialized = 1;

	//pkt = (other_proto_pkt_t *) my_malloc (sizeof (other_proto_pkt_t));
	for (j = 0; j < 2; j++) 
	{
		for(k = 0; k < MAX_MCPC_DST_STA; k++)
		{
			other_proto[j].r_and_q[k].sign = 0;
			other_proto[j].r_and_q[k].q = q_create ();
			other_proto[j].r_and_q[k].rt = NULL;
		}
	}

    	for (i = 0; i < 2; i++)
	{
		for(j = 0; j < MAX_MCPC_DST_STA; j++)
		{
			other_proto_non_ip[i].r_and_q[j].sign = 0;
			other_proto_non_ip[i].r_and_q[j].q = q_create ();
			other_proto_non_ip[i].r_and_q[j].rt = NULL;
		}
   	}
    
	for (i = 0; i < 2; i++)
	{
		for(j = 0; j < MAX_MCPC_DST_STA; j++)
		{
			other_proto_ipv6[i].r_and_q[j].sign = 0;
			other_proto_ipv6[i].r_and_q[j].q = q_create ();
			other_proto_ipv6[i].r_and_q[j].rt = NULL;
		}
    	}

	/////////////////////////////////////////////////////////////

	other_proto[AIF].r_and_q[0].sign = 1;				
	other_proto[AIF].r_and_q[0].rt = def_route;
	other_proto[BIF].r_and_q[MAX_MCPC_DST_STA-1].sign = 1;				
	other_proto[BIF].r_and_q[MAX_MCPC_DST_STA-1].rt = other_route;

	other_proto_non_ip[AIF].r_and_q[0].sign = 1;
	other_proto_non_ip[AIF].r_and_q[0].rt = def_route;
	other_proto_non_ip[BIF].r_and_q[0].sign = 1;
	other_proto_non_ip[BIF].r_and_q[0].rt = other_route;

	other_proto_ipv6[AIF].r_and_q[0].sign = 1;
	other_proto_ipv6[AIF].r_and_q[0].rt = def_route;
	other_proto_ipv6[BIF].r_and_q[0].sign = 1;
	other_proto_ipv6[BIF].r_and_q[0].rt = other_route;
}

void add_route_for_other_proto(route *rt)
{
	int k=0;

	for(k = 0; k < MAX_MCPC_DST_STA - 1; k++)
	{
		if(other_proto[BIF].r_and_q[k].sign == 0)
		{
			other_proto[BIF].r_and_q[k].sign = 1;				
			other_proto[BIF].r_and_q[k].rt = rt;
			break;
		}
	}
}

void del_route_for_other_proto(int route_sock_id)
{
	int k=0;
	other_proto_pkt_t *pkt;

	for(k = 0; k < MAX_MCPC_DST_STA - 1; k++)
	{
		if(other_proto[BIF].r_and_q[k].sign == 1)
		{
			if(other_proto[BIF].r_and_q[k].rt->route_sock_id == route_sock_id)
			{
				other_proto[BIF].r_and_q[k].sign = 0;				
				other_proto[BIF].r_and_q[k].rt = NULL;

				while(pkt = (other_proto_pkt_t *)q_deq (other_proto[BIF].r_and_q[k].q))
				{
					if(pkt)
						my_free (pkt);
				}

				break;
			}
		}
	}
}

void other_proto_Handler (interface, buffer, max_len, offset, rqts, proto)
struct _interface *interface;
struct _ll_queue_element **buffer;
int max_len;
int *offset;
scps_np_rqts *rqts;
unsigned char proto;
{
	other_proto_pkt_t *pkt;
	int interface_side = -1;
	int fd;
	int k = 0;
	static int other_proto_handler_log_count = 0;

	uint32_t dst_ipaddr = 0;
    	uint32_t dst_netmask = 0;
    	uint32_t src_ipaddr = 0;
    	uint32_t src_netmask = 0;

	ip_template *ip = NULL;

	ip = (in_Header *)((void *)((*buffer)->data) + (*buffer)->offset);

#ifdef TAP_INTERFACE
	if (rqts->divert_port_number == gw_ifs.aif_divport) 
	{
		interface_side = BIF;
		fd = interface->tap_b_fd;
	}
	else 
	{
		interface_side = AIF;
		fd = interface->tap_a_fd;
	}
#else
	if ((*buffer)->divert_port_number == gw_ifs.aif_divport) 
	{
		interface_side = BIF;
		fd = interface->tun_c_fd;
	}
	else 
	{
		interface_side = AIF;
		fd = interface->tun_c_fd;
	}
#endif

	if (other_proto_handler_log_count < 200)
	{
		printf("other_proto_Handler: proto=%u divert_port=%d side=%d fd=%d size=%d offset=%d src=0x%x dst=0x%x\n",
		       (unsigned)proto,
		       rqts != NULL ? rqts->divert_port_number : -1,
		       interface_side,
		       fd,
		       (*buffer)->size,
		       (*buffer)->offset,
		       rqts != NULL ? rqts->ipv4_src_addr : 0,
		       rqts != NULL ? rqts->ipv4_dst_addr : 0);
		other_proto_handler_log_count++;
	}

	if(interface_side == AIF)
	{
		if (other_proto[interface_side].r_and_q[0].q->q_len <= gw_ifs.c_other_proto_qlen) 
		{
			pkt =  (other_proto_pkt_t *) my_malloc (sizeof (other_proto_pkt_t));

			if(!pkt)
			{
				printf("Gateway-->Function other_proto_Handler: my_malloc1 return NULL\n");
				fflush(stdout);
#ifdef TAP_INTERFACE
				free_ll_queue_element (rqts->interface, *buffer);
#else
				free_ll_queue_element (interface, *buffer);
#endif
				return;
			}

			pkt->fd = fd;

#ifdef TAP_INTERFACE
			memcpy (&(pkt->src_mac_addr [0]), &(rqts->src_mac_addr [0]),6);
			memcpy (&(pkt->dst_mac_addr [0]), &(rqts->dst_mac_addr [0]),6);

			pkt->frame_type = rqts->frame_type;
			pkt->mpls_depth = rqts->mpls_depth;  //MPLS

			memcpy (&(pkt->data [0]), (*buffer)->data, MAX_LL_DATA);

			pkt->length = (*buffer)->size;
			pkt->offset = (*buffer)->offset;
#else
			memcpy (&(pkt->data [0]), (*buffer)->data+(*buffer)->offset, (*buffer)->size);
			pkt->length = (*buffer)->size;
#endif

			q_addt (other_proto[interface_side].r_and_q[0].q, (char *) pkt); 
			printf("other_proto_Handler: enqueued AIF qlen=%d fd=%d\n",
			       other_proto[interface_side].r_and_q[0].q->q_len,
			       fd);
		}
	}

	if(interface_side == BIF)
	{
		for(k = 0; k < MAX_MCPC_DST_STA; k++)
		{
			if(other_proto[interface_side].r_and_q[k].sign == 1)
			{
				dst_ipaddr = other_proto[interface_side].r_and_q[k].rt->dst_ipaddr;
				dst_netmask = other_proto[interface_side].r_and_q[k].rt->dst_netmask;
				src_ipaddr = other_proto[interface_side].r_and_q[k].rt->src_ipaddr;
				src_netmask = other_proto[interface_side].r_and_q[k].rt->src_netmask;
						 
				if( ((ntohl(ip->nl_head.ipv4.destination) & dst_netmask) == (dst_ipaddr & dst_netmask)) && 
					((ntohl(ip->nl_head.ipv4.source) & src_netmask) == (src_ipaddr & src_netmask))
				)
					break;
			}
		}

		if( (k>=0) && (k<MAX_MCPC_DST_STA) )
		{
			if (other_proto[interface_side].r_and_q[k].q->q_len <= gw_ifs.c_other_proto_qlen) 
			{
				pkt =  (other_proto_pkt_t *) my_malloc (sizeof (other_proto_pkt_t));

				if(!pkt)
				{
					printf("Gateway-->Function other_proto_Handler: my_malloc2 return NULL\n");
					fflush(stdout);
#ifdef TAP_INTERFACE
					free_ll_queue_element (rqts->interface, *buffer);
#else
					free_ll_queue_element (interface, *buffer);
#endif
					return;
				}

				pkt->fd = fd;

#ifdef TAP_INTERFACE
				memcpy (&(pkt->src_mac_addr [0]), &(rqts->src_mac_addr [0]),6);
				memcpy (&(pkt->dst_mac_addr [0]), &(rqts->dst_mac_addr [0]),6);

				pkt->frame_type = rqts->frame_type;
				pkt->mpls_depth = rqts->mpls_depth;  //MPLS

				memcpy (&(pkt->data [0]), (*buffer)->data, MAX_LL_DATA);

				pkt->length = (*buffer)->size;
				pkt->offset = (*buffer)->offset;
#else
				memcpy (&(pkt->data [0]), (*buffer)->data+(*buffer)->offset, (*buffer)->size);
				pkt->length = (*buffer)->size;
#endif

				q_addt (other_proto[interface_side].r_and_q[k].q, (char *) pkt); 
				printf("other_proto_Handler: enqueued BIF idx=%d qlen=%d fd=%d route_dst=0x%x route_mask=0x%x route_src=0x%x src_mask=0x%x\n",
				       k,
				       other_proto[interface_side].r_and_q[k].q->q_len,
				       fd,
				       dst_ipaddr,
				       dst_netmask,
				       src_ipaddr,
				       src_netmask);
			}
		}
		else
		{
			printf("other_proto_Handler: no route match for BIF src=0x%x dst=0x%x\n",
			       rqts->ipv4_src_addr,
			       rqts->ipv4_dst_addr);
		}
	}

#ifdef TAP_INTERFACE
	free_ll_queue_element (rqts->interface, *buffer);
#else
	free_ll_queue_element (interface, *buffer);
#endif
}

void other_proto_emit ()
{
    	int i, k;
  	other_proto_pkt_t *pkt;
    	int rc;
	int len;

	//printf("other_proto_emit: AIF=%d, BIF=%d\n", AIF, BIF);
   	if(q_empty (other_proto[AIF].r_and_q[0].q)) 
	{
	} 
	else 
	{
		//while(!q_empty (other_proto[AIF].r_and_q[0].q))  //每次发送都把缓存的所有数据包(UDP)发完,这样能保证TCP和UDP和谐共享令牌桶,TCP主动避让,UDP不丢包!
		{
			if (1) 
				{	
					pkt = (other_proto_pkt_t *) q_deq (other_proto[AIF].r_and_q[0].q);

					if(!pkt)
					{
						printf("Gateway-->Function other_proto_emit: q_deq1 return NULL\n");
						fflush(stdout);
						return;
					}

#ifdef TAP_INTERFACE
					if( pkt->mpls_depth > 0 )  //mpls
					{
						//len = pkt->length;
       				pkt->offset -= SIZE_OF_MPLS_TAG*pkt->mpls_depth;
       	   		pkt->length += SIZE_OF_MPLS_TAG*pkt->mpls_depth;
					}

					if( (0x81==pkt->data[START_OF_FRAME_TYPE]) && (0x00==pkt->data[START_OF_FRAME_TYPE+1]) )  //vlan
					{
						len = pkt->length;
       				pkt->offset -= (SIZE_OF_ETHER_PART + SIZE_OF_8021Q_TAG);
       	   		pkt->length += (SIZE_OF_ETHER_PART + SIZE_OF_8021Q_TAG);
					}
					else
					{
						len = pkt->length;
       				pkt->offset -=SIZE_OF_ETHER_PART;
       	   		pkt->length +=SIZE_OF_ETHER_PART;
					}
					other_proto_fix_ipv4_l4_cksum_in_frame(pkt->data,
													 pkt->length,
													 pkt->offset);
					printf("other_proto_emit: dequeue AIF fd=%d len=%d offset=%d send_len=%d\n",
					       pkt->fd,
					       len,
					       pkt->offset,
					       pkt->length);
					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
					printf("other_proto_emit: AIF ll_tap_qk_send rc=%d fd=%d\n", rc, pkt->fd);
#else
					len = pkt->length;
					rc = write(pkt->fd, pkt->data, pkt->length);
#endif

					if (rc > 0) 
					{
       					
						if(other_proto[AIF].r_and_q[0].rt->current_credit - len > other_proto[AIF].r_and_q[0].rt->current_credit)
						{
						}
						else
							other_proto[AIF].r_and_q[0].rt->current_credit -= len;

#ifdef FLOW_CONTROL_THRESH
						if (other_proto[AIF].r_and_q[0].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) 
						{  
							if(other_proto[AIF].r_and_q[0].rt->flow_control - len > other_proto[AIF].r_and_q[0].rt->flow_control)
							{
							}
							else
								other_proto[AIF].r_and_q[0].rt->flow_control -= len;
						}
#endif
					}
				//printf("other_proto_handler.c 392\n");
					if (pkt)
						my_free (pkt);
				} 
				else if (gw_ifs.c_other_proto_xrate_drop == 1) 
				{
					pkt = (other_proto_pkt_t *) q_deq (other_proto[AIF].r_and_q[0].q);
					if (pkt)
						my_free (pkt);
				} 
				else 
				{
					//proposed by gujvjuan
					/*
					pkt = (other_proto_pkt_t *) q_deq (other_proto[AIF].r_and_q[0].q);

#ifdef TAP_INTERFACE
					len = pkt->length;
       				pkt->offset -=SIZE_OF_ETHER_PART;
       	   			pkt->length +=SIZE_OF_ETHER_PART;
					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
#else
					len = pkt->length;
					rc = write(pkt->fd, pkt->data, pkt->length);
#endif
					my_free (pkt);
					*/
				}
			}
		}

		for(k = 0; k < MAX_MCPC_DST_STA; k++)
		{
			if(other_proto[BIF].r_and_q[k].sign == 1)
			{
				if(q_empty (other_proto[BIF].r_and_q[k].q)) 
				{
				} 
				else 
				{
					//while(!q_empty (other_proto[BIF].r_and_q[k].q)) //每次发送都把缓存的所有数据包(UDP)发完,这样能保证TCP和UDP和谐共享令牌桶,TCP主动避让,UDP不丢包!
					{
						if (1/*( ((other_proto_pkt_t *)other_proto[BIF].r_and_q[k].q->q_head->qe_data)->length < other_proto[BIF].r_and_q[k].rt->current_credit) 
#ifdef FLOW_CONTROL_THRESH
							&& ((other_proto[BIF].r_and_q[k].rt->cong_control != FLOW_CONTROL_CONGESTION_CONTROL) ||
							((other_proto[BIF].r_and_q[k].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) &&
							(((other_proto_pkt_t *)other_proto[BIF].r_and_q[k].q->q_head->qe_data)->length < other_proto[BIF].r_and_q[k].rt->flow_control)))
#endif
							*/) 
						{	
							pkt = (other_proto_pkt_t *) q_deq (other_proto[BIF].r_and_q[k].q);

							if(!pkt)
							{
								printf("Gateway-->Function other_proto_emit: q_deq2 return NULL\n");
								fflush(stdout);
								return;
							}

#ifdef TAP_INTERFACE
							if( pkt->mpls_depth > 0 )  //mpls
							{
								//len = pkt->length;
       						pkt->offset -= SIZE_OF_MPLS_TAG*pkt->mpls_depth;
       	   				pkt->length += SIZE_OF_MPLS_TAG*pkt->mpls_depth;
							}				
							if( (0x81==pkt->data[START_OF_FRAME_TYPE]) && (0x00==pkt->data[START_OF_FRAME_TYPE+1]) )  //vlan
							{
								len = pkt->length;
       						pkt->offset -= (SIZE_OF_ETHER_PART + SIZE_OF_8021Q_TAG);
       	   				pkt->length += (SIZE_OF_ETHER_PART + SIZE_OF_8021Q_TAG);
							}
							else
							{
								len = pkt->length;
       						pkt->offset -=SIZE_OF_ETHER_PART;
       	   				pkt->length +=SIZE_OF_ETHER_PART;
							}
							other_proto_fix_ipv4_l4_cksum_in_frame(pkt->data,
														 pkt->length,
														 pkt->offset);
							printf("other_proto_emit: dequeue BIF idx=%d fd=%d len=%d offset=%d send_len=%d\n",
							       k,
							       pkt->fd,
							       len,
							       pkt->offset,
							       pkt->length);
							rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
							printf("other_proto_emit: BIF ll_tap_qk_send rc=%d fd=%d idx=%d\n",
							       rc,
							       pkt->fd,
							       k);
#else
							len = pkt->length;
							rc = write(pkt->fd, pkt->data, pkt->length);
#endif

							if (rc > 0) 
							{
       							
								if(other_proto[BIF].r_and_q[k].rt->current_credit - len > other_proto[BIF].r_and_q[k].rt->current_credit )
								{
								}
								else
									other_proto[BIF].r_and_q[k].rt->current_credit -= len;

#ifdef FLOW_CONTROL_THRESH
				    			if (other_proto[BIF].r_and_q[k].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) 
								{
										if(other_proto[BIF].r_and_q[k].rt->flow_control - len > other_proto[BIF].r_and_q[k].rt->flow_control )
										{
										}
										else
											other_proto[BIF].r_and_q[k].rt->flow_control -= len;

								}
#endif
							}
						//printf("other_proto_handler.c 497\n");
							if (pkt)
								my_free (pkt);
						} 
						else if (gw_ifs.c_other_proto_xrate_drop == 1) 
						{
							pkt = (other_proto_pkt_t *) q_deq (other_proto[BIF].r_and_q[k].q);
							if (pkt)
								my_free (pkt);
						} 
						else 
						{
							/*
							pkt = (other_proto_pkt_t *) q_deq (other_proto[BIF].r_and_q[k].q);
#ifdef TAP_INTERFACE				
							len = pkt->length;
       						pkt->offset -=SIZE_OF_ETHER_PART;
       	   					pkt->length +=SIZE_OF_ETHER_PART;
							rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
#else
							len = pkt->length;
							rc = write(pkt->fd, pkt->data, pkt->length);
#endif
							my_free (pkt);
							*/
						}
					}
				}
			}
		}
	
}

#ifdef TAP_INTERFACE

void other_proto_non_ip_Handler (interface_side, buffer, rqts, fd)
int interface_side;
struct _ll_queue_element **buffer;
scps_np_rqts *rqts;
int fd;
{
	other_proto_pkt_t *pkt;

	if (other_proto_non_ip[interface_side].r_and_q[0].q->q_len <= gw_ifs.c_other_proto_qlen) 
	{
		pkt =  (other_proto_pkt_t *) my_malloc (sizeof (other_proto_pkt_t));
			if(!pkt)
			{
				printf("Gateway-->Function other_proto_non_ip_Handler: my_malloc return NULL\n");
				fflush(stdout);
				free_ll_queue_element (rqts->interface, *buffer);
				return;
			}
		pkt->fd = fd;
		memcpy (&(pkt->data [0]), (*buffer)->data, (*buffer)->size);
		pkt->length = (*buffer)->size;
		pkt->offset = (*buffer)->offset;
		q_addt(other_proto_non_ip[interface_side].r_and_q[0].q, (char *) pkt);
	}	
        
	free_ll_queue_element (rqts->interface, *buffer);
}

void other_proto_non_ip_emit ()
{
	int j = 0;
  	other_proto_pkt_t *pkt;
    int rc;

	for(j=0; j<2; j++)
	{
		if (q_empty (other_proto_non_ip[j].r_and_q[0].q)) 
		{
		} 
		else 
		{
			//while(!q_empty (other_proto_non_ip[j].r_and_q[0].q))    //好处同上
			{
				if (1/*( ((other_proto_pkt_t *)other_proto_non_ip[j].r_and_q[0].q->q_head->qe_data)->length < other_proto_non_ip[j].r_and_q[0].rt->current_credit) 
#ifdef FLOW_CONTROL_THRESH
	   					&& ((other_proto_non_ip[j].r_and_q[0].rt->cong_control != FLOW_CONTROL_CONGESTION_CONTROL) ||
		    	       ((other_proto_non_ip[j].r_and_q[0].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) &&
						(((other_proto_pkt_t *)other_proto_non_ip[j].r_and_q[0].q->q_head->qe_data)->length < other_proto_non_ip[j].r_and_q[0].rt->flow_control)))
#endif
					*/) 
				{	
					pkt = (other_proto_pkt_t *) q_deq (other_proto_non_ip[j].r_and_q[0].q);
					if(!pkt)
					{
						printf("Gateway-->Function other_proto_non_ip_emit: q_deq return NULL\n");
						fflush(stdout);
						return;
					}
			
					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);

					if (rc > 0) 
					{       					
						if(other_proto_non_ip[j].r_and_q[0].rt->current_credit - rc > other_proto_non_ip[j].r_and_q[0].rt->current_credit)
						{
						}
						else
							other_proto_non_ip[j].r_and_q[0].rt->current_credit -= rc;

#ifdef FLOW_CONTROL_THRESH
						if (other_proto_non_ip[j].r_and_q[0].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) 
						{
       						
							if(other_proto_non_ip[j].r_and_q[0].rt->flow_control - rc > other_proto_non_ip[j].r_and_q[0].rt->flow_control)
							{
							}
							else
								other_proto_non_ip[j].r_and_q[0].rt->flow_control -= rc;
						}
#endif
					}

					if (pkt)
						my_free (pkt);		
				} 
				else if (gw_ifs.c_other_proto_xrate_drop == 1) 
				{
					pkt = (other_proto_pkt_t *) q_deq (other_proto_non_ip[j].r_and_q[0].q);
					if (pkt)
						my_free (pkt);	
				} 
				else 
				{	
					/*
					pkt = (other_proto_pkt_t *) q_deq (other_proto_non_ip[j].r_and_q[0].q);			
					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
					my_free (pkt);
					*/
				}
			}
		}
	}
}

void other_proto_ipv6_Handler (interface_side, buffer, rqts, fd)
int interface_side;
struct _ll_queue_element **buffer;
scps_np_rqts *rqts;
int fd;
{
	other_proto_pkt_t *pkt;

    if (other_proto_ipv6 [interface_side].r_and_q[0].q->q_len <= gw_ifs.c_other_proto_qlen) 
	{
        pkt =  (other_proto_pkt_t *) my_malloc (sizeof (other_proto_pkt_t));
			if(!pkt)
			{
				printf("Gateway-->Function other_proto_ipv6_Handler: my_malloc return NULL\n");
				fflush(stdout);
				free_ll_queue_element (rqts->interface, *buffer);
				return;
			}
		pkt->fd = fd;
        memcpy (&(pkt->data [0]), (*buffer)->data, (*buffer)->size);
        pkt->length = (*buffer)->size;
        pkt->offset = (*buffer)->offset;
        q_addt (other_proto_ipv6[interface_side].r_and_q[0].q, (char *) pkt);
    }
    
	free_ll_queue_element (rqts->interface, *buffer);
}

void other_proto_ipv6_emit ()
{
    int j;
    other_proto_pkt_t *pkt;
    int rc;

    for (j = 0; j < 2; j++) 
	{
        if (q_empty (other_proto_ipv6[j].r_and_q[0].q)) 
		{
        }
		else 
		{
			//while(!q_empty (other_proto_ipv6[j].r_and_q[0].q))
			{
				if (1/*( ((other_proto_pkt_t *)other_proto_ipv6[j].r_and_q[0].q->q_head->qe_data)->length < other_proto_ipv6[j].r_and_q[0].rt->current_credit)
#ifdef FLOW_CONTROL_THRESH
	   				&& ((other_proto_non_ip[j].r_and_q[0].rt->cong_control != FLOW_CONTROL_CONGESTION_CONTROL) ||
		    	       ((other_proto_non_ip[j].r_and_q[0].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) &&
			       (((other_proto_pkt_t *)other_proto_non_ip[j].r_and_q[0].q->q_head->qe_data)->length < other_proto_non_ip[j].r_and_q[0].rt->flow_control)))
#endif
					*/) 
				{
					pkt = (other_proto_pkt_t *) q_deq (other_proto_ipv6[j].r_and_q[0].q);

					if(!pkt)
					{
						printf("Gateway-->Function other_proto_ipv6_emit: q_deq1 return NULL\n");
						fflush(stdout);
						return;
					}

					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);

					if (rc > 0) 
					{						
						if(other_proto_ipv6[j].r_and_q[0].rt->current_credit - rc > other_proto_ipv6[j].r_and_q[0].rt->current_credit)
						{
						}
						else
							other_proto_ipv6[j].r_and_q[0].rt->current_credit -= rc;

#ifdef FLOW_CONTROL_THRESH
						if (other_proto_non_ip[j].r_and_q[0].rt->cong_control == FLOW_CONTROL_CONGESTION_CONTROL) 
						{
							if(other_proto_ipv6[j].r_and_q[0].rt->flow_control - rc > other_proto_ipv6[j].r_and_q[0].rt->flow_control)
							{
							}	
							else
								other_proto_ipv6[j].r_and_q[0].rt->flow_control -= rc;
						}
#endif
					}

                			if (pkt)
						my_free (pkt);	
				} 
				else if (gw_ifs.c_other_proto_xrate_drop == 1) 
				{
					pkt = (other_proto_pkt_t *) q_deq (other_proto_ipv6[j].r_and_q[0].q);
					if(!pkt)
					{
						printf("Gateway-->Function other_proto_ipv6_emit: q_deq2 return NULL\n");
						fflush(stdout);
						return;
					}
					if (pkt)
						my_free (pkt);	
				}
				else 
				{
					/*
					pkt = (other_proto_pkt_t *) q_deq (other_proto_ipv6[j].r_and_q[0].q);
					rc = ll_tap_qk_send (pkt->fd, pkt->data + pkt->offset, pkt->length);
					my_free (pkt);
					*/
				}
			}
        }
    }
}
#endif /* TAP_INTERFACE */

#endif /* GATEWAY */
