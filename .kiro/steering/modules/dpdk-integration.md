---
inclusion: fileMatch
fileMatchPattern: 'dpdk.*|.*dpdk.*\.c|.*dpdk.*\.h|dpdkinit.*'
---

# DPDK集成指南

## DPDK相关文件
- **include/dpdkinit.h** - DPDK初始化头文件
- **source/dpdkinit.o** - DPDK初始化对象文件

## 初始化流程
- 在gateway主程序中初始化
- 需要在mCoreInit()之后进行
- 失败会影响整个网络处理流程

## 构建支持
- 支持ARM64架构：arm64-armv8a-linuxapp-gcc
- 支持x86_64架构：x86_64-native-linuxapp-gcc

## 注意事项
- DPDK需要特定的系统配置（hugepages等）
- 可能需要root权限运行
- 版本兼容性需要注意
- 性能调优涉及CPU亲和性和内存配置
