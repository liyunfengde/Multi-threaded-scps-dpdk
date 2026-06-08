# MCORE 宏使用说明

## 概述

添加了 `MCORE` 参数来控制是否启用多核CPU绑定功能。

- **默认行为（MCORE=0）**：不启用多核绑定（所有线程可在任意CPU上运行）
- **启用后（MCORE=1）**：每个线程绑定到独立的CPU核心

## 参数定义位置

### source/Makefile

```makefile
# Multi-core CPU affinity control:
# 0 -> disable multi-core CPU binding (default)
# 1 -> enable multi-core CPU binding (each thread bound to separate CPU)
MCORE ?= 0
ifeq ($(MCORE),1)
PROTOCOLS += -DMCORE
endif
```

### apps/Makefile

```makefile
# Multi-core CPU affinity control:
# 0 -> disable multi-core CPU binding (default)
# 1 -> enable multi-core CPU binding (each thread bound to separate CPU)
MCORE ?= 0
ifeq ($(MCORE),1)
CFLAGS += -DMCORE
endif
```

## 使用方式

### 不启用多核绑定（默认）

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=0 MCORE=0

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=0 MCORE=0
```

或者省略 `MCORE=0`（使用默认值）：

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

## 运行时输出差异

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
multi-TP: legacy bridge template initialized,907
multi-TP: all legacy workers initialized,916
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

## 功能对比

| 特性 | 未启用 MCORE | 启用 MCORE |
|------|-------------|-----------|
| CPU绑定 | ❌ 无 | ✅ 有 |
| 线程迁移 | 可能发生 | 不会发生 |
| CPU缓存 | 可能失效 | 更好的局部性 |
| 性能 | 标准 | 可能更高 |
| CPU需求 | 无特殊要求 | 需要足够的CPU核心 |
| 编译依赖 | 无 | 需要 `<sched.h>` |

## CPU分配方案（启用MCORE时）

```
RX线程    → CPU 0  （接收数据包，分发到worker）
TX线程    → CPU 1  （发送数据包）
Worker 0  → CPU 2  （处理协议逻辑）
Worker 1  → CPU 3  （处理协议逻辑）
Worker 2  → CPU 4  （处理协议逻辑）
...
Worker N  → CPU N+2
```

**最少CPU需求**：2 + worker数量

例如：
- 1个worker：需要3个CPU核心
- 3个worker：需要5个CPU核心
- 8个worker：需要10个CPU核心

## 验证方法

### 1. 查看启动日志

启用MCORE时会看到 "Thread bound to CPU X" 的消息。

### 2. 使用系统工具验证

```bash
# 获取进程ID
ps aux | grep gateway

# 查看线程的CPU亲和性
taskset -cp <PID>

# 实时查看每个线程运行在哪个CPU上
top -H -p <PID>
# 按下 'f' 键，选择 'P' (Last Used CPU) 字段

# 或使用 htop
htop -p <PID>
# 按 H 显示线程
```

### 3. 查看日志中的CPU信息

日志中的 `cpu=` 字段会显示线程实际运行的CPU：

```
multi-TP bridge RX worker=0 cpu=2 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
multi-TP bridge RX worker=1 cpu=3 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
multi-TP bridge RX worker=2 cpu=4 192.168.1.15->192.168.1.25 port=0 proto=6 len=66
```

如果启用了MCORE，worker ID 和 CPU 号应该保持固定对应关系。

## 何时使用

### 推荐启用 MCORE 的场景

- ✅ 高性能要求
- ✅ 低延迟要求
- ✅ CPU核心充足（≥ 2 + worker数量）
- ✅ 需要稳定的性能表现
- ✅ NUMA架构系统

### 推荐不启用 MCORE 的场景

- ✅ CPU核心有限
- ✅ 需要与其他应用共享CPU
- ✅ 测试和开发环境
- ✅ 虚拟化环境（CPU资源受限）
- ✅ 容器环境（可能没有CPU绑定权限）

## 注意事项

1. **权限要求**：CPU绑定通常不需要root权限，但在某些受限环境中可能失败

2. **CPU数量检查**：启用MCORE时，程序会检查可用CPU数量，如果不足会发出警告但仍会继续运行

3. **性能测试**：建议在实际环境中测试启用和不启用MCORE的性能差异

4. **DPDK兼容性**：MCORE的CPU绑定与DPDK的lcore机制是独立的，不会冲突

5. **容器环境**：在Docker等容器中，需要确保容器有足够的CPU配额

## 故障排查

### 问题：编译时找不到 sched.h

**原因**：系统缺少必要的头文件

**解决**：
```bash
# Ubuntu/Debian
sudo apt-get install libc6-dev

# CentOS/RHEL
sudo yum install glibc-devel
```

### 问题：运行时CPU绑定失败

**现象**：看到 "Failed to set thread affinity" 警告

**可能原因**：
1. CPU核心数量不足
2. 容器环境限制
3. 系统权限限制

**解决**：
1. 检查可用CPU数量：`nproc`
2. 检查容器CPU配额：`cat /sys/fs/cgroup/cpu/cpu.cfs_quota_us`
3. 尝试不启用MCORE运行

### 问题：日志显示CPU号不一致

**现象**：worker=1 但 cpu=0 或其他不匹配的值

**原因**：CPU绑定失败或未启用MCORE

**解决**：
1. 确认编译时启用了 `-DMCORE`
2. 检查启动日志中是否有 "Thread bound to CPU X" 消息
3. 检查是否有CPU绑定失败的警告

## 总结

- **默认不启用**：保证最大兼容性
- **按需启用**：通过编译参数 `-DMCORE` 启用
- **灵活切换**：重新编译即可切换模式
- **向后兼容**：不影响现有功能
