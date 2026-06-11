# 项目总览

## 基本信息
- **项目名称**：SCPS Gateway
- **语言**：C
- **关键技术**：DPDK、多线程、网络协议栈、SCPS协议

## 目录结构
- **apps/** - 应用程序入口（gateway.c主程序）
- **source/** - 核心协议实现（SCPS协议栈）
- **include/** - 头文件
- **FP/** - 功能协议相关
- **utils/** - 工具程序
- **lib/** - 库文件
- **build/** - 构建输出
- **tcpdump/** - 网络抓包工具补丁

## 构建方式
- 使用 `make` 编译
- 支持 ARM64 和 x86_64 架构
- 依赖 DPDK 环境
- 构建目标：
  - apps/arm64-armv8a-linuxapp-gcc/gateway
  - apps/x86_64-native-linuxapp-gcc/gateway

## 运行环境
- Linux操作系统
- 需要DPDK运行时环境
- 可能需要root权限（DPDK特性）
