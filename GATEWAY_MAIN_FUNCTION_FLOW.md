# Gateway Main 函数流程分析

## 文件位置
`apps/gateway.c`

## 函数概述
`main()` 是整个网关程序的启动入口，负责初始化 DPDK 环境，并根据配置选择启动传统单线程模式或新的多线程 multi-TP 模式。

---

## 执行流程（按顺序）

### 1. **启动信息打印**
```c
printf("LYF int main \n");
printf("gateway startup: IPV4_PASSTHROUGH=%s\n", ...);
```
**功能：** 输出启动日志，显示 IPV4_PASSTHROUGH 配置状态（编译时宏决定）

---

### 2. ==**配置文件路径设置**==
```c
strcpy(rsc_file, "rfile");
if (getcwd(cwd, sizeof(cwd)) != NULL) { ... }
```
**功能：** 设置资源配置文件路径为 "rfile"，并打印当前工作目录及配置文件完整路径

---

### 3. ==**DPDK 初始化**==
```c
dpdk_init(argc, argv);
```
**功能：** 完成 DPDK/EAL/端口/参数等基础初始化，解析命令行参数（包括 `--multi-tp-workers=N`）  
**调用函数：** `dpdk_init()`  
**所在文件：** `source/dpdkinit.c`

---

### 4. ***
```c
if (multi_tp_is_requested())
```
**功能：** 检查是否请求了多线程 multi-TP 模式  
**调用函数：** `multi_tp_is_requested()`  
**所在文件：** `source/multi_tp_runtime.c`

---

## 分支 A：multi-TP 多线程模式（如果启用）

### 5. **输出 multi-TP 启动信息**
```c
printf("starting experimental multi-tp dispatcher runtime with %u workers\n",
       multi_tp_requested_workers());
```
**功能：** 打印启动信息，显示配置的 worker 线程数量  
**调用函数：** `multi_tp_requested_workers()`  
**所在文件：** `source/multi_tp_runtime.c`

---

### 6. **注册信号处理器**
```c
signal(SIGINT, multi_tp_signal_handler);
signal(SIGTERM, multi_tp_signal_handler);
```
**功能：** 注册 SIGINT 和 SIGTERM 信号处理函数，用于平滑停止 runtime  
**信号处理函数：** `multi_tp_signal_handler()` （定义在 `apps/gateway.c` 中）  
**信号处理函数功能：** 设置停止标志并调用 `multi_tp_runtime_stop()`

---

### 7. **初始化 multi-TP runtime**
```c
if (multi_tp_runtime_init(&multi_tp_rt, multi_tp_requested_workers()) != 0)
{
    printf("failed to initialize multi-tp runtime\n");
    return 1;
}
```
**功能：** 初始化 runtime 结构体外壳，创建共享 tx_ring 和每个 worker 私有的 rx/ctrl ring  
**调用函数：** `multi_tp_runtime_init()`  
**所在文件：** `source/multi_tp_runtime.c`  
**返回值：** 0 成功，非 0 失败

---

### 8. ==**启动 multi-TP runtime**==
```c
if (multi_tp_runtime_start(&multi_tp_rt) != 0)
{
    printf("failed to start multi-tp runtime\n");
    multi_tp_runtime_destroy(&multi_tp_rt);
    return 1;
}
```
**功能：** 准备模板 legacy runtime，为每个 worker 克隆私有 context，按 TX → worker → RX 的顺序拉起线程  
**调用函数：** `multi_tp_runtime_start()`  
**所在文件：** `source/multi_tp_runtime.c`  
**失败时调用：** `multi_tp_runtime_destroy()` （同文件）

---

### 9. ==**主线程保活循环**==
```c
while (!multi_tp_stop)
{
    printf("sleeping...\n");
    sleep(1);
}
```
**功能：** 主线程不做数据面处理，仅作为总控线程存活，每秒打印一次状态

---

### 10. ==**清理资源并退出**==
```c
multi_tp_runtime_destroy(&multi_tp_rt);
return 0;
```
**功能：** 收到停止请求后，统一回收线程、ring 和 worker 私有 runtime  
**调用函数：** `multi_tp_runtime_destroy()`  
**所在文件：** `source/multi_tp_runtime.c`

---

## 分支 B：传统单线程模式（未启用 multi-TP）

### 11. **启动传统网关**
```c
init_gateway();
```
**功能：** 回退到旧单线程/旧启动路径，初始化传统网关调度器  
**调用函数：** `init_gateway()`  
**所在文件：** `source/tp_utility.c`

---

## 调用函数汇总表

| 函数名 | 所在文件 | 功能描述 |
|--------|---------|---------|
| `dpdk_init()` | `source/dpdkinit.c` | DPDK 环境和端口初始化 |
| `multi_tp_is_requested()` | `source/multi_tp_runtime.c` | 检查是否启用 multi-TP 模式 |
| `multi_tp_requested_workers()` | `source/multi_tp_runtime.c` | 获取配置的 worker 数量 |
| `multi_tp_runtime_init()` | `source/multi_tp_runtime.c` | 初始化 multi-TP runtime 结构 |
| `multi_tp_runtime_start()` | `source/multi_tp_runtime.c` | 启动 multi-TP 多线程系统 |
| `multi_tp_runtime_stop()` | `source/multi_tp_runtime.c` | 停止 multi-TP runtime |
| `multi_tp_runtime_destroy()` | `source/multi_tp_runtime.c` | 销毁 multi-TP runtime，释放资源 |
| `init_gateway()` | `source/tp_utility.c` | 初始化传统单线程网关 |

---

## 信号处理函数

### `multi_tp_signal_handler()`
**定义位置：** `apps/gateway.c`  
**功能：** 响应 SIGINT/SIGTERM 信号，设置停止标志并调用 `multi_tp_runtime_stop()`  
**调用函数：** `multi_tp_runtime_stop()` (`source/multi_tp_runtime.c`)

---

## ==流程图==

```
main()
  │
  ├─> 打印启动信息
  ├─> 设置配置文件路径
  ├─> dpdk_init() [source/dpdkinit.c]
  │
  └─> multi_tp_is_requested()? [source/multi_tp_runtime.c]
       │
       ├─ YES (multi-TP 模式)
       │   ├─> 打印 worker 数量信息
       │   ├─> 注册信号处理器 (SIGINT/SIGTERM)
       │   ├─> multi_tp_runtime_init() [source/multi_tp_runtime.c]
       │   │    └─> 失败 → 返回 1
       │   ├─> multi_tp_runtime_start() [source/multi_tp_runtime.c]
       │   │    └─> 失败 → multi_tp_runtime_destroy() → 返回 1
       │   ├─> 主线程保活循环 (sleep(1))
       │   └─> multi_tp_runtime_destroy() [source/multi_tp_runtime.c]
       │        └─> 返回 0
       │
       └─ NO (传统模式)
           └─> init_gateway() [source/tp_utility.c]
```

---

## 备注

- **multi-TP 模式** 是实验性的多线程分发器运行时系统
- **传统模式** 是旧的单线程网关实现
- 两种模式互斥，由命令行参数 `--multi-tp-workers=N` 决定
- 主线程在 multi-TP 模式下仅作为控制线程，不参与数据面处理
