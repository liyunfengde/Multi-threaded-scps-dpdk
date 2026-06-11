# 故障排查快速参考

## Segfault问题

**症状**：Worker线程在`enq_mclus()`崩溃，`q->last`为NULL

**根因**：`sys_memory.fclist`全局共享，多线程无保护，竞态条件

**解决方案**：TLS - 每个线程独立的`sys_memory`

详细分析：`docs/troubleshooting/segfault-and-crash.md`

---

## 日志控制

### RIZHI宏（编译时）

```bash
make RIZHI=0  # 关闭详细日志（默认）
make RIZHI=1  # 启用详细日志
```

### 静态计数器（运行时）

- TP_HANDLER：前200次
- TP_NEWSEND：前300次
- TP_IOV：前300次

详细说明：`docs/troubleshooting/log-system.md`

---

## 性能问题

### 症状：速率低

**检查项**：
1. MCORE是否启用
2. 日志是否过多（RIZHI=0）
3. Worker数量是否合适
4. CPU是否充足

### 症状：丢包

**检查项**：
1. ring是否满
2. worker是否过载
3. 资源是否耗尽

---

## 常见错误

**编译错误**：确保参数一致（source和apps）

**运行时崩溃**：检查MCORE和worker数量

**性能低**：检查日志级别和CPU绑定
