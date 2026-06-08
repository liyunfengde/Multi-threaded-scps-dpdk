# MCORE 实现总结

## 修改概述

成功实现了通过 Makefile 参数控制多核CPU绑定功能。

## 修改的文件

### 1. source/Makefile
添加了 MCORE 参数控制：
```makefile
MCORE ?= 0
ifeq ($(MCORE),1)
PROTOCOLS += -DMCORE
endif
```

### 2. apps/Makefile
添加了 MCORE 参数控制：
```makefile
MCORE ?= 0
ifeq ($(MCORE),1)
CFLAGS += -DMCORE
endif
```

### 3. source/multi_tp_runtime.c
- 添加头文件：`<errno.h>` 和 `<sched.h>`
- 添加 `set_thread_affinity()` 函数（仅在 MCORE 定义时编译）
- 修改 `multi_tp_runtime_start()` 函数，所有CPU绑定代码用 `#ifdef MCORE` 包裹
- 更新注释说明通过 Makefile 控制

## 使用方法

### 命令格式

```bash
make [参数1=值1] [参数2=值2] ...
```

### MCORE 参数

- **MCORE=0**：不启用多核CPU绑定（默认）
- **MCORE=1**：启用多核CPU绑定

### 完整编译命令

#### 不启用多核（默认）

```bash
# source目录
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=0 MCORE=0

# apps目录
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=0 MCORE=0
```

或省略 `MCORE=0`：
```bash
make clean
make IPV4_PASSTHROUGH=0
```

#### 启用多核

```bash
# source目录
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=0 MCORE=1

# apps目录
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=0 MCORE=1
```

## 可用参数列表

| 参数 | 默认值 | 可选值 | 说明 |
|------|--------|--------|------|
| `IPV4_PASSTHROUGH` | 1 | 0, 1 | IPv4直通模式 |
| `MCORE` | 0 | 0, 1 | 多核CPU绑定 |
| `RIZHI` | 0 | 0, 1 | 日志详细程度 |
| `DISABLE_PACING` | 1 | 0, 1 | 禁用pacing队列 |

## 常用编译组合

### 开发测试
```bash
make IPV4_PASSTHROUGH=0
# 或
make IPV4_PASSTHROUGH=0 MCORE=0
```

### 生产环境
```bash
make IPV4_PASSTHROUGH=0 MCORE=1
```

### 调试模式
```bash
make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1
```

### 性能测试（多核+最小日志）
```bash
make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=0
```

## 验证方法

### 1. 编译时验证

查看编译输出，确认 `-DMCORE` 是否出现在编译命令中：

**MCORE=0**：编译命令中不包含 `-DMCORE`
**MCORE=1**：编译命令中包含 `-DMCORE`

### 2. 运行时验证

#### 启动日志

**MCORE=0**：
```
Multi-core CPU affinity is DISABLED (MCORE not defined)
```

**MCORE=1**：
```
CPU affinity setup: available=8, required=5 (RX + TX + 3 workers)
Thread bound to CPU 1
Thread bound to CPU 2
...
Multi-TP runtime started with CPU affinity:
  RX thread  -> CPU 0
  TX thread  -> CPU 1
  Worker 0   -> CPU 2
  Worker 1   -> CPU 3
  Worker 2   -> CPU 4
```

#### 运行时日志

观察 `cpu=` 字段：

**MCORE=0**：CPU号可能变化
```
multi-TP bridge RX worker=1 cpu=2 ...
multi-TP bridge RX worker=1 cpu=3 ...  ← CPU变化
multi-TP bridge RX worker=1 cpu=1 ...
```

**MCORE=1**：CPU号固定
```
multi-TP bridge RX worker=1 cpu=3 ...  ← 始终CPU 3
multi-TP bridge RX worker=1 cpu=3 ...
multi-TP bridge RX worker=1 cpu=3 ...
```

### 3. 系统工具验证（MCORE=1时）

```bash
# 获取进程ID
ps aux | grep gateway

# 查看线程的CPU亲和性
taskset -cp <PID>

# 实时查看每个线程运行在哪个CPU上
top -H -p <PID>
# 按 'f' 键，选择 'P' (Last Used CPU) 字段

# 或使用 htop
htop -p <PID>
# 按 H 显示线程
```

## 优势

### 技术优势
- ✅ **简单易用**：通过 make 参数控制，无需修改源码
- ✅ **灵活切换**：重新编译即可切换模式
- ✅ **向后兼容**：默认行为不变（MCORE=0）
- ✅ **清晰明确**：启动日志明确显示状态
- ✅ **统一管理**：与其他编译参数风格一致

### 性能优势（MCORE=1时）
- ✅ 减少线程在CPU间迁移的开销
- ✅ 提高CPU缓存命中率
- ✅ 降低延迟抖动
- ✅ 提高吞吐量稳定性

## 注意事项

1. **CPU数量要求**（MCORE=1时）
   - 最少需要：2 + worker数量
   - 例如3个worker：需要5个CPU核心

2. **环境限制**
   - 虚拟化环境可能限制CPU绑定
   - 容器环境需要足够的CPU配额
   - 某些系统可能需要特殊权限

3. **编译顺序**
   - 必须先编译 source 目录
   - 再编译 apps 目录
   - 两个目录使用相同的 MCORE 值

4. **参数一致性**
   - source 和 apps 目录应使用相同的 MCORE 值
   - 建议使用脚本统一编译

## 推荐编译脚本

创建 `build.sh`：

```bash
#!/bin/bash

# 配置参数
IPV4_PASSTHROUGH=0
MCORE=0  # 改为1启用多核
RIZHI=0

# 编译source
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean
make IPV4_PASSTHROUGH=$IPV4_PASSTHROUGH MCORE=$MCORE RIZHI=$RIZHI

# 编译apps
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean
make IPV4_PASSTHROUGH=$IPV4_PASSTHROUGH MCORE=$MCORE RIZHI=$RIZHI

echo "Build completed with MCORE=$MCORE"
```

使用：
```bash
chmod +x build.sh
./build.sh
```

## 相关文档

- **快速参考**：`MCORE_QUICK_REFERENCE.md`
- **详细说明**：`MCORE_USAGE.md`
- **修改记录**：`CPU_AFFINITY_CHANGES.md`
- **日志说明**：`CPU_LOG_EXPLANATION.md`

## 总结

通过 Makefile 参数实现了灵活的多核CPU绑定控制：

- **默认安全**：MCORE=0，最大兼容性
- **按需启用**：MCORE=1，高性能模式
- **简单易用**：一个参数控制
- **清晰验证**：日志明确显示状态

这种实现方式既保证了向后兼容性，又提供了灵活的性能优化选项。
