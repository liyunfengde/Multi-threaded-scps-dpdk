# 日志控制机制总结

## 项目中的两种日志控制方式

### 方式1: RIZHI宏控制（新增）

**控制方式**: 编译时条件编译  
**控制粒度**: 完全开启/关闭  
**修改方式**: `make RIZHI=0` 或 `make RIZHI=1`

```
RIZHI=0 (默认)          RIZHI=1
    ↓                      ↓
不输出日志              输出所有日志
```

**受控日志**:
- ✅ `bbr->fbw` 带宽日志 (source/bbr.c)
- ✅ `RQTS_MAP` 映射日志 (source/multi_tp_legacy_bridge.c)

**特点**:
- 编译时决定
- 零运行时开销（不输出时代码不存在）
- 需要重新编译才能切换

---

### 方式2: 静态计数器限制（原有）

**控制方式**: 运行时计数限制  
**控制粒度**: 限制输出次数  
**修改方式**: 修改源代码中的阈值

```
第1次调用 → 输出日志 (count=1)
第2次调用 → 输出日志 (count=2)
   ...
第200次调用 → 输出日志 (count=200)
第201次调用 → 不输出 (count=200, 达到阈值)
第202次调用 → 不输出 (count=200, 达到阈值)
   ...
```

**受控日志**:

| 日志类型 | 文件 | 阈值 | 说明 |
|---------|------|------|------|
| TP_HANDLER_* | tp_handler.c | 200 | TCP处理、连接建立 |
| TP_NEWSEND_* | tp_output.c | 300 | TCP发送状态 |
| TP_IOV_* | tp_output.c | 300 | IOV合并操作 |

**特点**:
- 运行时自动限制
- 保留初始阶段的调试信息
- 有轻微的运行时开销（计数器判断）

---

## 对比分析

| 特性 | RIZHI宏控制 | 静态计数器限制 |
|------|------------|---------------|
| **控制时机** | 编译时 | 运行时 |
| **性能影响** | 无（代码不存在） | 轻微（判断开销） |
| **灵活性** | 需重新编译 | 自动限制 |
| **适用场景** | 频繁输出的日志 | 调试初始化阶段 |
| **日志完整性** | 全有或全无 | 只有前N次 |
| **修改难度** | 简单（make参数） | 需修改源码 |

---

## 使用建议

### 场景1: 开发调试
```bash
# 启用所有日志
make RIZHI=1

# 结果：
# - bbr->fbw 日志：全部输出
# - RQTS_MAP 日志：全部输出
# - TP_HANDLER 日志：前200次输出
# - TP_NEWSEND 日志：前300次输出
```

### 场景2: 生产环境
```bash
# 关闭详细日志
make RIZHI=0

# 结果：
# - bbr->fbw 日志：不输出
# - RQTS_MAP 日志：不输出
# - TP_HANDLER 日志：前200次输出（仍然保留）
# - TP_NEWSEND 日志：前300次输出（仍然保留）
```

### 场景3: 完全静默（需修改源码）
如果想完全关闭所有调试日志，需要：

1. 使用 `RIZHI=0` 编译
2. 修改源码，将计数器阈值改为0：
   ```c
   // tp_handler.c
   if (tp_handler_log_count < 0)  // 改为0，永不输出
   
   // tp_output.c
   if (tp_newsend_log_count < 0)  // 改为0，永不输出
   if (tp_iov_log_count < 0)      // 改为0，永不输出
   ```

### 场景4: 调试特定问题
如果需要调试第500个连接的问题：

```c
// 修改 tp_handler.c
if (tp_handler_log_count < 1000)  // 提高阈值到1000
```

---

## 推荐的日志控制策略

### 短期开发/调试
```bash
make RIZHI=1
```
- 看到所有日志
- 便于快速定位问题

### 长期运行/性能测试
```bash
make RIZHI=0
```
- 减少日志输出
- 保留初始化阶段的关键日志
- 性能最优

### 生产部署
```bash
make RIZHI=0
```
并考虑修改源码进一步降低计数器阈值（如改为50或100）

---

## 日志输出示例

### RIZHI=1 时的输出
```
TP_HANDLER_IN: src=0x7f000001:8080 dst=0x7f000001:9090 ...
RQTS_MAP: in=53001 out=53001 div_a=53000 div_b=53001 ...
bbr->fbw = 1.576769 2.885420    3.900000
TP_NEWSEND_IN
TP_NEWSEND_STATE force=0 route=0x... flags=0x1 ...
TP_IOV_OUT
... (持续输出)
```

### RIZHI=0 时的输出
```
TP_HANDLER_IN: src=0x7f000001:8080 dst=0x7f000001:9090 ...
TP_NEWSEND_IN
TP_NEWSEND_STATE force=0 route=0x... flags=0x1 ...
TP_IOV_OUT
... (前200-300次输出，之后停止)
... (bbr->fbw 和 RQTS_MAP 不输出)
```

---

## 快速参考

### 查看当前RIZHI设置
```bash
grep "RIZHI ?=" source/Makefile
# 输出: RIZHI ?= 0
```

### 临时修改编译
```bash
# 减少日志
make clean && make RIZHI=0

# 增加日志
make clean && make RIZHI=1
```

### 永久修改默认值
编辑 `source/Makefile`:
```makefile
# 改为默认启用详细日志
RIZHI ?= 1
```

---

## 相关文档

- `RIZHI_LOG_CONTROL.md` - RIZHI宏使用说明
- `LOG_LIMIT_ANALYSIS.md` - 静态计数器详细分析
- `source/Makefile` - 编译配置
- `source/bbr.c` - BBR算法实现
- `source/multi_tp_legacy_bridge.c` - 多TP桥接
- `source/tp_handler.c` - TCP处理器
- `source/tp_output.c` - TCP输出
