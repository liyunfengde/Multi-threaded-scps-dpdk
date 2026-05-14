/* for clock_ValueRough */
#include <sys/time.h>

#include "../include/scps.h"
#include "scps_defines.h"
#include "scpstp.h"

/* for setup_lower */
#include <sys/types.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <sys/uio.h>
#include <fcntl.h>

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>

#include "../include/dpdkinit.h"

#include "ll.h"
#include "multi_tp_runtime.h"
#include "scps_runtime_context.h"

/*
 * This legacy file still declares TLS globals and K&R-style parameters whose
 * identifiers now overlap with runtime-context compatibility macros.
 * Keep the runtime header available for shared type declarations, but avoid
 * textual macro substitution breaking these legacy declarations/definitions.
 */
#undef sock_interface
#undef divert_interface
#undef local_addr
#ifdef SCPS_RI_CONSOLE
#include "scps_ri_console.h"
#endif /* SCPS_RI_CONSOLE */

#ifdef LOGGER
#include "pcap.h"
#define DLT_CCSDS_PATH 20
#define DEFAULT_PATH_SNAP 256
#define TIMEZ_OFFSET 0 /* not sure about this - works for U.S. */
#endif				   /* LOGGER */

#define DIVERT_PORT 52000
#define LL_RING_CAPACITY 262144

#ifdef GATEWAY
#include "rs_config.h"
extern int divert_insert_rule;
#endif /* GATEWAY */

#ifdef ENCAP_DIVERT
int divert_socket;
#endif /* ENCAP_DIVERT */

#ifdef SCPS_RI_CONSOLE
struct sockaddr_in sin_command;
int s_command;
#endif /* SCPS_RI_CONSOLE */

#ifdef TAP_INTERFACE
#include "tap.h"
#endif /* TAP_INTERFACE */

static int ll_lockless_runtime_enabled(void)
{
	return multi_tp_is_requested();
}

#ifndef NO_CVS_IDENTIFY
static char CVSID[] = "$RCSfile: ll_support.c,v $ -- $Revision: 1.53 $\n";
#endif

extern void *my_malloc(size_t size);
#ifndef LINUX
extern void *memset(void *s, int c, size_t n);
#endif /* LINUX */
#include <stdarg.h>
extern void err_dump();

#include <unistd.h>
extern pid_t getpid(void);

__thread struct _interface *sock_interface;
__thread struct _interface *divert_interface;

#if !defined(errno)
extern int errno;
#endif /* !defined(errno) */

struct timeval mytime;

spanner_ip_addr spanner_address;

#ifdef ENCAP_RAW
uint32_t header[5];
#endif /* ENCAP_RAW */

struct iovec iov[2]; /* scatter/gather array for sndmsg */
struct msghdr msg;	 /* the message for sndmsg */

#ifdef __FreeBSD__
#define __ISBSDISH__
#endif /* __FreeBSD__ */
#ifdef __NetBSD__
#define __ISBSDISH__
#endif /* __NetBSD__ */

#ifdef __OpenBSD__
#define __ISBSDISH__
#endif /* __OpenBSD__ */

#ifdef SOLARIS
#define __ISBSDISH__
#endif /* SOLARIS */

#ifdef DIVERT_N_RAWIP
#define __ISBSDISH__
#endif /* DIVERT_N_RAWIP */
#undef DEBUG
#undef RCV_DEBUG

int trans_loopback = 0;
int scps_udp_port = SCPS_UDP_PORT;
int scps_udp_port1 = Other_SCPS_UDP_PORT;

#ifdef GATEWAY_DUAL_INTERFACE
__thread int special_port_number = SCPS_UDP_PORT;
__thread uint32_t special_ip_addr = 0;
#endif /* GATEWAY_DUAL_INTERFACE */

#ifdef SCPS_RI_CONSOLE
#include "route.h"
#endif /* SCPS_RI_CONSOLE */

#ifdef GATEWAY
#ifdef LOW_CPU_IDLE
extern int gw_no_delay;
#endif /* LOW_CPU_IDLE */
#endif /* GATEWAY */

uint32_t timebefore = 0;
static uint32_t ll_ring_name_id = 0;

#ifdef LOGGER
static char *logfile = "logfile"; /* packet log filename */
static FILE *lf;				  /* packet log file handle */

extern struct timeval lltimeout;

extern sigset_t alarmset;

int init_logger(void)
{
	lf = fopen(logfile, "w");
	/* lf = fopen(logfile, "a"); */
	if (lf == NULL)
	{
		fprintf(stderr, "error opening packet log file: %s\n", logfile);
		return -1;
	}

	if ((sf_write_header(lf, 1, TIMEZ_OFFSET, DEFAULT_PATH_SNAP)) < 0)
	{
		fprintf(stderr, "error initializing log file\n");
		return -1;
	}

	fflush(lf);
	return 1;
}
#endif /* LOGGER */

uint32_t local_inet;
extern unsigned int portmask;
extern volatile uint8_t quit_signal;

/*
 * set up a lower-layer socket and return a socket descriptor for it
 *  usage:  sd = setup_lower(remote_internet_addr);
 */

