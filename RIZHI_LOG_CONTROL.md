# 日志控制说明 (RIZHI Log Control)

## 概述
为了减少运行时的日志输出，添加了 `RIZHI` 宏来控制部分详细日志的输出。

## 使用方法

### 默认编译（减少日志）
```bash
make
```
或
```bash
make RIZHI=0
```

### 启用详细日志
```bash
make RIZHI=1
```

## 受控制的日志

当 `RIZHI=0` 时，以下日志将被关闭：

1. **BBR带宽日志** (source/bbr.c)
   ```
   bbr->fbw = 1.576769 2.885420    3.900000
   ```

2. **RQTS映射日志** (source/multi_tp_legacy_bridge.c)
   ```
   RQTS_MAP: in=53001 out=53001 div_a=53000 div_b=53001 cfg_aif=53000 cfg_bif=53001 tls_aif=0 tls_bif=0 recv_tap=1 peer_tap=0
   ```

## 修改的文件

1. `source/Makefile` - 添加了 RIZHI 宏定义支持
2. `source/bbr.c` - 使用条件编译控制 bbr->fbw 日志
3. `source/multi_tp_legacy_bridge.c` - 使用条件编译控制 RQTS_MAP 日志

## 编译示例

```bash
# 清理之前的编译
make clean

# 编译（默认减少日志）
make RIZHI=0

# 或者编译（启用所有日志）
make RIZHI=1
```

## 注意事项

- 默认值为 `RIZHI=0`，即减少日志输出
- 修改 RIZHI 值后需要重新编译才能生效
- 其他日志输出不受影响
