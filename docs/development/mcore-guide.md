# MCORE 多核绑定指南

## 快速使用

### 不启用（默认）

```bash
make clean && make IPV4_PASSTHROUGH=0 MCORE=0
```

### 启用多核绑定

```bash
make clean && make IPV4_PASSTHROUGH=0 MCORE=1
```

---

## CPU分配（MCORE=1）

```
RX线程   → CPU 0
TX线程   → CPU 1
Worker 0 → CPU 2
Worker 1 → CPU 3
Worker 2 → CPU 4
```

**最少CPU需求**：2 + worker数量

---

## 验证方法

### 查看启动日志

**MCORE=0**：
```
Multi-core CPU affinity is DISABLED
```

**MCORE=1**：
```
Thread bound to CPU 1
Thread bound to CPU 2
...
Multi-TP runtime started with CPU affinity:
  RX thread  -> CPU 0
  TX thread  -> CPU 1
  Worker 0   -> CPU 2
```

### 查看运行日志

观察 `cpu=` 字段：

**MCORE=0**：CPU号可能变化
**MCORE=1**：CPU号固定

---

## 性能优势

- ✅ 减少线程迁移开销
- ✅ 提高CPU缓存命中率
- ✅ 降低延迟抖动
- ✅ 提高吞吐稳定性

---

## 使用建议

**推荐MCORE=1**：
- 高性能要求
- 低延迟要求
- CPU充足

**推荐MCORE=0**：
- CPU有限
- 虚拟化环境
- 测试环境

---

## 参数组合

```bash
# 开发测试
make IPV4_PASSTHROUGH=0

# 生产环境
make IPV4_PASSTHROUGH=0 MCORE=1

# 调试模式
make IPV4_PASSTHROUGH=0 MCORE=1 RIZHI=1
```