struct _interface *
create_interface(spanner_ip_addr local_addr, spanner_ip_addr span_addr)
{
	struct _interface *interface, *index;
	struct sockaddr_in local_sock_addr;
	struct sockaddr_in useless_addr;

#ifdef LL_BUFFER
	int optlen, rcvbuff, sndbuff;
#endif /* LL_BUFFER */

#ifdef __ISBSDISH__
	int hincl = 0;
#endif /* __ISBSDISH__ */

	spanner_address = span_addr;
	if (!(local_addr))
		get_local_internet_addr((char *)&local_addr);

	interface = (struct _interface *)my_malloc(sizeof(struct _interface));
	if (!interface)
	{
		printf("Gateway-->Function create_interface: my_malloc return NULL\n");
		fflush(stdout);
		return NULL;
	}
	memset(interface, 0, sizeof(struct _interface));
	initialize_interface(interface, local_addr);
	index = interface;
	sock_interface = interface;

	sock_interface->local_ipaddr = local_addr;
	sock_interface->remote_ipaddr = span_addr;

#ifdef LL_RAWIP
	if (((interface->tp_socket = socket(AF_INET, SOCK_RAW, SCPSTP)) < 0) ||
		((interface->ctp_socket = socket(AF_INET, SOCK_RAW, SCPSCTP)) < 0) ||
		((interface->udp_socket = socket(AF_INET, SOCK_RAW, SCPSUDP)) < 0) ||
		((interface->sp_socket = socket(AF_INET, SOCK_RAW, SP)) < 0) ||
#ifdef DIVERT_N_RAWIP
		((interface->raw_socket = socket(AF_INET, SOCK_RAW, IPPROTO_RAW)) < 0) ||
#endif /*  DIVERT_N_RAWIP */
		((interface->np_socket = socket(AF_INET, SOCK_RAW, SCPSNP)) < 0))
#elif ENCAP_RAW
	if ((interface->raw_socket = socket(AF_INET, SOCK_RAW, IPPROTO_RAW)) < 0)
#else  /* must be ENCAP_UDP */
	if ((interface->udp_socket = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
#endif /* LL_RAWIP */
	{
#ifdef LL_RAWIP
		syslog(LOG_ERR,
			   "setup_lower:  can't create RAW_IP socket\n Are you sure that you have permissions to run over RAW_IP sockets?\n");
#elif ENCAP_RAW
		syslog(LOG_ERR."setup_lower:  can't create RAW_IP socket\n Are you sure that you have permissions to run over RAW_IP sockets?\n");
#elif ENCAP_UDP
		syslog(LOG_ERR, "setup_lower:  can't create SOCK_DGRAM socket");
#endif /* LL_RAWIP */
		return (0x0);
	}

	/*
	#ifdef SCPS_RI_CONSOLE
			if ((s_command = socket (AF_INET, SOCK_DGRAM, 0)) < 0) {
			  perror ("Creating SCPS RI console socket");
			  exit (0);
			}
	#endif
	*/

#ifdef __ISBSDISH__
#ifdef LL_RAWIP
	setsockopt(interface->tp_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
	setsockopt(interface->ctp_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
#ifdef DIVERT_N_RAWIP
	setsockopt(interface->raw_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
#endif /*  DIVERT_N_RAWIP */
	setsockopt(interface->udp_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
	setsockopt(interface->sp_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
	setsockopt(interface->np_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
#endif /* LL_RAWIP */

#ifdef ENCAP_RAW
	setsockopt(interface->raw_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
#endif /* ENCAP_RAW */

#endif /* __ISBSDISH__ */

#ifdef ENCAP_RAW
#ifdef IRIX
	header[0] = 0x45000000; /* version 4, hdr len 5, TOS 0 */
	header[0] = htonl(header[0]);
	/* Must OR in length (then clear) */
	header[1] = 0;			/* ID = 0, last frag, offset = 0 */
	header[2] = 0x20ff0000; /* TTL = 32, proto = raw ip, cksum = 0 */
	header[2] = htonl(header[2]);
	/* checksum must be filled in later */
	header[3] = local_addr; /* source IP address */
	/* header[3] = htonl(header[3]); */
	header[4] = 0; /* dest IP address - must be filled in later */

	iov[0].iov_base = (char *)header;
	iov[0].iov_len = sizeof(header);
#endif /* IRIX */

#ifdef SUNOS
	header[0] = 0x45000000; /* version 4, hdr len 5, TOS 0 */
	header[0] = htonl(header[0]);
	/* Must OR in length (then clear) */
	header[1] = 0;			/* ID = 0, last frag, offset = 0 */
	header[2] = 0x20ff0000; /* TTL = 32, proto = raw ip, cksum = 0 */
	header[2] = htonl(header[2]);
	/* checksum must be filled in later */
	header[3] = local_addr; /* source IP address */
	/* header[3] = htonl(header[3]); */
	header[4] = 0; /* dest IP address - must be filled in later */

	iov[0].iov_base = (char *)header;
	iov[0].iov_len = sizeof(header);
#endif /* SUNOS */
#endif /* ENCAP_RAW */

	/* set up for bind */
	memset((char *)&local_sock_addr, 0, sizeof(local_sock_addr));
	local_sock_addr.sin_family = AF_INET;
#ifdef LL_RAWIP
	local_sock_addr.sin_port = (short)0;
#elif ENCAP_RAW
	local_sock_addr.sin_port = (short)0;
#else  /* We must be using UDP */
	local_sock_addr.sin_port = htons(*scps_runtime_scps_udp_port_ref());
#endif /* LL_RAWIP */

	memcpy(&local_sock_addr.sin_addr, (char *)&local_addr, sizeof(local_addr));
#if defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
	local_sock_addr.sin_len = sizeof(local_sock_addr);
#endif /* __FreeBSD__ || __OpenBSD__ || __NetBSD__ */

#ifdef LL_RAWIP
	if ((bind(interface->tp_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0) ||
		(bind(interface->ctp_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0) ||
#ifdef DIVERT_N_RAWIP
		(bind(interface->raw_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0) ||
#endif /*  DIVERT_N_RAWIP */
		(bind(interface->udp_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0) ||
		(bind(interface->sp_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0) ||
		(bind(interface->np_socket, (struct sockaddr *)&local_sock_addr,
			  sizeof(local_sock_addr)) < 0))
		err_dump("setup_lower:  couldn't bind to local address");
#elif ENCAP_RAW
	if (bind(interface->raw_socket, (struct sockaddr *)&local_sock_addr,
			 sizeof(local_sock_addr)) < 0)
		err_dump("setup_lower:  couldn't bind to local address");
#elif ENCAP_UDP
	if (bind(interface->udp_socket, (struct sockaddr *)&local_sock_addr,
			 sizeof(local_sock_addr)) < 0)
	{
#ifdef LL_LOOPBACK
		/* The main UDP Port is in use, bind to the Other_SCPS_UDP_PORT */
		local_sock_addr.sin_port = htons(*scps_runtime_scps_udp_port1_ref());
		if (bind(interface->udp_socket, (struct sockaddr *)&local_sock_addr,
				 sizeof(local_sock_addr)) < 0)
			err_dump("setup_lower:  couldn't bind to local address");
		else
			*scps_runtime_trans_loopback_ref() = 1;
#else  /* LL_LOOPBACK */
		err_dump("setup_lower:  couldn't bind to local address");
#endif /* LL_LOOPBACK */
	}
#endif /* LL_RAWIP */

	/*
	#ifdef SCPS_RI_CONSOLE
			memset ((char *) &sin_command, 0, sizeof (sin_command));
			sin_command.sin_family = AF_INET;
			sin_command.sin_port = htons (GW_ROUTE_SERVER_PORT);
	#ifndef LINUX
			sin_command.sin_len = sizeof (sin_command);
	#endif
			sin_command.sin_addr.s_addr = htonl (INADDR_ANY);

			if (bind (s_command, (struct sockaddr *) &sin_command,
					  sizeof (sin_command)) < 0) {
			  perror ("Binding SCPS RI console socket");
			  exit (0);
			}
	printf ("CREATED SCPS RI CONSOLE SOCKET XX\n");
	#endif
	*/

#ifdef LL_RAWIP
	if ((fcntl(interface->tp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->ctp_socket, F_SETFL, O_NDELAY) > 0) ||
#ifdef DIVERT_N_RAWIP
		(fcntl(interface->raw_socket, F_SETFL, O_NDELAY) > 0) ||
#endif /*  DIVERT_N_RAWIP */
		(fcntl(interface->udp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->sp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->np_socket, F_SETFL, O_NDELAY) > 0))
		err_dump("fcntl problem");

	if ((fcntl(interface->tp_socket, F_SETOWN, getpid()) > 0) ||
#ifdef DIVERT_N_RAWIP
		(fcntl(interface->raw_socket, F_SETOWN, getpid()) > 0) ||
#endif /*  DIVERT_N_RAWIP */
		(fcntl(interface->udp_socket, F_SETOWN, getpid()) > 0) ||
		(fcntl(interface->sp_socket, F_SETOWN, getpid()) > 0) ||
		(fcntl(interface->np_socket, F_SETOWN, getpid()) > 0))
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->tp_socket, &llfd_set);
	if (interface->tp_socket > ll_max_socket)
		ll_max_socket = interface->tp_socket;

	FD_SET(interface->ctp_socket, &llfd_set);
	if (interface->ctp_socket > ll_max_socket)
		ll_max_socket = interface->ctp_socket;

#ifdef DIVERT_N_RAWIP
	FD_SET(interface->raw_socket, &llfd_set);
	if (interface->raw_socket > ll_max_socket)
		ll_max_socket = interface->raw_socket;
#endif /*  DIVERT_N_RAWIP */
	FD_SET(interface->udp_socket, &llfd_set);
	if (interface->udp_socket > ll_max_socket)
		ll_max_socket = interface->udp_socket;

	FD_SET(interface->sp_socket, &llfd_set);
	if (interface->sp_socket > ll_max_socket)
		ll_max_socket = interface->sp_socket;

	FD_SET(interface->np_socket, &llfd_set);
	if (interface->np_socket > ll_max_socket)
		ll_max_socket = interface->np_socket;

	/* mark socket as non-blocking */

	if ((fcntl(interface->tp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->ctp_socket, F_SETFL, O_NDELAY) > 0) ||
#ifdef DIVERT_N_RAWIP
		(fcntl(interface->raw_socket, F_SETFL, O_NDELAY) > 0) ||
#endif /*  DIVERT_N_RAWIP */
		(fcntl(interface->udp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->sp_socket, F_SETFL, O_NDELAY) > 0) ||
		(fcntl(interface->np_socket, F_SETFL, O_NDELAY) > 0))
		err_dump("fcntl problem");

#elif ENCAP_RAW

	if (fcntl(interface->raw_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(interface->raw_socket, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->raw_socket, &llfd_set);

	if (interface->raw_socket > ll_max_socket)
		ll_max_socket = interface->raw_socket;

	if (fcntl(interface->raw_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

#elif ENCAP_UDP

	if (fcntl(interface->udp_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(interface->udp_socket, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->udp_socket, &llfd_set);

	if (interface->udp_socket > ll_max_socket)
		ll_max_socket = interface->udp_socket;

	if (fcntl(interface->udp_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

#endif /* LL_RAWIP */

	/*
	#ifdef SCPS_RI_CONSOLE
	  if (fcntl (s_command, F_SETFL, O_NDELAY) > 0)
		err_dump ("fcntl problem");

	  if (fcntl (s_command, F_SETOWN, getpid ()) > 0)
		err_dump ("fcntl problem with F_SETOWN");

	  FD_SET (s_command, &llfd_set);

	  if (s_command > ll_max_socket)
		ll_max_socket = s_command;

	  if (fcntl (s_command, F_SETFL, O_NDELAY) > 0)
		err_dump ("fcntl problem");

	#endif
	*/

	/* set up for connect */
	memset((char *)&useless_addr, 0, sizeof(useless_addr));
	useless_addr.sin_family = AF_INET;
	useless_addr.sin_port = (short)0;
	useless_addr.sin_addr.s_addr = INADDR_ANY;

#ifdef LL_RAWIP
	/*
	 * set up Raw IP Header template - fill in an IP header
	 *  with everything that can be known in advance
	 */

	iov[0].iov_len = 0;
	msg.msg_iov = iov;
	msg.msg_iovlen = 2; /* only 2 elements in our scatter/gather */
#endif					/* LL_RAWIP */

#ifdef ENCAP_RAW
	/*
	 * set up Raw IP Header template - fill in an IP header
	 *  with everything that can be known in advance
	 */

	iov[0].iov_len = 0;
	msg.msg_iov = iov;
	msg.msg_iovlen = 2; /* only 2 elements in our scatter/gather */
#endif					/* ENCAP_RAW */

	/* Establish receive buffer size */
#ifdef LL_BUFFER
#ifdef LL_RAWIP
	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if ((setsockopt(interface->tp_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0) ||
		(setsockopt(interface->ctp_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0) ||
#ifdef DIVERT_N_RAWIP
		(setsockopt(interface->raw_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0) ||
#endif /*  DIVERT_N_RAWIP */
		(setsockopt(interface->udp_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0) ||
		(setsockopt(interface->sp_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0) ||
		(setsockopt(interface->np_socket, SOL_SOCKET, SO_RCVBUF,
					(char *)&rcvbuff, sizeof(rcvbuff)) < 0))
	{
#ifdef DEBUG
		fprintf(stderr, "Error setting receive buffer size to %d  :%d\n",
				rcvbuff, errno);
#endif /* DEBUG */
	}
	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if ((setsockopt(interface->tp_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0) ||
		(setsockopt(interface->ctp_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0) ||
#ifdef DIVERT_N_RAWIP
		(setsockopt(interface->raw_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0) ||
#endif /*  DIVERT_N_RAWIP */
		(setsockopt(interface->udp_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0) ||
		(setsockopt(interface->sp_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0) ||
		(setsockopt(interface->np_socket, SOL_SOCKET, SO_SNDBUF,
					(char *)&sndbuff, sizeof(sndbuff)) < 0))
		fprintf(stderr, "Error setting send buffer size to %d\n", sndbuff);
#elif ENCAP_RAW
	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if (setsockopt(interface->raw_socket, SOL_SOCKET, SO_RCVBUF,
				   (char *)&rcvbuff, sizeof(rcvbuff)) < 0)
	{
#ifdef DEBUG
		fprintf(stderr, "Error setting receive buffer size to %d  :%d\n",
				rcvbuff, errno);
#endif /* DEBUG */
	}
	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if (setsockopt(interface->raw_socket, SOL_SOCKET, SO_SNDBUF,
				   (char *)&sndbuff, sizeof(sndbuff)) < 0)
		fprintf(stderr, "Error setting send buffer size to %d  :%d\n",
				sndbuff, errno);
#elif ENCAP_UDP
	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if (setsockopt(interface->udp_socket, SOL_SOCKET, SO_RCVBUF,
				   (char *)&rcvbuff, sizeof(rcvbuff)) < 0)
	{
#ifdef DEBUG
		fprintf(stderr, "Error setting receive buffer size to %d  :%d\n",
				rcvbuff, errno);
#endif /* DEBUG */
	}
	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if (setsockopt(interface->udp_socket, SOL_SOCKET, SO_SNDBUF,
				   (char *)&sndbuff, sizeof(sndbuff)) < 0)
		fprintf(stderr, "Error setting send buffer size to %d  :%d\n",
				sndbuff, errno);
#endif /* LL_RAWIP */
#endif /* LL_BUFFER */

	if (!(scheduler.interface))
		scheduler.interface = (void *)interface;
	else
	{
		index = (struct _interface *)(scheduler.interface);
		while (index->next)
			index = index->next;

		index->next = interface;
		interface->next = (struct _interface *)(scheduler.interface);
	}

	/*
	 * We can only do this once we've got a global list of interfaces and
	 * this interface has been attached to it!
	 *
	 * if (!(scheduler.service_interface_now))
	 *   toggle_iostatus(1);
	 */

	return (interface);
}

struct _interface *create_interface_new(void)
{
	struct _interface *interface, *index;

	interface = (struct _interface *)my_malloc(sizeof(struct _interface));
	if (!interface)
	{
		printf("Gateway-->Function create_interface_new: my_malloc return NULL\n");
		fflush(stdout);
		return NULL;
	}
	memset(interface, 0, sizeof(struct _interface));
	initialize_interface(interface, 0);
	index = interface;
	sock_interface = interface;

	if (!(scheduler.interface))
		scheduler.interface = (void *)interface;
	else
	{
		index = (struct _interface *)(scheduler.interface);

		while (index->next)
			index = index->next;

		index->next = interface;
		interface->next = (struct _interface *)(scheduler.interface);
	}

	return (interface);
}

#ifdef TUN_INTERFACE
#ifdef LINUX
#include <linux/if_tun.h>
int tun_open(char *dev)
{
	struct ifreq ifr;
	int fd, err;
	printf("Trying to Open up tun\n ");
	if ((fd = open("/dev/net/tun", O_RDWR)) < 0)
	{
		return fd;
	}
	memset(&ifr, 0, sizeof(ifr));
	ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
	if ((err = ioctl(fd, TUNSETIFF, (void *)&ifr)) < 0)
	{
		close(fd);
		return err;
	}

	if (fcntl(fd, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(fd, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	if (dev)
	{
		strncpy(dev, ifr.ifr_name, IFNAMSIZ);
	}

	return fd;
}
#endif /* LINUX */

#if defined(__FreeBSD__) || defined(__NetBSD__)
#include <net/if_tun.h>
int tun_open(char *dev)
{
	char tunname[14];
	int i, fd = -1;

	if (*dev)
	{
		sprintf(tunname, "/dev/%s", dev);
		fd = open(tunname, O_RDWR);
	}
	else
	{
		for (i = 0; i < 255; i++)
		{
			sprintf(tunname, "/dev/tun%d", i);
			/* Open device */
			if ((fd = open(tunname, O_RDWR)) > 0)
			{
				sprintf(dev, "tun%d", i);
				break;
			}
		}
	}

	if (fd > -1)
	{
		i = 1;
		/* Enable extended modes */
		ioctl(fd, TUNSLMODE, &i);
		/*     ioctl(fd, TUNSIFHEAD, &i); */
	}

	return fd;
}
#endif /* __FreeBSD__ || __NetBSD__ */

int tun_close(int fd, char *dev)
{
	return close(fd);
}

/* Read/write frames from/to TUN device */
int tun_write(int fd, char *buf, int len)
{
	return write(fd, buf, len);
}

int tun_read(int fd, char *buf, int len)
{
	return read(fd, buf, len);
}

int ll_tun_send(struct _interface *interface,
				uint32_t remote_internet_addr,
				int protocol,
				int data_len,
				struct msghdr *my_msg,
				route *a_route)
{
	int sock = 0;
	struct sockaddr_in remote_addr;
	unsigned char linear_buffer[MAX_MTU];
	int length;
	int size = 0;
	int rval;
	int i;
	int rc;
	sock = interface->tun_c_fd;
	memset((char *)&remote_addr, 0, sizeof(remote_addr));
	remote_addr.sin_family = AF_INET;
	remote_addr.sin_port = htons(*scps_runtime_scps_udp_port_ref());
	remote_addr.sin_addr.s_addr = remote_internet_addr;
	my_msg->msg_iov[0].iov_len = 0;

#ifdef GATEWAY_DUAL_INTERFACE
	if (interface == sock_interface)
	{
		sock = interface->udp_socket;

		if (!(*scps_runtime_special_port_number_ref()))
		{
			*scps_runtime_special_port_number_ref() =
				*scps_runtime_scps_udp_port_ref();
		}

		remote_addr.sin_port =
			htons(*scps_runtime_special_port_number_ref());

		if (*scps_runtime_special_ip_addr_ref())
		{
			memcpy((void *)&remote_addr.sin_addr,
				   (void *)scps_runtime_special_ip_addr_ref(),
				   sizeof(*scps_runtime_special_ip_addr_ref()));
		}
		my_msg->msg_name = (caddr_t)&remote_addr;
		my_msg->msg_namelen = sizeof(remote_addr);
		rc = sendmsg(sock, my_msg, 0);
		return (rc);
	}
#endif /* GATEWAY_DUAL_INTERFACE */

	my_msg->msg_name = (caddr_t)&remote_addr;
	my_msg->msg_namelen = sizeof(remote_addr);

	// XXX Toss this and replace write with a writev().
	for (i = 0, length = 0, size = 0; i < my_msg->msg_iovlen; i++)
	{
		length = my_msg->msg_iov[i].iov_len;
		memcpy(&linear_buffer[size], my_msg->msg_iov[i].iov_base, length);
		size += length;
	}

#ifdef PKT
	for (i = 0; i < size; i++)
	{
		printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
		if ((i + 1) % 16 == 0)
			printf("\n");
	}
	printf("\n");
#endif /* PKT */

	rval = write(sock, linear_buffer, size);
	return rval;
}

#endif /* TUN_INTERFACE */

#ifdef ENCAP_DIVERT

void create_divert_interface(local_addr, port_number1)
	spanner_ip_addr local_addr;
int32_t port_number1;
{
	printf("############create_divert_interface###########\n");
	int optlen, rcvbuff, sndbuff;
	struct _interface *interface, *index;
	struct sockaddr_in local_sock_addr;
#ifdef __ISBSDISH__
	int hincl = 0;
#endif /* __ISBSHISH__ */
	int32_t port_number2;
	int32_t port_number3;

#ifdef SCPS_RI_CONSOLE
	int one = 1;
#endif /* SCPS_RI_CONSOLE */

	local_addr = 0;
	port_number1 = gw_ifs.c_divport;

	port_number2 = gw_ifs.aif_divport;
	port_number3 = gw_ifs.bif_divport;

	if (!(local_addr))
		get_local_internet_addr((char *)&local_addr);

	if (!(port_number1))
		port_number1 = DEF_C_PORT;

	if (!(port_number2))
		port_number2 = DEF_A_PORT;

	if (!(port_number3))
		port_number3 = DEF_B_PORT;

	interface = (struct _interface *)my_malloc(sizeof(struct _interface));
	if (!interface)
	{
		printf("Gateway-->Function create_divert_interface: my_malloc return NULL\n");
		fflush(stdout);
		return NULL;
	}
	memset(interface, 0, sizeof(struct _interface));
	initialize_interface(interface, local_addr);
	index = interface;
	divert_interface = interface;

#ifdef TUN_INTERFACE

	if ((interface->tun_a_fd = tun_open(&(gw_ifs.aif_tun_name))) < 0)
	{
	}
	FD_SET(interface->tun_a_fd, &llfd_set);
	if (interface->tun_a_fd > ll_max_socket)
	{
		ll_max_socket = interface->tun_a_fd;
	}
	interface->div_a_port = port_number2;

	if ((interface->tun_b_fd = tun_open(&(gw_ifs.bif_tun_name))) < 0)
	{
	}
	FD_SET(interface->tun_b_fd, &llfd_set);
	if (interface->tun_b_fd > ll_max_socket)
	{
		ll_max_socket = interface->tun_b_fd;
	}
	interface->div_b_port = port_number3;

	if ((interface->tun_c_fd = tun_open(&(gw_ifs.c_tun_name))) < 0)
	{
	}
	FD_SET(interface->tun_c_fd, &llfd_set);
	if (interface->tun_c_fd > ll_max_socket)
	{
		ll_max_socket = interface->tun_c_fd;
	}
	interface->div_port = port_number1;

#ifdef SCPS_RI_CONSOLE
	if ((s_command = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
	{
		perror("Creating SCPS RI console socket");
		exit(0);
	}

	if (setsockopt(s_command, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof(int)) < 0)
	{
		err_dump("Trying to set reuseaddr ");
	}

	memset((char *)&sin_command, 0, sizeof(sin_command));
	sin_command.sin_family = AF_INET;
	sin_command.sin_port = htons(GW_ROUTE_SERVER_PORT);
#ifndef LINUX
	sin_command.sin_len = sizeof(sin_command);
#endif /* LINUX */
	sin_command.sin_addr.s_addr = htonl(INADDR_ANY);

	if (bind(s_command, (struct sockaddr *)&sin_command, sizeof(sin_command)) < 0)
	{
		perror("Binding SCPS RI console socket");
		exit(0);
	}

	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(s_command, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(s_command, &llfd_set);

	if (s_command > ll_max_socket)
		ll_max_socket = s_command;

	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

#endif /* SCPS_RI_CONSOLE */

#else /* TUN_INTERFACE */

#ifdef TAP_INTERFACE

	if ((interface->tap_a_fd = tap_open(((char *)&(gw_ifs.aif_tap_name)))) < 0)
	{
		printf("%s open failed\n", gw_ifs.aif_tap_name);
	}
	interface->tap_a_fd = 0;
	printf("interface->tap_a_fd: %d\n", interface->tap_a_fd);
	FD_SET(interface->tap_a_fd, &llfd_set);
	if (interface->tap_a_fd > ll_max_socket)
	{
		ll_max_socket = interface->tap_a_fd;
	}
	interface->div_a_port = port_number2;

	if ((interface->tap_b_fd = tap_open(((char *)&(gw_ifs.bif_tap_name)))) < 0)
	{
		printf("%s open failed\n", gw_ifs.bif_tap_name);
	}
	interface->tap_b_fd = 1;
	printf("interface->tap_b_fd: %d\n", interface->tap_b_fd);
	FD_SET(interface->tap_b_fd, &llfd_set);
	if (interface->tap_b_fd > ll_max_socket)
	{
		ll_max_socket = interface->tap_b_fd;
	}
	interface->div_b_port = port_number3;

#ifdef SCPS_RI_CONSOLE
	if ((s_command = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
	{
		perror("Creating SCPS RI console socket");
		exit(0);
	}

	memset((char *)&sin_command, 0, sizeof(sin_command));
	sin_command.sin_family = AF_INET;
	sin_command.sin_port = htons(GW_ROUTE_SERVER_PORT);
#ifndef LINUX
	sin_command.sin_len = sizeof(sin_command);
#endif /* LINUX */
	sin_command.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(s_command, (struct sockaddr *)&sin_command, sizeof(sin_command)) < 0)
	{
		perror("Binding SCPS RI console socket");
		exit(0);
	}

	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(s_command, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(s_command, &llfd_set);

	if (s_command > ll_max_socket)
		ll_max_socket = s_command;

	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

#endif /* SCPS_RI_CONSOLE */
#else  /* TAP_INTERFACE */

	/* Create all three Divert Sockets */

	if ((interface->div_socket = socket(AF_INET, SOCK_RAW, IPPROTO_DIVERT)) < 0)
	{
		syslog(LOG_ERR, "setup_lower:  can't create Divert socket 1\n Are you sure that you have permissions to run over RAW_IP sockets?\n");
		return;
	}
	interface->div_port = port_number1;

	if ((interface->div_a_socket = socket(AF_INET, SOCK_RAW, IPPROTO_DIVERT)) < 0)
	{
		syslog(LOG_ERR, "setup_lower:  can't create Divert socket a\n Are you sure that you have permissions to run over RAW_IP sockets?\n");
		return;
	}
	interface->div_a_port = port_number2;

	if ((interface->div_b_socket = socket(AF_INET, SOCK_RAW, IPPROTO_DIVERT)) < 0)
	{
		syslog(LOG_ERR, "setup_lower:  can't create Divert socket b\n Are you sure that you have permissions to run over RAW_IP sockets?\n");
		return;
	}
	interface->div_b_port = port_number3;

#ifdef SCPS_RI_CONSOLE
	if ((s_command = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
	{
		perror("Creating SCPS RI console socket");
		exit(0);
	}
#endif /* SCPS_RI_CONSOLE */

#ifdef __ISBSDISH__
	setsockopt(interface->div_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));

	setsockopt(interface->div_a_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));

	setsockopt(interface->div_b_socket, IPPROTO_IP, IP_HDRINCL,
			   (const void *)&hincl, sizeof(hincl));
#endif /* __ISBSDISH__ */

	/* Bind to all three sockets */
	memset((char *)&local_sock_addr, 0, sizeof(local_sock_addr));
#ifndef LINUX
	local_sock_addr.sin_len = sizeof(local_sock_addr);
#endif /* LINUX */
	local_sock_addr.sin_family = AF_INET;
	local_sock_addr.sin_port = htons(port_number1);
	local_sock_addr.sin_addr.s_addr = htonl(INADDR_ANY);

	if (bind(interface->div_socket, (struct sockaddr *)&local_sock_addr, sizeof(local_sock_addr)) < 0)
	{
		err_dump("setup_lower:  couldn't bind to local address");
	}
	interface->div_port = port_number1;

	memset((char *)&local_sock_addr, 0, sizeof(local_sock_addr));
#ifndef LINUX
	local_sock_addr.sin_len = sizeof(local_sock_addr);
#endif /* LINUX */
	local_sock_addr.sin_family = AF_INET;
	local_sock_addr.sin_port = htons(port_number2);
	local_sock_addr.sin_addr.s_addr = htonl(INADDR_ANY);

	if (bind(interface->div_a_socket, (struct sockaddr *)&local_sock_addr, sizeof(local_sock_addr)) < 0)
	{
		err_dump("setup_lower:  couldn't bind to local address");
	}

	memset((char *)&local_sock_addr, 0, sizeof(local_sock_addr));
#ifndef LINUX
	local_sock_addr.sin_len = sizeof(local_sock_addr);
#endif /* LINUX */
	local_sock_addr.sin_family = AF_INET;
	local_sock_addr.sin_port = htons(port_number3);
	local_sock_addr.sin_addr.s_addr = htonl(INADDR_ANY);

	if (bind(interface->div_b_socket, (struct sockaddr *)&local_sock_addr, sizeof(local_sock_addr)) < 0)
	{
		err_dump("setup_lower:  couldn't bind to local address");
	}
	interface->div_b_port = port_number3;

#ifdef SCPS_RI_CONSOLE
	memset((char *)&sin_command, 0, sizeof(sin_command));
	sin_command.sin_family = AF_INET;
	sin_command.sin_port = htons(GW_ROUTE_SERVER_PORT);
#ifndef LINUX
	sin_command.sin_len = sizeof(sin_command);
#endif /* LINUX */
	sin_command.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(s_command, (struct sockaddr *)&sin_command, sizeof(sin_command)) < 0)
	{
		perror("Binding SCPS RI console socket");
		exit(0);
	}
#endif /* SCPS_RI_CONSOLE */

	/* Do some File controls */
	if (fcntl(interface->div_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(interface->div_socket, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->div_socket, &llfd_set);
	if (interface->div_socket > ll_max_socket)
		ll_max_socket = interface->div_socket;

	if (fcntl(interface->div_a_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(interface->div_a_socket, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->div_a_socket, &llfd_set);
	if (interface->div_a_socket > ll_max_socket)
		ll_max_socket = interface->div_a_socket;

	if (fcntl(interface->div_b_socket, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(interface->div_b_socket, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(interface->div_b_socket, &llfd_set);
	if (interface->div_b_socket > ll_max_socket)
		ll_max_socket = interface->div_b_socket;

#ifdef SCPS_RI_CONSOLE
	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");

	if (fcntl(s_command, F_SETOWN, getpid()) > 0)
		err_dump("fcntl problem with F_SETOWN");

	FD_SET(s_command, &llfd_set);

	if (s_command > ll_max_socket)
		ll_max_socket = s_command;

	if (fcntl(s_command, F_SETFL, O_NDELAY) > 0)
		err_dump("fcntl problem");
#endif /* SCPS_RI_CONSOLE */

	/* Do some set sock options */
	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if (setsockopt(interface->div_socket, SOL_SOCKET, SO_RCVBUF, (char *)&rcvbuff, sizeof(rcvbuff)) < 0)
		fprintf(stderr, "Error a setting receive buffer size to %d  :%d\n", rcvbuff, errno);

	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if (setsockopt(interface->div_socket, SOL_SOCKET, SO_SNDBUF, (char *)&sndbuff, sizeof(sndbuff)) < 0)
		fprintf(stderr, "Error a setting send buffer size to %d\n", sndbuff);

	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if (setsockopt(interface->div_a_socket, SOL_SOCKET, SO_RCVBUF, (char *)&rcvbuff, sizeof(rcvbuff)) < 0)
		fprintf(stderr, "Error b setting receive buffer size to %d  :%d\n", rcvbuff, errno);

	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if (setsockopt(interface->div_a_socket, SOL_SOCKET, SO_SNDBUF, (char *)&sndbuff, sizeof(sndbuff)) < 0)
		fprintf(stderr, "Error b setting send buffer size to %d\n", sndbuff);

	rcvbuff = LL_BUFFER;
	optlen = sizeof(rcvbuff);
	if (setsockopt(interface->div_b_socket, SOL_SOCKET, SO_RCVBUF, (char *)&rcvbuff, sizeof(rcvbuff)) < 0)
		fprintf(stderr, "Error c setting receive buffer size to %d  :%d\n", rcvbuff, errno);

	sndbuff = LL_BUFFER;
	optlen = sizeof(sndbuff);
	if (setsockopt(interface->div_b_socket, SOL_SOCKET, SO_SNDBUF, (char *)&sndbuff, sizeof(sndbuff)) < 0)
		fprintf(stderr, "Error c setting send buffer size to %d\n", sndbuff);

#endif /* TAP_INTERFACE */

#endif /* TUN_INTERFACE */

	if (!(scheduler.interface))
		scheduler.interface = (void *)interface;
	else
	{
		index = (struct _interface *)(scheduler.interface);
		while (index->next)
			index = index->next;

		index->next = interface;
		interface->next = (struct _interface *)(scheduler.interface);
	}

	divert_socket = interface->div_socket;

	printf("############end of divert interface###########\n");
	return;
}
#endif /* ENCAP_DIVERT */

int ll_iovsend(struct _interface *interface, struct addrs addr,
			   int protocol, int data_len, struct msghdr *my_msg,
			   route *a_route, scps_np_rqts *rqts)
{
	int cc = 0;
	int sock = 0;
	struct sockaddr_in remote_addr;
#ifdef ENCAP_DIVERT
	int sin_len = 0;
#endif /* ENCAP_DIVERT */
	uint32_t remote_internet_addr;

#ifdef IPV6
	struct ipv6_addr remote_internet_addr_v6;
#endif /* IPV6 */

	if (addr.nl_protocol == NL_PROTOCOL_IPV4)
	{
		remote_internet_addr = addr.nl_head.ipv4_addr;
	}

#ifdef IPV6
	if (addr.nl_protocol == NL_PROTOCOL_IPV6)
	{
		memcpy(remote_internet_addr_v6.addr, addr.nl_head.ipv6_addr.addr, sizeof(struct ipv6_addr));
	}
#endif /* IPV6 */

#ifdef LOGGER
	struct pcap_pkthdr pcaph; /* per-packet pcap header */
#endif						  /* LOGGER */

#ifdef TUN_INTERFACE
	cc = ll_tun_send(interface, remote_internet_addr, protocol, data_len, my_msg, a_route);
	return (cc);
#endif /* TUN_INTERFACE */

#ifdef TAP_INTERFACE
	cc = ll_tap_send(interface, remote_internet_addr, protocol, data_len, my_msg, a_route, rqts);
	return (cc);
#endif /* TAP_INTERFACE */

#ifdef ENCAP_DIVERT
	sock = interface->div_socket;
#else /* ENCAP_DIVERT */
#ifdef LL_RAWIP
	switch (protocol)
	{
	case SCPSCTP:
		sock = interface->ctp_socket;
		break;
	case SCPSTP:
		sock = interface->tp_socket;
		break;
	case SCPSUDP:
		sock = interface->udp_socket;
		break;
	case SP:
		sock = interface->sp_socket;
		break;
	case SCPSNP:
		sock = interface->np_socket;
	}
#elif ENCAP_RAW
	sock = interface->raw_socket;
#elif ENCAP_UDP
	sock = interface->udp_socket;
#endif /* LL_RAWIP */

#endif /* ENCAP_DIVERT */

	/* set up for connect */

	memset((char *)&remote_addr, 0, sizeof(remote_addr));
	remote_addr.sin_family = AF_INET;
#ifdef LL_RAWIP
	remote_addr.sin_port = (short)0;
#elif ENCAP_RAW
	remote_addr.sin_port = (short)0;
#elif LL_LOOPBACK
	if (*scps_runtime_trans_loopback_ref())
		remote_addr.sin_port = htons(*scps_runtime_scps_udp_port_ref());
	else
		remote_addr.sin_port = htons(*scps_runtime_scps_udp_port1_ref());
#elif ENCAP_UDP
	remote_addr.sin_port = htons(*scps_runtime_scps_udp_port_ref());
#endif /* LL_RAWIP */

	if (spanner_address)
	{
		memcpy((char *)&remote_addr.sin_addr, (char *)&spanner_address,
			   sizeof(spanner_address));
	}
	else
	{
		memcpy((void *)&remote_addr.sin_addr,
			   (void *)&remote_internet_addr,
			   sizeof(remote_internet_addr));
	}

#ifdef GATEWAY_DUAL_INTERFACE
	if (interface == sock_interface)
	{
		sock = interface->udp_socket;

		if (!(*scps_runtime_special_port_number_ref()))
		{
			*scps_runtime_special_port_number_ref() =
				*scps_runtime_scps_udp_port_ref();
		}

		remote_addr.sin_port =
			htons(*scps_runtime_special_port_number_ref());

		if (*scps_runtime_special_ip_addr_ref())
		{
			memcpy((void *)&remote_addr.sin_addr,
				   (void *)scps_runtime_special_ip_addr_ref(),
				   sizeof(*scps_runtime_special_ip_addr_ref()));
		}
		my_msg->msg_name = (caddr_t)&remote_addr;
		my_msg->msg_namelen = sizeof(remote_addr);
	}
#endif /* GATEWAY_DUAL_INTERFACE */

#ifdef DIVERT_N_RAWIP
	sock = sock_interface->tp_socket;
#endif /* DIVERT_N_RAWIP */

#ifndef LL_RAWIP
	my_msg->msg_iov[0].iov_len = 0;
#endif /* LL_RAWIP */

	my_msg->msg_name = (caddr_t)&remote_addr;
	my_msg->msg_namelen = sizeof(remote_addr);

	/* Copy the other msg's header for now ... */
#ifdef ENCAP_RAW
#ifdef IRIX
	header[4] = htonl((spanner_address ? spanner_address : remote_internet_addr));
	iov[0].iov_len = 20;
	header[0] &= ntohl(0xffff0000);							  /* out with the bad length */
	header[0] |= htonl((uint32_t)(0xffff & (data_len + 20))); /* in with the good */
	my_msg->msg_iov[0].iov_base = iov[0].iov_base;
	my_msg->msg_iov[0].iov_len = iov[0].iov_len;
#endif /* IRIX */
#ifdef SUNOS
	header[4] = htonl((spanner_address ? spanner_address : remote_internet_addr));
	iov[0].iov_len = 20;
	header[0] &= ntohl(0xffff0000);							  /* out with the bad length */
	header[0] |= htonl((uint32_t)(0xffff & (data_len + 20))); /* in with the good */
	my_msg->msg_iov[0].iov_base = iov[0].iov_base;
	my_msg->msg_iov[0].iov_len = iov[0].iov_len;
#endif /* SUNOS */
#endif /* ENCAP_RAW */

#ifdef MPF
	if (a_route->mpf == 1)
	{

		unsigned char linear_buffer[MAX_LL_DATA];
		uint32_t mpf_header[5];
		struct sockaddr_in divert_sin;
		int length;
		int size = 0;
		int i;
		int j;

		for (j = 0; j < a_route->mpf_src_cnt; j++)
		{

			size = 0;

			mpf_header[0] = 0x45000000;								 /* version 4, hdr len 5, TOS 0 */
			mpf_header[0] &= (0xffff0000);							 /* out with the bad length */
			mpf_header[0] |= ((uint32_t)(0xffff & (data_len + 20))); /* in with the good */
			mpf_header[0] = htonl(mpf_header[0]);
			mpf_header[1] = 0; /* ID = 0, last frag, offset = 0 */
			mpf_header[1] = htonl(mpf_header[1]);
			mpf_header[2] = 0x20040000; /* TTL = 32, proto = ipip, cksum = 0 */
			mpf_header[2] = htonl(mpf_header[2]);
			mpf_header[3] = a_route->mpf_src[j]; /* source IP address */
			mpf_header[3] = htonl(mpf_header[3]);
			mpf_header[4] = a_route->mpf_dst[j]; /* dest IP address */
			mpf_header[4] = htonl(mpf_header[4]);

			if (interface == divert_interface)
			{
				memset((void *)&divert_sin, 0, sizeof(divert_sin));
#ifndef LINUX
				divert_sin.sin_len = sizeof(struct sockaddr_in);
#endif /* LINUX */
				divert_sin.sin_family = AF_INET;
				divert_sin.sin_addr.s_addr = htonl(INADDR_ANY);
				divert_sin.sin_port = htons(divert_insert_rule);

				memcpy(&linear_buffer, &mpf_header, 20);

				for (i = 0; i < my_msg->msg_iovlen; i++)
				{
					length = my_msg->msg_iov[i].iov_len;
					memcpy(&linear_buffer[size + 20], my_msg->msg_iov[i].iov_base,
						   length);
					size += length;
				}
				size += 20;

#ifdef ENCAP_DIVERT_DEBUG
				for (i = 0; i < size; i++)
				{
					printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
					if ((i + 1) % 16 == 0)
						printf("\n");
				}
				printf("\n");
#endif /* ENCAP_DIVERT_DEBUG */

				sin_len = sizeof(struct sockaddr_in);
				memset((void *)&divert_sin, 0, sin_len);
				divert_sin.sin_addr.s_addr = 0;

#ifdef DIVERT_N_RAWIP
				errno = 0;
				divert_sin.sin_addr.s_addr = htonl(remote_internet_addr);
				divert_sin.sin_port = htons(0);
				cc = sendto(sock, &linear_buffer, size, MSG_DONTROUTE,
							(struct sockaddr *)&divert_sin, sin_len);
#else  /* DIVERT_N_RAWIP */
				if (a_route->DIV_ADDR)
				{
					strcpy(divert_sin.sin_zero, a_route->IFNAME);
				}

				divert_sin.sin_port = htons(divert_insert_rule);

				cc = sendto(sock, &linear_buffer, size, 0, (struct sockaddr *)&divert_sin, sin_len);
#endif /* DIVERT_N_RAWIP */
			}
			else
			{
				cc = sendmsg(sock, my_msg, 0);
			}
		}
	}
	else
	{

#ifdef ENCAP_DIVERT
		{
			unsigned char linear_buffer[MAX_LL_DATA];
			struct sockaddr_in divert_sin;
			int length;
			int size = 0;
			int i;

			if (interface == divert_interface)
			{
				memset((void *)&divert_sin, 0, sizeof(divert_sin));
#ifndef LINUX
				divert_sin.sin_len = sizeof(struct sockaddr_in);
#endif /* LINUX */
				divert_sin.sin_family = AF_INET;
				divert_sin.sin_addr.s_addr = htonl(INADDR_ANY);
				divert_sin.sin_port = htons(divert_insert_rule);

				for (i = 0; i < my_msg->msg_iovlen; i++)
				{
					length = my_msg->msg_iov[i].iov_len;
					memcpy(&linear_buffer[size], my_msg->msg_iov[i].iov_base, length);
					size += length;
				}

#ifdef ENCAP_DIVERT_DEBUG
				for (i = 0; i < size; i++)
				{
					printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
					if ((i + 1) % 16 == 0)
						printf("\n");
				}
				printf("\n");
#endif /* ENCAP_DIVERT_DEBUG */

				sin_len = sizeof(struct sockaddr_in);
				memset((void *)&divert_sin, 0, sin_len);
				divert_sin.sin_addr.s_addr = 0;

#ifdef DIVERT_N_RAWIP
				errno = 0;
				divert_sin.sin_addr.s_addr = htonl(remote_internet_addr);
				divert_sin.sin_port = htons(0);
				cc = sendto(sock, &linear_buffer, size, MSG_DONTROUTE, (struct sockaddr *)&divert_sin, sin_len);
#else  /* DIVERT_N_RAWIP */
				if (a_route->DIV_ADDR)
				{
					strcpy(divert_sin.sin_zero, a_route->IFNAME);
				}

				divert_sin.sin_port = htons(divert_insert_rule);

				cc = sendto(sock, &linear_buffer, size, 0, (struct sockaddr *)&divert_sin, sin_len);
#endif /* DIVERT_N_RAWIP */
			}
			else
			{
				unsigned char linear_buffer[MAX_LL_DATA];
				int length;
				int size = 0;
				int i;
				for (i = 0; i < my_msg->msg_iovlen; i++)
				{
					length = my_msg->msg_iov[i].iov_len;
					memcpy(&linear_buffer[size], my_msg->msg_iov[i].iov_base, length);
					size += length;
				}
#ifdef PKT_DEBUG
				for (i = 0; i < size; i++)
				{
					printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
					if ((i + 1) % 16 == 0)
						printf("\n");
				}
				printf("\n");
#endif /* PKT_DEBUG */
				cc = sendmsg(sock, my_msg, 0);
			}
		}

#else  /* ENCAP_DIVERT */
		cc = sendmsg(sock, my_msg, 0);
#endif /* ENCAP_DIVERT */
	}
#else /* MPF */

#ifdef ENCAP_DIVERT
	{
		unsigned char linear_buffer[MAX_LL_DATA];
		struct sockaddr_in divert_sin;
		int length;
		int size = 0;
		int i;

		if (interface == divert_interface)
		{
			memset((void *)&divert_sin, 0, sizeof(divert_sin));
#ifndef LINUX
			divert_sin.sin_len = sizeof(struct sockaddr_in);
#endif /* LINUX */
			divert_sin.sin_family = AF_INET;
			divert_sin.sin_addr.s_addr = htonl(INADDR_ANY);
			divert_sin.sin_port = htons(divert_insert_rule);

			for (i = 0; i < my_msg->msg_iovlen; i++)
			{
				length = my_msg->msg_iov[i].iov_len;
				memcpy(&linear_buffer[size], my_msg->msg_iov[i].iov_base, length);
				size += length;
			}

#ifdef ENCAP_DIVERT_DEBUG
			for (i = 0; i < size; i++)
			{
				printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
				if ((i + 1) % 16 == 0)
					printf("\n");
			}
			printf("\n");
#endif /* ENCAP_DIVERT_DEBUG */

			sin_len = sizeof(struct sockaddr_in);
			memset((void *)&divert_sin, 0, sin_len);
			divert_sin.sin_addr.s_addr = 0;

#ifdef DIVERT_N_RAWIP
			errno = 0;
			divert_sin.sin_addr.s_addr = htonl(remote_internet_addr);
			divert_sin.sin_port = htons(0);
			cc = sendto(sock, &linear_buffer, size, MSG_DONTROUTE, (struct sockaddr *)&divert_sin, sin_len);
#else /* DIVERT_N_RAWIP */
			if (a_route->DIV_ADDR)
			{
				strcpy(divert_sin.sin_zero, a_route->IFNAME);
			}
			divert_sin.sin_port = divert_insert_rule;

			cc = sendto(sock, &linear_buffer, size, 0, (struct sockaddr *)&divert_sin, sin_len);

#endif /* DIVERT_N_RAWIP */
		}
		else
		{
			cc = sendmsg(sock, my_msg, 0);
		}

#ifdef GATEWAY
		{
			struct stat sb;
			if (gw_ifs.c_pkt_io_filename[0] != '\0')
			{
				if ((stat(gw_ifs.c_pkt_io_filename, &sb)) < 0)
				{
				}
				else
				{
					syslog(LOG_ERR, "Gateway: Writing data to OS %d\n", cc);
				}
			}
		}
#endif /* GATEWAY */
	}

#else /* ENCAP_DIVERT */
	{
		unsigned char linear_buffer[MAX_LL_DATA];
		int length;
		int size = 0;
		int i;
		for (i = 0; i < my_msg->msg_iovlen; i++)
		{
			length = my_msg->msg_iov[i].iov_len;
			memcpy(&linear_buffer[size], my_msg->msg_iov[i].iov_base, length);
			size += length;
		}
#ifdef PKT_DEBUG
		for (i = 0; i < size; i++)
		{
			printf("%2x ", (unsigned char)(0x0ff & (linear_buffer[i])));
			if ((i + 1) % 16 == 0)
				printf("\n");
		}
		printf("\n");
#endif /* PKT_DEBUG */
	}
	cc = sendmsg(sock, my_msg, 0);
#endif /* ENCAP_DIVERT */
#endif /* MPF */

#ifdef LOGGER
	gettimeofday(&(pcaph.ts), NULL);
	pcaph.len = cc;
	pcaph.caplen = cc;
	pcap_dump((u_char *)lf, &pcaph, (u_char *)data); /* log it */
	fflush(lf);
#endif /* LOGGER */

	return (cc);
}

/*
 *  ll_nbreceive performs a non-blocking receive
 */
int ll_nbreceive(struct _interface *interface,
				 struct _ll_queue_element **buffer,
				 int max_len,
				 int *offset)
{
	volatile int cc;

#ifdef LOGGER
	struct pcap_pkthdr pcaph; /* per-packet pcap header */
#endif						  /* LOGGER */

	if ((interface->requeue_ring != NULL) &&
		(rte_ring_dequeue(interface->requeue_ring, (void **)buffer) == 0))
	{
		cc = (*buffer)->size;
		*offset = (*buffer)->offset;
		__sync_fetch_and_sub(&scheduler.interface_data, 1);
		return (cc);
	}

	if (interface->incoming_ring != NULL)
	{
		if (rte_ring_dequeue(interface->incoming_ring, (void **)buffer) == 0)
		{
			cc = (*buffer)->size;
			*offset = (*buffer)->offset;
			__sync_fetch_and_sub(&scheduler.interface_data, 1);
			return (cc);
		}

		return 0;
	}

	if (ll_lockless_runtime_enabled())
		return 0;

	pthread_mutex_lock(&interface->queue_lock);
	if (interface->incoming.head)
	{
		cc = interface->incoming.head->size;
		*buffer = interface->incoming.head;
		*offset = interface->incoming.head->offset;

		if (interface->incoming.head == interface->incoming.tail)
			interface->incoming.head = interface->incoming.tail = NULL;
		else
			interface->incoming.head = interface->incoming.head->next;

		interface->incoming.size--;
		__sync_fetch_and_sub(&scheduler.interface_data, 1);
		pthread_mutex_unlock(&interface->queue_lock);
		return (cc);
	}
	pthread_mutex_unlock(&interface->queue_lock);

	return 0;
}

struct _ll_queue_element *alloc_llbuff(struct _interface *interface)
{
	struct _ll_queue_element *buffer = NULL;

	if ((interface->available_ring != NULL) &&
		(rte_ring_dequeue(interface->available_ring, (void **)&buffer) == 0))
	{
		buffer->next = NULL;
		return (buffer);
	}

	if (interface->available_ring != NULL)
	{
		buffer = (struct _ll_queue_element *)my_malloc(sizeof(*buffer));
		if (buffer != NULL)
		{
			memset(buffer, 0, sizeof(*buffer));
		}
		return (buffer);
	}

	if (ll_lockless_runtime_enabled())
	{
		buffer = (struct _ll_queue_element *)my_malloc(sizeof(*buffer));
		if (buffer != NULL)
		{
			memset(buffer, 0, sizeof(*buffer));
		}
		return (buffer);
	}

	pthread_mutex_lock(&interface->queue_lock);
	if (interface->available.head)
	{
		buffer = interface->available.head;
		interface->available.head = interface->available.head->next;
		if (interface->available.head == NULL)
			interface->available.tail = NULL;
		interface->available.size--;
		buffer->next = NULL;
	}
	pthread_mutex_unlock(&interface->queue_lock);

	return (buffer);
}

void free_ll_queue_element(struct _interface *interface, struct _ll_queue_element *buffer)
{
	if ((interface == NULL) || (buffer == NULL))
		return;

	buffer->next = NULL;
	if ((interface->available_ring != NULL) &&
		(rte_ring_enqueue(interface->available_ring, buffer) == 0))
	{
		return;
	}

	if (interface->available_ring != NULL)
	{
		my_free(buffer);
		return;
	}

	if (ll_lockless_runtime_enabled())
	{
		my_free(buffer);
		return;
	}

	pthread_mutex_lock(&interface->queue_lock);
	if (interface->available.tail)
	{
		interface->available.tail->next = buffer;
		interface->available.tail = interface->available.tail->next;
	}
	else
		interface->available.head = interface->available.tail = buffer;

	interface->available.tail->next = NULL;
	interface->available.size++;
	pthread_mutex_unlock(&interface->queue_lock);
}

int ll_interface_has_available(struct _interface *interface)
{
	int has_available = 0;

	if (interface == NULL)
		return 0;

	if (interface->available_ring != NULL)
	{
		return 1;
	}

	if (ll_lockless_runtime_enabled())
	{
		return 1;
	}

	pthread_mutex_lock(&interface->queue_lock);
	has_available = (interface->available.head != NULL);
	pthread_mutex_unlock(&interface->queue_lock);

	return has_available;
}

int ll_interface_has_incoming(struct _interface *interface)
{
	int has_incoming = 0;

	if (interface == NULL)
		return 0;

	if (interface->requeue_ring != NULL)
	{
		if (!rte_ring_empty(interface->requeue_ring))
			return 1;
	}

	if (interface->incoming_ring != NULL)
		return !rte_ring_empty(interface->incoming_ring);

	if (ll_lockless_runtime_enabled())
		return 0;

	pthread_mutex_lock(&interface->queue_lock);
	has_incoming = (interface->incoming.head != NULL);
	pthread_mutex_unlock(&interface->queue_lock);

	return has_incoming;
}

void ll_requeue_incoming_head(struct _interface *interface,
							  struct _ll_queue_element *buffer)
{
	if ((interface == NULL) || (buffer == NULL))
		return;

	buffer->next = NULL;
	if ((interface->requeue_ring != NULL) &&
		(rte_ring_enqueue(interface->requeue_ring, buffer) == 0))
	{
		__sync_fetch_and_add(&scheduler.interface_data, 1);
		return;
	}

	if ((interface->incoming_ring != NULL) &&
		(rte_ring_enqueue(interface->incoming_ring, buffer) == 0))
	{
		__sync_fetch_and_add(&scheduler.interface_data, 1);
		return;
	}

	if (interface->incoming_ring != NULL)
	{
		free_ll_queue_element(interface, buffer);
		return;
	}

	if (ll_lockless_runtime_enabled())
	{
		free_ll_queue_element(interface, buffer);
		return;
	}

	pthread_mutex_lock(&interface->queue_lock);

	buffer->next = NULL;
	if (interface->incoming.head == NULL)
	{
		interface->incoming.head = buffer;
		interface->incoming.tail = buffer;
	}
	else
	{
		buffer->next = interface->incoming.head;
		interface->incoming.head = buffer;
	}

	interface->incoming.size++;
	__sync_fetch_and_add(&scheduler.interface_data, 1);

	pthread_mutex_unlock(&interface->queue_lock);
}

int ll_enqueue_incoming_tail(struct _interface *interface,
							 struct _ll_queue_element *buffer)
{
	if ((interface == NULL) || (buffer == NULL))
		return 0;

	buffer->next = NULL;
	if ((interface->incoming_ring != NULL) &&
		(rte_ring_enqueue(interface->incoming_ring, buffer) == 0))
	{
		__sync_fetch_and_add(&scheduler.interface_data, 1);
		return 1;
	}

	if (interface->incoming_ring != NULL)
	{
		return 0;
	}

	if (ll_lockless_runtime_enabled())
	{
		free_ll_queue_element(interface, buffer);
		return 0;
	}

	pthread_mutex_lock(&interface->queue_lock);
	if (interface->incoming.tail)
	{
		interface->incoming.tail->next = buffer;
		interface->incoming.tail = buffer;
	}
	else
	{
		interface->incoming.head = buffer;
		interface->incoming.tail = buffer;
	}

	interface->incoming.size++;
	__sync_fetch_and_add(&scheduler.interface_data, 1);

	pthread_mutex_unlock(&interface->queue_lock);

	return 1;
}

void initialize_interface(struct _interface *interface, uint32_t local_addr)
{
	int num_elements;
	struct _ll_queue_element *new_element;
	char incoming_ring_name[64];
	char requeue_ring_name[64];
	char available_ring_name[64];
	uint32_t ring_id;

	memset(&lltimeout, 0, sizeof(struct timeval));

	interface->incoming.head = interface->incoming.tail = NULL;
	interface->outgoing.head = interface->outgoing.tail = NULL;
	interface->available.head = interface->available.tail = NULL;
	interface->requeue_ring = NULL;
	interface->incoming_ring = NULL;
	interface->available_ring = NULL;

	interface->tp_socket = interface->ctp_socket = interface->udp_socket = 0;
	interface->raw_socket = interface->sp_socket = interface->div_socket = 0;
	interface->div_a_socket = interface->div_b_socket = 0;
	interface->incoming.size = interface->outgoing.size = interface->available.size = 0;

	interface->next = NULL;
	interface->is_free = 1;
	interface->service_now = 0;
	interface->address = local_addr;
	interface->MTU = MAX_MTU; /* A magic number (sorry), that assumes Ethernet */
	pthread_mutex_init(&interface->queue_lock, NULL);
	ring_id = __sync_fetch_and_add(&ll_ring_name_id, 1);
	snprintf(requeue_ring_name, sizeof(requeue_ring_name), "scps_rq_%u", ring_id);
	snprintf(incoming_ring_name, sizeof(incoming_ring_name), "scps_in_%u", ring_id);
	snprintf(available_ring_name, sizeof(available_ring_name), "scps_av_%u", ring_id);
	interface->requeue_ring = rte_ring_create(requeue_ring_name,
											  LL_RING_CAPACITY, rte_socket_id(), 0);
	interface->incoming_ring = rte_ring_create(incoming_ring_name,
											   LL_RING_CAPACITY, rte_socket_id(), 0);
	interface->available_ring = rte_ring_create(available_ring_name,
												LL_RING_CAPACITY, rte_socket_id(), 0);

	if (ll_lockless_runtime_enabled() &&
		((interface->requeue_ring == NULL) ||
		 (interface->incoming_ring == NULL) ||
		 (interface->available_ring == NULL)))
	{
		if (interface->requeue_ring != NULL)
		{
			rte_ring_free(interface->requeue_ring);
			interface->requeue_ring = NULL;
		}
		if (interface->incoming_ring != NULL)
		{
			rte_ring_free(interface->incoming_ring);
			interface->incoming_ring = NULL;
		}
		if (interface->available_ring != NULL)
		{
			rte_ring_free(interface->available_ring);
			interface->available_ring = NULL;
		}
		return;
	}

	for (num_elements = 0; num_elements < MAX_LL_QUEUE_ELEMENTS; num_elements++)
	{
		if ((new_element = (struct _ll_queue_element *)my_malloc(sizeof(struct _ll_queue_element))))
		{
			memset(new_element, 0, sizeof(struct _ll_queue_element));
			if ((interface->available_ring != NULL) &&
				(rte_ring_enqueue(interface->available_ring, new_element) == 0))
			{
				continue;
			}
			new_element->next = interface->available.head;
			interface->available.head = new_element;
			interface->available.size++;
			if (!(interface->available.tail))
				interface->available.tail = new_element;
		}
		else
			break;
	}
}

void move_ll_queue_element(struct _ll_queue from, struct _ll_queue to)
{
	if (from.head)
	{
		if (to.tail)
		{
			to.tail->next = from.head;
			to.tail = to.tail->next;
		}
		else
			to.head = to.tail = from.head;

		from.head = from.head->next;
		to.tail->next = NULL;
	}
}

void service_interface(struct _interface *interface)
{
	int to_read = 0;

	struct rte_mbuf *pkts_burst[MAX_PKT_BURST];
	struct rte_mbuf *m, s_m;
	unsigned lcore_id;
	unsigned j, portid, nb_rx_pkts;
	const uint8_t nb_ports = rte_eth_dev_count();
	unsigned char *l2pkt;

#ifndef MAX_TO_HANDLE
#define MAX_TO_HANDLE 100
#endif /* MAX_TO_HANDLE */

	if (!(interface->is_free))
		return;
	if (!ll_interface_has_available(interface))
		return;
	// printf("service_interface 1111111111111\n");

	lltimeout.tv_sec = 0;
	lltimeout.tv_usec = 0;
#ifdef LOW_CPU_IDLE
	lltimeout.tv_sec = 0;
	lltimeout.tv_usec = 100;
#ifdef GATEWAY
	if (gw_no_delay)
	{
		lltimeout.tv_sec = 0;
		lltimeout.tv_usec = 0;
	}
#endif /* GATEWAY */
#ifdef LOW_CPU_UTILIZATION
	lltimeout.tv_sec = 0;
	lltimeout.tv_usec = 100;
#endif /* LOW_CPU_UTILIZATION */
#endif /* LOW_CPU_IDLE */

	if (!__sync_bool_compare_and_swap(&interface->is_free, 1, 0))
		return;

	// my_sigprocmask (SIG_BLOCK, &alarmset, 0x0);
	/***************************************dpdk*****************************************/

	lcore_id = rte_lcore_id();
	// printf("service_interface: entering main loop on lcore %u, portnum:%d\n", lcore_id, nb_ports);
	/*
	 * Read packet from ports
	 */
	// while (1)
	{
		// usleep(10);

		for (portid = 0; portid < nb_ports; portid++)
		{
			if ((portmask & (1 << portid)) != 0)
			{
				/* receive packets */
				nb_rx_pkts = rte_eth_rx_burst((uint8_t)portid, 0,
											  pkts_burst, MAX_PKT_BURST);
				if (nb_rx_pkts == 0)
				{
					printf("ll_support.c 1903: port %d Received zero packets\n", portid);
					continue;
				}

				for (j = 0; j < nb_rx_pkts; j++)
				{
					struct _ll_queue_element *buffer;

					m = pkts_burst[j];
					to_read = m->port;
					// printf("ll_support.c 1861: port %d recv %d pkts\n", m->port,nb_rx_pkts);

					l2pkt = rte_pktmbuf_mtod(m, unsigned char *);
#if 0
				val = rte_eth_tx_burst(to_read^1, 0, &m, 1);
				if (unlikely(val < 1)) 
				{	
					printf("dpdk drop one packet!\n");
				}

#endif
#if 1
					buffer = alloc_llbuff(interface);
					if (buffer)
					{
						buffer->size = m->data_len;

						memcpy(buffer->data, l2pkt, m->data_len);

						rte_pktmbuf_free(m);

						if (buffer->size > 0)
						{
#ifdef ENCAP_DIVERT
#ifdef TAP_INTERFACE
							if (to_read == interface->tap_a_fd)
							{
								buffer->divert_port_number = interface->div_a_port;
							}
							else if (to_read == interface->tap_b_fd)
							{
								buffer->divert_port_number = interface->div_b_port;
							}
							else if (to_read == interface->udp_socket)
							{
								buffer->divert_port_number = interface->div_port;
							}
#endif /* TAP_INTERFACE */
#endif /* ENCAP_DIVERT */
							// printf("service_interface: divert port:%d\n",buffer->divert_port_number);
							buffer->offset = 0;

#ifdef TAP_INTERFACE
							memcpy(&(buffer->dst_mac_addr[0]),
								   &(buffer->data[0]),
								   MAC_ADDR_SIZE);

							memcpy(&(buffer->src_mac_addr[0]),
								   &(buffer->data[MAC_ADDR_SIZE]),
								   MAC_ADDR_SIZE);

							if ((0x81 == buffer->data[START_OF_FRAME_TYPE]) && (0x00 == buffer->data[START_OF_FRAME_TYPE + 1]))
							{
								buffer->frame_type = (((int)(((int)buffer->data[START_OF_FRAME_TYPE + 4]) * 256)) +
													  ((int)((int)buffer->data[START_OF_FRAME_TYPE + 5])));
							}
							else
							{
								buffer->frame_type = (((int)(((int)buffer->data[START_OF_FRAME_TYPE]) * 256)) +
													  ((int)((int)buffer->data[START_OF_FRAME_TYPE + 1])));
							}

							buffer->frame_size = buffer->size;

#ifdef DEBUG_TAP_INTERFACE
							printf("DST %02x %02x %02x %02x %02x %02x\n",
								   buffer->dst_mac_addr[0],
								   buffer->dst_mac_addr[1],
								   buffer->dst_mac_addr[2],
								   buffer->dst_mac_addr[3],
								   buffer->dst_mac_addr[4],
								   buffer->dst_mac_addr[5]);

							printf("SRC %02x %02x %02x %02x %02x %02x\n",
								   buffer->src_mac_addr[0],
								   buffer->src_mac_addr[1],
								   buffer->src_mac_addr[2],
								   buffer->src_mac_addr[3],
								   buffer->src_mac_addr[4],
								   buffer->src_mac_addr[5]);

							printf("Frame type = %x\n", buffer->frame_type);
#endif /* DEBUG_TAP_INTERFACE */

#endif /* TAP_INTERFACE */
							if (!ll_enqueue_incoming_tail(interface, buffer))
							{
								free_ll_queue_element(interface, buffer);
								continue;
							}
							// printf("ll_support.c 1965: incoming.head=%x\n", interface->incoming.head);
						}
						else
						{
							free_ll_queue_element(interface, buffer);
						}
					}
					else
					{
						printf("interface->incoming.head is null\n");
						rte_pktmbuf_free(m);
					}
#endif
				}
			}
		}
	}

#ifndef SOLARIS
#ifdef ASYNC_IO
	if (__sync_add_and_fetch(&scheduler.service_interface_now, 0))
		toggle_iostatus(1);
#endif /* ASYNC_IO */
#endif /* SOLARIS */

	interface->is_free = 1;
	// my_sigprocmask (SIG_UNBLOCK, &alarmset, 0x0);
}

#ifndef SOLARIS
#ifdef ASYNC_IO
void toggle_iostatus(int status)
{
	char setting;
	int flags = O_NDELAY;

	if (status)
	{
		__sync_lock_test_and_set(&scheduler.service_interface_now, 0);
	}
	else
	{
		__sync_lock_test_and_set(&scheduler.service_interface_now, 1);
	}

	/* For each interface */

	/* This needs to walk all the interfaces */

#ifdef ENCAP_DIVERT
	if (fcntl(((struct _interface *)(scheduler.interface))->div_socket,
			  F_SETFL, flags) < 0)
		printf("fnctl failed!\n");

	if (fcntl(((struct _interface *)(scheduler.interface))->div_a_socket,
			  F_SETFL, flags) < 0)
		printf("fnctl failed!\n");

	if (fcntl(((struct _interface *)(scheduler.interface))->div_b_socket,
			  F_SETFL, flags) < 0)
		printf("fnctl failed!\n");

  if ((fcntl (((struct _interface *) (scheduler.interface))->udp_socket,
              F_SETFL, flags) < 0)
    printf ("fnctl failed!\n");
#else /* ENCAP_DIVERT */
#ifdef ENCAP_RAW

	if (fcntl(((struct _interface *)(scheduler.interface))->raw_socket,
			  F_SETFL, flags) < 0)
		printf("fnctl failed!\n");
#elif ENCAP_UDP
	if ((fcntl(((struct _interface *)(scheduler.interface))->udp_socket,
			   F_SETFL, flags) < 0)

#ifdef LL_RAWIP
		|| (fcntl(((struct _interface *)(scheduler.interface))->tp_socket,
				  F_SETFL, flags) < 0) ||
		(fcntl(((struct _interface *)(scheduler.interface))->ctp_socket,
			   F_SETFL, flags) < 0) ||
		(fcntl(((struct _interface *)(scheduler.interface))->sp_socket,
			   F_SETFL, flags) < 0) ||
		(fcntl(((struct _interface *)(scheduler.interface))->np_socket,
			   F_SETFL, flags) < 0)
#endif /* LL_RAWIP */
	)
		printf("fnctl failed!\n");
#endif /* ENCAP_RAW */

#endif /* ENCAP_DIVERT */
}
#endif /* ASYNC_IO */
#endif /* SOLARIS */

#ifdef SOLARIS
#undef __ISBSDISH__
#endif /* SOLARIS */
