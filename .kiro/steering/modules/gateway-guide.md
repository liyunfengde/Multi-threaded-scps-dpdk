---
inclusion: fileMatch
fileMatchPattern: 'gateway\.c|apps/gateway.*'
---

# Gateway模块指南

## main()函数流程
1. **mCoreInit()** - 设置CPU亲和性
2. **DPDK初始化** - 初始化数据平面开发套件
3. **启动worker线程** - 多线程处理模型
4. **主循环** - 数据处理主循环

## 关键函数
- `mCoreInit()` - CPU亲和性设置，确保线程在指定CPU上运行
- 位置：gateway.c的main()函数中调用

## 运行要求
- 依赖DPDK环境
- 需要适当的系统权限（可能需要root）
- 需要正确配置CPU亲和性

## 注意事项
- 修改主循环逻辑时注意性能影响
- DPDK初始化失败会影响整个程序
- 日志系统已配置三层限制
