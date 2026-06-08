# MCORE 快速参考

## 一句话说明

`MCORE` 参数控制是否将每个线程绑定到独立的CPU核心。**默认不启用（MCORE=0）**。

## 快速使用

### 不启用多核绑定（默认）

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

或者直接省略 `MCORE=0`（默认值）：

```bash
make clean
make IPV4_PASSTHROUGH=0
```

### 启用多核绑定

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

## 快速对比

| 项目 | MCORE=0（默认） | MCORE=1 |
|------|----------------|---------|
| CPU绑定 | ❌ | ✅ |
| CPU需求 | 无要求 | 2 + worker数量 |
| 启动日志 | "DISABLED" | "Thread bound to CPU X" |
| 性能 | 标准 | 可能更高 |

## 快速验证

### 查看启动日志

**MCORE=0（未启用）**：
```
Multi-core CPU affinity is DISABLED (MCORE not defined)
```

**MCORE=1（已启用）**：
```
CPU affinity setup: available=8, required=5 (RX + TX + 3 workers)
Thread bound to CPU 1
Thread bound to CPU 2
Thread bound to CPU 3
...
Multi-TP runtime started with CPU affinity:
  RX thread  -> CPU 0
  TX thread  -> CPU 1
  Worker 0   -> CPU 2
  Worker 1   -> CPU 3
  Worker 2   -> CPU 4
```

### 查看运行时日志

观察 `cpu=` 字段：

**MCORE=0**：CPU号可能变化
```
worker=1 cpu=2
worker=1 cpu=3  ← CPU号变化
worker=1 cpu=1
```

**MCORE=1**：CPU号固定
```
worker=1 cpu=3  ← 始终是CPU 3
worker=1 cpu=3
worker=1 cpu=3
```

## CPU分配（MCORE=1时）

```
RX线程   → CPU 0
TX线程   → CPU 1
Worker 0 → CPU 2
Worker 1 → CPU 3
Worker 2 → CPU 4
...
```

## 何时使用

✅ **推荐 MCORE=1**：高性能、低延迟、CPU充足

✅ **推荐 MCORE=0**：CPU有限、虚拟化环境、测试环境

## 完整编译示例

### 场景1：开发测试（不启用多核）

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean && make IPV4_PASSTHROUGH=0

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean && make IPV4_PASSTHROUGH=0
```

### 场景2：生产环境（启用多核）

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean && make IPV4_PASSTHROUGH=0 MCORE=1

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean && make IPV4_PASSTHROUGH=0 MCORE=1
```

### 场景3：调试模式（启用多核+详细日志）

```bash
cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/source
make clean && make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1

cd /home/jzy/scps0511-hebing/scps-dpdk-auto424xiugai/apps
make clean && make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1
```

## 参数组合

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `IPV4_PASSTHROUGH` | 1 | IPv4直通模式 |
| `MCORE` | 0 | 多核CPU绑定 |
| `RIZHI` | 0 | 日志详细程度 |
| `DISABLE_PACING` | 1 | 禁用pacing队列 |

常用组合：
```bash
# 最小日志 + 不启用多核（默认）
make IPV4_PASSTHROUGH=0

# 最小日志 + 启用多核
make IPV4_PASSTHROUGH=0 MCORE=1

# 详细日志 + 启用多核
make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1

# 详细日志 + 不启用多核
make IPV4_PASSTHROUGH=0 RIZHI=1
```

## 详细文档

- 完整说明：`MCORE_USAGE.md`
- 修改记录：`CPU_AFFINITY_CHANGES.md`
- 日志说明：`CPU_LOG_EXPLANATION.md`
