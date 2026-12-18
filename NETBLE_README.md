# Marauder NetBLE — WiFi + BLE 双通信自动切换改造

分支：`web-ble-control`（基于上游 v1.21.2）

## 改了什么

新增 headless 板型 `MARAUDER_NETBLE`，面向 **ESP32-D0WD-V3 / 16MB Flash / 8MB PSRAM**：
- 去掉 TFT 屏幕依赖，控制界面搬到手机 App / 浏览器
- **BLE GATT 为主控制通道**（NimBLE 2.x），手机 App 直连
- **SoftAP + HTTP/SSE 为备用通道**，浏览器访问 `192.168.4.1`
- `LinkManager` 负责心跳判活、故障自动切换、命令去重、状态快照推送

## 通信策略（默认 BLE）

| 通道 | 定位 | 触发 |
|---|---|---|
| BLE GATT | 默认主通道，实战控制 | 常驻广播 `Marauder-BLE` |
| SoftAP HTTP | 备用/配置 | BLE 心跳超时 3.5s 自动接管 |

- 攻击/扫描会切换 WiFi 模式导致 SoftAP 掉线 —— 这正是默认走 BLE 的原因（BLE 不受 WiFi 模式影响）
- 切回 BLE 有 5s 滞回，避免来回抖动
- 命令带自增 `id`，重复/过期直接丢弃
- 非 active 通道只读（HTTP 返回 503）

## GATT 接口

Service `ABAB0001-1234-5678-9ABC-DEF012345678`
- `ABAB0002` CMD  — Write：下发 CLI 命令，支持 `{"id":N,"cmd":"scan"}` 或 `id|cmd`
- `ABAB0003` RESP — Notify：推送状态/AP列表/日志（JSON）
- `ABAB0004` STATUS — Read：设备状态快照

## 编译

- 固件：`.github/workflows/build_netble.yml` → `netble-firmware` artifact
- APK：`.github/workflows/build_apk.yml` → `netble-apk` artifact（targetSdk 35 / Android 15）

## 烧录（ESP32 16MB + PSRAM）

```
esptool.py --chip esp32 --port COM4 --baud 921600 write_flash -z \
  0x1000 bootloader.bin \
  0x8000 partitions.bin \
  0xe000 boot_app0.bin \
  0x10000 netble_firmware_*.bin
```

## 已知限制
- BLE 与板载 BLE spam 攻击共用 NimBLE 栈，同时跑需后续做互斥
- EAPOL/PMKID 抓包期间 BLE 连接事件可能周期性打断，建议后续加“静默模式”
- SoftAP 默认密码 `12345678`，正式使用建议改
