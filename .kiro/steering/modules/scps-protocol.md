---
inclusion: fileMatch
fileMatchPattern: 'scps.*\.c|scps.*\.h'
---

# SCPS协议模块指南

## 核心文件
- **scps_np.c** - 网络协议处理
- **scps_*.c** - 其他SCPS协议相关实现
- **include/scps.h** - SCPS协议头文件

## 已知问题和解决方案

### LOG_LIMIT宏副作用
- **位置**：scps_np.c:476
- **问题**：宏参数中的表达式会多次求值
- **解决**：使用临时变量存储表达式结果

示例：
```c
// 错误写法
LOG_LIMIT(ppp_current_tx_len--, ...);

// 正确写法
int tx_len = ppp_current_tx_len--;
LOG_LIMIT(tx_len, ...);
```

## 注意事项
- 避免在宏参数中使用自增/自减操作
- 注意日志限制系统的三层结构
- 网络协议处理性能关键，修改需谨慎
