# CPU亲和性绑定修改说明

## 修改内容

已成功添加多核CPU绑定功能，通过 `MCORE` 宏控制是否启用。

- **默认行为**：不启用多核绑定（向后兼容）
- **启用后**：每个线程绑定到独立的CPU核心

## 修改的文件

`scps0511-hebing/scps-dpdk-auto424xiugai/source/multi_tp_runtime.c`

## 具体修改

### 1. 添加头文件
```c
#include <errno.h>
#include <sched.h>
```

### 2. 添加MCORE宏定义
```c
/* 多核CPU绑定功能开关
 * 定义 MCORE 宏启用多核CPU绑定功能
 * 未定义则使用默认的单核行为（所有线程可在任意CPU上运行）
 * 编译时可通过 -DMCORE 启用此功能 */
/* #define MCORE */
```

### 3. 添加CPU亲和性设置函数（仅在MCORE启用时编译）
```c
#ifdef MCORE
static int set_thread_affinity(pthread_t thread, int cpu_id)
{
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);
    
    int rc = pthread_setaffinity_np(thread, sizeof(cpu_set_t), &cpuset);
    if (rc != 0) {
        printf("Failed to set thread affinity to CPU %d: %s\n", 
               cpu_id, strerror(rc));
        return -1;
    }
    printf("Thread bound to CPU %d\n", cpu_id);
    return 0;
}
#endif /* MCORE */
```

### 4. 修改 multi_tp_runtime_start() 函数

所有CPU绑定相关的代码都用 `#ifdef MCORE` 包裹。

## 编译命令

### 不启用多核绑定（默认）

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=0 MCORE=0

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=0 MCORE=0
```

或省略 `MCORE=0`（默认值）：

```bash
make clean
make IPV4_PASSTHROUGH=0
```

### 启用多核绑定

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=0 MCORE=1

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=0 MCORE=1
```

## 运行命令

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps/build/app
chmod +x gateway
sudo ./gateway --no-pci \
  --vdev=net_af_packet0,iface=tap0 \
  --vdev=net_af_packet1,iface=tap1 \
  -- -p 3 --multi-tp-workers=3
```

## 预期输出

### 未启用 MCORE（默认）

```
Multi-core CPU affinity is DISABLED (MCORE not defined)
multi-TP: legacy bridge template initialized,907
multi-TP: all legacy workers initialized,916
multi-TP: TX thread  has started,926
multi-TP: all worker threads have started,943
multi-TP: RX thread has started,953
multi-TP: all threads initialized,963
```

### 启用 MCORE

```
CPU affinity setup: available=8, required=5 (RX + TX + 3 workers)
Thread bound to CPU 1
multi-TP: TX thread  has started,926
Thread bound to CPU 2
Thread bound to CPU 3
Thread bound to CPU 4
multi-TP: all worker threads have started,943
Thread bound to CPU 0
multi-TP: RX thread has started,953
multi-TP: all threads initialized,963
Multi-TP runtime started with CPU affinity:
  RX thread  -> CPU 0
  TX thread  -> CPU 1
  Worker 0   -> CPU 2
  Worker 1   -> CPU 3
  Worker 2   -> CPU 4
```

## 优势

- ✅ 减少线程间的CPU缓存失效
- ✅ 避免线程在CPU间迁移的开销
- ✅ 提高性能和延迟稳定性
- ✅ 更好的NUMA感知

## 验证方法

运行程序后，可以使用以下命令验证线程的CPU绑定：

```bash
# 查看进程ID
ps aux | grep gateway

# 查看线程的CPU亲和性
taskset -cp <PID>

# 或者使用top查看每个线程运行在哪个CPU上
top -H -p <PID>
```
