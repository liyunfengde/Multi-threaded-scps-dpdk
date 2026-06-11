# 关键发现

## 已解决问题

### LOG_LIMIT宏副作用导致Segfault
- **位置**：source/scps_np.c:476
- **问题**：`LOG_LIMIT(ppp_current_tx_len--, ...)`表达式在宏中多次求值
- **原因**：宏展开导致`ppp_current_tx_len--`执行多次，超出边界
- **解决方案**：使用临时变量存储表达式结果后再传入宏
- **相关分析**：根目录下的 SEGFAULT_ROOT_CAUSE_ANALYSIS.md

## 已知机制

### 日志控制系统（rizhi_log_control）
- **三层限制结构**：
  1. 全局限制：整个程序的日志总量控制
  2. 线程限制：每个线程的日志限制
  3. 单条日志限制：每条特定日志的频率限制
- **相关文档**：
  - LOG_CONTROL_SUMMARY.md
  - RIZHI_LOG_CONTROL.md
  - 日志限制快速参考.md

### CPU亲和性设置（mCore）
- **函数**：`mCoreInit()`
- **位置**：在gateway main()函数中调用
- **功能**：使用pthread_setaffinity_np设置CPU亲和性
- **相关文档**：
  - MCORE_IMPLEMENTATION_SUMMARY.md
  - MCORE_QUICK_REFERENCE.md
  - CPU_AFFINITY_CHANGES.md

### Gateway主函数流程
- **入口**：apps/gateway.c的main()
- **流程**：初始化 → mCoreInit → DPDK初始化 → 主循环
- **相关文档**：GATEWAY_MAIN_FUNCTION_FLOW.md

## 详细分析文档索引
项目根目录下的详细分析文档：
- SEGFAULT_ROOT_CAUSE_ANALYSIS.md - Segfault根因分析
- LOG_CONTROL_SUMMARY.md - 日志控制总结
- RIZHI_LOG_CONTROL.md - rizhi日志控制详解
- CPU_AFFINITY_CHANGES.md - CPU亲和性变更
- GATEWAY_MAIN_FUNCTION_FLOW.md - Gateway主流程
- MCORE_IMPLEMENTATION_SUMMARY.md - mCore实现总结
- MCORE_QUICK_REFERENCE.md - mCore快速参考
- CPU_LOG_EXPLANATION.md - CPU日志说明
- LOG_LIMIT_ANALYSIS.md - 日志限制分析
- CRASH_CALL_CHAIN_ANALYSIS.md - 崩溃调用链分析

## 注意事项
- **宏使用**：注意宏参数的副作用，避免在宏中使用自增/自减表达式
- **日志控制**：了解三层限制机制，合理使用LOG_LIMIT
- **多线程**：注意线程安全和CPU亲和性设置
