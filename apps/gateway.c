/********************************************************
 *
 *                             NOTICE
 *
 * "This software was produced for the U.S. Government under
 * Contract No's. DAAB07-97-C-E601, F19628-94-C-0001,
 * NAS5-32607, and JPL contract 752939 and is subject
 * to the Rights in Noncommercial Computer Software and
 * Noncommercial Computer Software Documentation Clause
 * at (DFARS) 252.227-7014 (JUN 95), and the Rights in
 * Technical Data and Computer Software Clause at (DFARS)
 * 252.227-7013 (OCT 88) with Alternate II (APR 93),
 * FAR 52.227-14 Rights in Data General, and Article GP-51,
 * Rights in Data - General, respectively.
 *
 *        (c) 1999 The MITRE Corporation
 *
 * MITRE PROVIDES THIS SOFTWARE "AS IS" AND MAKES NO
 * WARRANTY, EXPRESS OR IMPLIED, AS TO THE ACCURACY,
 * CAPABILITY, EFFICIENCY, OR FUNCTIONING OF THE PRODUCT.
 * IN NO EVENT WILL MITRE BE LIABLE FOR ANY GENERAL,
 * CONSEQUENTIAL, INDIRECT, INCIDENTAL, EXEMPLARY, OR
 * SPECIAL DAMAGES, EVEN IF MITRE HAS BEEN ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGES.
 *
 * You accept this software on the condition that you
 * indemnify and hold harmless MITRE, its Board of
 * Trustees, officers, agents and employees, from any and
 * all liability or damages to third parties, including
 * attorneys' fees, court costs, and other related costs
 * and expenses, arising our of your use of the Product
 * irrespective of the cause of said liability, except
 * for liability arising from claims of US patent
 * infringements.
 *
 * The export from the United States or the subsequent
 * reexport of this software is subject to compliance
 * with United States export control and munitions
 * control restrictions.  You agree that in the event you
 * seek to export this software you assume full
 * responsibility for obtaining all necessary export
 * licenses and approvals and for assuring compliance
 * with applicable reexport restrictions.
 *
 ********************************************************/

#include <stdio.h>
#include <strings.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <limits.h>
#include <pthread.h>
#include "../include/dpdkinit.h"
#include "../source/multi_tp_runtime.h"

#ifndef GW_IPV4_PASSTHROUGH
#define GW_IPV4_PASSTHROUGH 0
#endif

struct sockaddr_in sinme;
struct sockaddr_in frominet;

int domain, fromlen;
int fd, nfd; /* fd of network socket */

#ifndef NO_CVS_IDENTIFY
static char CVSID[] = "$RCSfile: gateway.c,v $ -- $Revision: 1.10 $\n";
#endif

extern char *optarg;
// extern char scps_version [];
char *local_name;
extern char rsc_file[];
void init_gateway(void);
static volatile sig_atomic_t multi_tp_stop = 0;
static multi_tp_runtime multi_tp_rt;

/* 概念定义：
 * 1. runtime：这里指一整套“运行中的框架实例”，负责组织线程、ring、
 *    worker 和统计信息；multi_tp_rt 就是当前进程里的 multi-TP runtime。
 * 2. active runtime：当前已经对外生效的 runtime。发布之后，旧发送路径
 *    才知道应该改走 multi-TP 的 tx_ring。 */
static void
multi_tp_signal_handler(int sig_num)
{
	(void)sig_num;
	multi_tp_stop = 1;
	multi_tp_runtime_stop(&multi_tp_rt);
}

/* 启动阶段总入口
 * 1. 功能：
 *    先完成 DPDK 初始化，再决定走旧单线程路径还是新 multi-TP 路径。
 * 2. 被哪个文件哪个函数调用：
 *    由操作系统装载进程后直接进入，不被项目内其他 C 函数调用。
 * 3. 调用者功能：
 *    无项目内调用者；这是整个网关程序的顶层入口。 */
int main(int argc, char **argv)
{
	printf("LYF int main \n");
	printf("gateway startup: IPV4_PASSTHROUGH=%s\n",
#if GW_IPV4_PASSTHROUGH
	       "YES");
#else
	       "NO");
#endif
	char cwd[PATH_MAX];
	// rfile
	strcpy(rsc_file, "rfile");
	if (getcwd(cwd, sizeof(cwd)) != NULL)
	{
		printf("JZY_DEBUG: cwd=%s, rfile=%s, full=%s/%s\n",
			   cwd, rsc_file, cwd, rsc_file);
	}
	else
	{
		printf("JZY_DEBUG: rfile=%s\n", rsc_file);
	}

#if 0
  	int c;

  	strcpy (rsc_file, "rfile");

  	while ((c = getopt (argc, argv, "Vf:")) != -1) 
    	{   
      	switch (c)
        	{
        		case 'V': 
   				//printf ("%s\n", scps_version);
          			exit (1);

        		case 'f': 
	  			local_name = optarg;
	  			memcpy (rsc_file, local_name, strlen (local_name));
				printf ("rsc_file: %s", rsc_file);
			default:
				break;
		}
    	}
#endif
	/* 第一步：先完成 DPDK/EAL/端口/参数等基础初始化。
	 * 其中 --multi-tp-workers=N 也是在这个阶段被解析并记录的。 */
	dpdk_init(argc, argv);
	if (multi_tp_is_requested())
	{
		/* 第二步：如果请求了 multi-TP 模式，就切换到新的多线程 runtime，
		 * 不再走下面的 init_gateway() 旧路径。 */
		printf("starting experimental multi-tp dispatcher runtime with %u workers\n",
			   multi_tp_requested_workers());

		/* 第三步：注册停止信号，便于收到 SIGINT/SIGTERM 时平滑通知 runtime 停止。 */
		signal(SIGINT, multi_tp_signal_handler);
		signal(SIGTERM, multi_tp_signal_handler);

		/* 第四步：初始化 runtime 外壳。
		 * 此阶段主要创建共享 tx_ring，以及每个 worker 私有的 rx/ctrl ring。 */
		if (multi_tp_runtime_init(&multi_tp_rt, multi_tp_requested_workers()) != 0)
		{
			printf("failed to initialize multi-tp runtime\n");
			return 1;
		}
		printf("main step 4 has done\n");

		/* 第五步：真正启动 runtime。
		 * 这里会准备模板 legacy runtime、为每个 worker 克隆私有 context，
		 * 然后按 TX -> worker -> RX 的顺序拉起线程。 */
		if (multi_tp_runtime_start(&multi_tp_rt) != 0)
		{
			printf("failed to start multi-tp runtime\n");
			multi_tp_runtime_destroy(&multi_tp_rt);
			return 1;
		}
		printf("main step 5 has done\n");

		if (pthread_setname_np(pthread_self(), "mt-main") != 0)
		{
			printf("Warning: failed to set main thread name\n");
		}

		/* 第六步：主线程自己不做数据面处理，只作为总控线程存活。 */
		while (!multi_tp_stop)
		{
			printf("sleeping...\n");
			sleep(1);
		}

		/* 第七步：收到停止请求后，统一回收线程、ring 和 worker 私有 runtime。 */
		multi_tp_runtime_destroy(&multi_tp_rt);
		return 0;
	}
	/* 未开启 multi-TP 时，回退到旧单线程/旧启动路径。 */
	init_gateway();
}
