# PCAN GATT 蓝牙桥协议（P4CAN-Fusion）

固件端实现在 `p4_ble_bridge.h`。蓝牙外设在板子热点首次启动（满足网络许可条件）后自动开启，手机端无需连接 Wi-Fi 即可通过蓝牙调用板子本机全部 Web API，并可走独立通道刷写固件。

## 1. GATT 服务与特征

| 用途 | UUID | 属性 |
| --- | --- | --- |
| Service（服务） | `5043414e-0001-1000-8000-00805f9b34fb` | Primary Service |
| CMD（命令下发） | `5043414e-0002-1000-8000-00805f9b34fb` | Write / Write No Response |
| RSP（通知响应） | `5043414e-0003-1000-8000-00805f9b34fb` | Notify（需写 CCCD `0x2902` 开启订阅） |
| OTA（固件数据写入） | `5043414e-0004-1000-8000-00805f9b34fb` | Write |
| INFO（信息读取） | `5043414e-0005-1000-8000-00805f9b34fb` | Read |

建议连接后先请求更高 MTU（例如 Android `requestMtu(517)`）。CMD 命令以换行符 `\n` 结尾（UTF-8 文本）。

## 2. 基础文本命令

| 命令 | 响应示例 | 说明 |
| --- | --- | --- |
| `ping` | `ok pong` | 心跳测试 |
| `who` | `ok who name=... ver=... proto=1 mtu=... chunk=... api=1 ota=1` | 协议握手，App 用它确认连上的是支持本协议的固件 |
| `st` | 状态文本 | 查看桥接统计 |
| `set <key>=<0|1>` | `ok set ...` | 少量高频开关的快捷方式（底层调用本机 HTTP API，与网页端行为一致） |
| `reboot` | `ok reboot` | 重启板子 |

`set` 支持的快捷 key（全部映射到**基础固件原生接口**，没有任何外部附加接口）：

| key | 作用 | 实际调用的本机接口 |
| --- | --- | --- |
| `perm` | AP 强制远光权限开关 | `POST /api/lighting/update?apForcedHighBeam=0/1` |
| `ab` 或 `blink` | 自动转向灯开关 | `POST /api/blinkA/enable` 或 `/api/blinkA/disable` |
| `tlssc` | TLSSC 防重启总开关 | `POST /api/tlssc-nr/set?key=on&enabled=0/1` |
| `nag` | NAG 提醒抑制开关 | `POST /api/nag/update?enabled=0/1` |
| `ash` | SmartShift 自动换挡开关 | `POST /api/smartshift/update?enabled=0/1` |
| `preheat` | 电池/座舱预热菜单开关 | `POST /api/features/preheat?enabled=0/1` |

其他所有功能都通过下面的通用 HTTP-over-BLE 隧道完成。

## 3. HTTP-over-BLE 隧道

用于在蓝牙上透传网页端的所有 `/api/...` 请求：

### 请求方（App → 板子）

1. 发送起始行（无请求体时不带 `<bodyLen>`）：
   ```
   api <id> <METHOD> <path> [<bodyLen>]
   ```
   - `id`：正整数事务号（自增）。
   - `METHOD`：`GET` 或 `POST`。
   - `path`：以 `/` 开头的路径加查询参数（最长 512 字符）。
   - `bodyLen`：请求体字节数（最大 8192 字节）。
2. 若 `bodyLen > 0`：按多条命令分块发送请求体文本：
   ```
   apib <id> <chunk>
   ```
   - **分块必须按完整 Unicode 字符切分**（保证每个 `chunk` 的 UTF-8 字节拼起来严格等于原请求体字节流），且块内不能包含原始 `\r`/`\n` 字符。
   - 固件收满 `bodyLen` 字节后会**自动执行**请求，因此 `bodyLen > 0` 时客户端无需再发 `apie`（发了也只会返回一条无害的 `err api bad-txn`，可忽略）。
   - `apie <id>`：仅在异常兜底时用于触发未收满长度的结束。
   - `apic <id>`：取消进行中的请求。
3. 同一时间固件只处理一个隧道事务（重复并发请求会收到 `err api busy`）。因此 **App 端应串行发送 HTTP 事务**（本项目 Android `httpTxnLock`、iOS `httpSerialLock` 已保证这一点）。

### 响应方（板子 → App，通过 RSP Notify）

先收到一行头：
```
j <id> <httpCode> <bodyLen>\n
```
紧接着是严格 `bodyLen` 字节的原始响应体（二进制安全，通知包长受 MTU 限制，按字节流解析即可，注意别把正文里的换行误当行尾——只有不在 body 接收状态下才按行解析）。结束标记 `j <id> end\n` 可忽略。

## 4. 蓝牙 OTA 升级

走独立的 OTA 特征（UUID `…0004…`），与 HTTP 隧道互斥（OTA 期间 HTTP 隧道返回 `err api ota-active`）。

1. `ota begin size=<字节数> crc=<crc32小写hex>` → 返回 `ok ota begin ...` 或 `err ota ...`。CRC 使用标准 CRC-32（zlib/IEEE）。
2. 循环通过 OTA 特征写入二进制帧：
   - 前 4 字节：该分片在固件文件中的**绝对字节偏移**（uint32 小端）；
   - 后接最多 `min(480, mtu - 7)` 字节的固件数据。
   - 写入期间板子返回进度通知 `p ota <written> <total>`；若丢帧会返回 `err ota expect=<下一个期望偏移>`，客户端可据此修正偏移继续写。
3. 写完后发送文本命令 `ota done` → 板子校验 CRC32 与整包，成功后返回 `ok ota done` 并自动重启；失败发送 `ota abort` 中止。

> 客户端请只刷写与板载无线模块匹配的 **OTA `.bin`** 文件（首字节 `0xE9`），不要直接刷写 `FULLFLASH.merged.bin` 整包。App 内置了 `0xE9` 魔数检查。
