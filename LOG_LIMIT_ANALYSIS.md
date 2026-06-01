# 日志输出限制机制分析

## 概述
代码中使用了**静态计数器**来限制某些调试日志的输出数量，防止日志过多影响性能和可读性。

## 实现机制

### 核心原理
使用 `static int` 变量作为计数器，每次输出日志时递增，当计数器达到阈值后停止输出。

```c
static int log_count = 0;  // 静态变量，函数调用间保持值

if (log_count < 阈值)
{
    printf("日志信息...\n");
    log_count++;  // 每次输出后递增
}
```

### 特点
- **静态变量**: 使用 `static` 关键字，变量在程序运行期间只初始化一次
- **累计计数**: 每次函数调用时计数器保持上次的值
- **达到阈值后停止**: 一旦计数器达到设定的阈值，日志就不再输出

## 代码中的实现位置

### 1. tp_handler.c - TCP处理器日志限制

**变量**: `static int tp_handler_log_count = 0;`  
**阈值**: 200次  
**位置**: 第168行

#### 受限制的日志类型：

1. **TP_HANDLER_IN** - TCP处理器入口日志
   ```c
   if (tp_handler_log_count < 200)
   {
       printf("TP_HANDLER_IN: src=0x%x:%u dst=0x%x:%u flags=0x%x ...\n", ...);
       tp_handler_log_count++;
   }
   ```

2. **TP_HANDLER_DROP** - 丢包日志
   - 原因：校验和错误
   - 原因：未知RST包
   - 原因：资源不足或重置

3. **TP_CALL** - 函数调用日志
   - scps_socket 调用（被动/主动）
   - scps_bind 调用（被动/主动）
   - gateway_set_options 调用
   - other_proto_Handler 调用

4. **TP_SOCKET_PASSIVE** - 被动socket创建日志

5. **TP_HANDLER_MARK_RESET** - 标记重置日志

**影响**: 前200次TCP连接处理会有详细日志，之后的连接不再输出这些日志。

---

### 2. tp_output.c - TCP输出日志限制

#### 2.1 tp_NewSend 函数

**变量**: `static int tp_newsend_log_count = 0;`  
**阈值**: 300次  
**位置**: 第1495行

受限制的日志：

1. **TP_NEWSEND_IN** - 函数入口
   ```c
   if (tp_newsend_log_count < 300)
   {
       printf("TP_NEWSEND_IN\n");
       tp_newsend_log_count++;
   }
   ```

2. **TP_NEWSEND_STATE** - 发送状态信息
   - force参数
   - route指针
   - flags标志
   - send/una指针
   - credit信用
   - burst突发大小
   - uwe窗口

3. **TP_NEWSEND_NO_WHILE** - 未进入while循环
   - 显示buffer、mbuffer、send指针
   - test_val测试值

4. **TP_NEWSEND_NO_ROUTE** - 无路由信息
   - route指针
   - flags标志

**影响**: 前300次发送操作会有详细日志，之后不再输出。

#### 2.2 tp_iovCoalesce 函数

**变量**: `static int tp_iov_log_count = 0;`  
**阈值**: 300次  
**位置**: 第2540行

受限制的日志：

1. **TP_IOV_SKIP** - 跳过发送
   ```c
   if (tp_iov_log_count < 300)
   {
       printf("TP_IOV_SKIP\n");
       tp_iov_log_count++;
   }
   ```

2. **TP_IOV_OUT** - 函数输出
   ```c
   if (tp_iov_log_count < 300)
   {
       printf("TP_IOV_OUT\n");
       tp_iov_log_count++;
   }
   ```

**影响**: 前300次IOV合并操作会有日志，之后不再输出。

---

## 日志限制总结表

| 文件 | 函数 | 计数器变量 | 阈值 | 日志类型 |
|------|------|-----------|------|---------|
| tp_handler.c | tp_Handler | tp_handler_log_count | 200 | TCP处理、连接建立、错误处理 |
| tp_output.c | tp_NewSend | tp_newsend_log_count | 300 | TCP发送状态、路由信息 |
| tp_output.c | tp_iovCoalesce | tp_iov_log_count | 300 | IOV合并、发送跳过 |

---

## 设计目的

### 1. 性能优化
- 减少频繁的printf调用开销
- 避免大量日志写入影响系统性能

### 2. 日志可读性
- 只记录初始阶段的调试信息
- 避免日志文件过大难以分析

### 3. 调试便利性
- 保留足够的初始日志用于问题诊断
- 200-300次的阈值足以覆盖大多数启动和初始化问题

---

## 使用场景

### 适合的场景
- **启动调试**: 查看程序启动时的前几百次操作
- **初始连接**: 分析最初建立的连接行为
- **问题重现**: 如果问题在启动初期出现，这些日志很有用

### 不适合的场景
- **长期运行监控**: 达到阈值后无法看到后续日志
- **特定连接调试**: 如果问题出现在第201个连接，这些日志不会输出
- **间歇性问题**: 如果问题随机出现，可能错过关键日志

---

## 如何修改限制

### 方法1: 修改阈值
找到对应的计数器判断，修改阈值：

```c
// 原来
if (tp_handler_log_count < 200)

// 修改为更大的值
if (tp_handler_log_count < 1000)
```

### 方法2: 完全禁用限制
注释掉计数器判断：

```c
// if (tp_handler_log_count < 200)
{
    printf("TP_HANDLER_IN: ...\n");
    // tp_handler_log_count++;
}
```

### 方法3: 使用RIZHI宏控制（推荐）
结合之前添加的RIZHI宏：

```c
#if RIZHI
    if (tp_handler_log_count < 200)
    {
        printf("TP_HANDLER_IN: ...\n");
        tp_handler_log_count++;
    }
#endif
```

这样可以通过编译选项完全开启或关闭这些日志。

---

## 建议

1. **开发阶段**: 可以提高阈值或完全禁用限制
2. **测试阶段**: 使用默认阈值，观察初始行为
3. **生产环境**: 考虑使用RIZHI=0完全关闭这些调试日志
4. **问题诊断**: 如果需要特定连接的日志，可以临时提高阈值或添加条件判断

---

## 相关文件

- `source/tp_handler.c` - TCP处理器
- `source/tp_output.c` - TCP输出
- `source/Makefile` - 编译配置（RIZHI宏）
