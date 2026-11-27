# 灵境具身机器人控制服务端 (lljs_ctrl)

本项目是运行在边缘计算设备（RK3588、云迹 SC668s 等）上的机器人综合控制服务端。系统采用高度模块化的 C++ 架构，实现对多品牌机器人的底层运动控制、多协议网络通信（TCP/MQTT），并深度集成声网 (Agora) RTSA SDK，提供低延迟实时音视频推流与双向信令能力。

- **lljs_ctrl 当前版本**: V1.3.0
- **Lite3 运动主机协议**: V1.0.7（UDP、小端字节序；控制端口 43893，状态上报接收端口 43897）
- **音视频能力**: 720p/1080p H.264 硬编推流（MJPEG 摄像头经 MPP 硬解）+ 16kHz 双向对讲 + RTM/RTCM 双信令

---

## 1. 核心架构设计

系统采用**五维解耦**架构（网络层、信令桥接层、指令解析层、设备驱动层、音视频媒体层），支持多网络协议接入与多设备并发控制。

### 1.1 架构总览

```text
┌──────────────────────────────────────────────────────────────────────────────┐
│                         外部控制端 / 上位机 / 云端                            │
├──────────────────────────────────────────────────────────────────────────────┤
│   TCP Client          TCP Server          MQTT Client          Agora Web端   │
│   (外部服务器)        (本地监听)          (发布/订阅)          (浏览器)       │
│       │ JSON              │ JSON              │ JSON               │ RTC/RTM │
│       ▼                   ▼                   ▼                    ▼         │
└───────┬───────────────────┬───────────────────┬────────────────────┬────────┘
        │                   │                   │                    │
        ▼                   ▼                   ▼                    ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│                    RK3588 / SC668S / Ubuntu 20.04   lljs_ctrl                │
│                                                                              │
│  ┌────────────────────────────────────────────────────────────────────────┐  │
│  │                         网络通信与信令桥接层                           │  │
│  │  ┌───────────────┐   ┌───────────────┐   ┌──────────────────────────┐  │  │
│  │  │ Tcp Client    │   │ TcpServer     │   │ MQTT (Mosquitto)         │  │  │
│  │  │               │   │ listen :9000  │   │ Broker+Client listen:1883│  │  │
│  │  └───────┬───────┘   └───────┬───────┘   └──────────┬───────────────┘  │  │
│  │          │                   │                      │                  │  │
│  │  ┌───────┴───────────────────┴──────────────────────┴───────────────┐  │  │
│  │  │                        Agora Bridge                              │  │  │
│  │  │  (拦截 av_* 指令，转发 RTM/RTCM 数据，管理音视频生命周期)        │  │  │
│  │  └───────────────────────────────┬──────────────────────────────────┘  │  │
│  └──────────────────────────────────┼─────────────────────────────────────┘  │
│                                     │ 统一 JSON 指令                         │
│                                     ▼                                        │
│  ┌────────────────────────────────────────────────────────────────────────┐  │
│  │                     指令解析与分发中间层                               │  │
│  │  ┌─────────────────────┐        ┌───────────────────────────────────┐  │  │
│  │  │ InputAdapter        │        │          CmdTranslator            │  │  │
│  │  │ (统一解析 JSON/WASD)│───────►│ (设备路由、限幅、状态同步)        │  │  │
│  │  └─────────────────────┘        └────────────────┬──────────────────┘  │  │
│  └──────────────────────────────────────────────────┼─────────────────────┘  │
│                                                     │ 设备底层指令           │
│  ┌──────────────────────────────────────────────────┼─────────────────────┐  │
│  │                         设备适配层               ▼                     │  │
│  │       ┌────────────────────────┐       ┌────────────────────────────┐  │  │
│  │       │      Lite3Driver       │       │       Yunji Driver         │  │  │
│  │       │ UDP (V1.0.7 二进制)    │       │ TCP (JSON/URL)             │  │  │
│  │       └────────────────────────┘       └────────────────────────────┘  │  │
│  └────────────────────────────────────────────────────────────────────────┘  │
│                                                                              │
│  ┌────────────────────────────────────────────────────────────────────────┐  │
│  │                        音视频媒体层 (Agora)                            │  │
│  │  [V4L2 采集]──(YU12/NV12/YUYV/MJPEG)──►[MPP 硬编码]──(H.264)──┐        │  │
│  │        └─ YUYV 软转 / MJPEG 硬解 → NV12 ─┘                    ├─►[RTSA SDK]─►云端 │  │
│  │  [ALSA 采集]──(PCM 16k)───────────────────────────────────────┘        │  │
│  └────────────────────────────────────────────────────────────────────────┘  │
└──────────────────────┬─────────────────────────────────┬─────────────────────┘
                       │ UDP                             │ TCP
                       ▼                                 ▼
              ┌──────────────────────┐              ┌──────────────────────┐
              │       Lite3          │              │    Yunji 运动主机    │
              │    绝影运动主机      │              │  接收控制指令        │
              │  发送机器人状态      │              │  发送机器人状态      │
              └──────────┬───────────┘              └──────────────────────┘
                         │ UDP Telemetry (0901:RobotState/0902:JointAngle/0903:JointVel)
                         ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│                         lljs_ctrl 状态分发处理                               │
│                              状态解析 / 缓存                                 │
│                         ┌────────────┴────────────┐                          │
│                         ▼                         ▼                          │
│                    TCP Telemetry            MQTT PUB / Agora RTM             │
│                                               ▼                              │
│                                    device/telemetry                          │
└──────────────────────────────────────────────────────────────────────────────┘
```

### 1.2 统一指令处理链

无论是通过 TCP、MQTT 还是声网的 RTM 通道，所有外部控制指令最终都会统一进入同一套处理链路，确保业务行为一致。

```text
        TCP Server / TCP Client / MQTT (Broker+Client) / Agora RTM
                            │
                            ▼
                   ┌─────────────────┐
                   │   JSON Message  │
                   └────────┬────────┘
                            ▼
                   ┌─────────────────┐
                   │ AgoraBridge     │ ── 若为 av_* 指令，就地拦截并执行
                   └────────┬────────┘
                            ▼
                   ┌─────────────────┐
                   │ InputAdapter    │ (解析设备类型与动作)
                   └────────┬────────┘
                            ▼
                   ┌─────────────────┐
                   │ CmdTranslator   │ (多设备路由与限幅处理)
                   └────────┬────────┘
                            ▼
                      Device Manager
                       /          \
                      ▼            ▼
                Lite3Driver   SC668S Driver
```

### 1.3 核心架构特点

1. **四路网络并行**：TCP Client、TCP Server、MQTT、Agora RTM 可同时工作，互不干扰；
2. **Agora 双重身份**：信令通道（第四路网络接入，接收业务 JSON 和 `av_*` 指令）+ 媒体通道（独立运作的采集→硬编→推流管线）；
3. **底层状态回传**：机器人通过 UDP 上报的实时状态（0901/0902/0903），由系统统一切片，经 TCP、MQTT 和 Agora RTM 实时广播给所有连接的终端。

---

## 2. 工程结构

```text
ljjs_robot_control/
├── CMakeLists.txt                  # 主构建脚本 (LLJS_WITH_AGORA 开关)
├── Makefile                        # 快捷构建 (make AGORA=1)
├── README.md
├── config/
│   └── config.yaml                 # 全量 YAML 配置文件模板
├── docs/
│   ├── AGORA_INTEGRATION.md        # Agora 集成方案与验证记录
│   └── DEPLOY.md                   # 部署说明
├── scripts/
│   ├── prepare_agora_env.sh        # 准备 Agora/MPP 编译环境 (从板端拷贝 SDK)
│   ├── build.sh                    # 编译脚本 (CMake, 默认 arm+Agora → build-arm/)
│   ├── deploy.sh                   # 打包产物并部署到板端 (scp)
│   └── run.sh                      # 板端运行脚本 (库路径+配置校验+日志落盘)
├── include/
│   └── mosquitto.h                 # Mosquitto 头文件
├── lib/                            # 第三方动态库（按架构划分）
│   └── aarch64/
│        ├── libmosquitto.so
│        └── libagora-rtc-sdk.so
├── bin/
│   └── mosquitto                   # 官方 Mosquitto Broker 可执行文件
├── third_party/                    # 第三方依赖头文件（按需拷入）
│   ├── agora_sdk/                  # 声网 RTSA SDK (含 RTM 1.x)
│   ├── alsa/                       # ALSA 音频头文件
│   └── rockchip_mpp/               # RK MPP 硬编/硬解头文件
├── src/
│   ├── main.cpp                    # 程序入口，管理生命周期
│   ├── keyboard_control.h/.cpp     # 应用控制层 (Tab切换设备+双设备HUD)
│   ├── network/                    # ── 网络通信层 ──
│   │   ├── tcp_client.h/.cpp       # 云迹设备 TCP 客户端
│   │   ├── tcp_server.h/.cpp       # 外部控制端接入 TCP Server
│   │   ├── tcp_control_client.h/.cpp # 本机作为客户端连接外部控制端
│   │   ├── mqtt_client.h/.cpp      # libmosquitto MQTT Client
│   │   └── mqtt_broker.h/.cpp      # 官方 Mosquitto Broker 进程管理
│   ├── control/                    # ── 指令解析中间层 ──
│   │   ├── input_adapter.h/.cpp    # 输入适配器 (WASD+JSON)
│   │   └── cmd_translator.h/.cpp   # 指令翻译引擎 (多设备管理)
│   ├── device/                     # ── 负责具体机器人协议 ──
│   │   ├── device_driver.h         # 设备适配层抽象接口
│   │   ├── yunji_driver.h/.cpp     # 云迹机器人驱动
│   │   └── lite3_driver.h/.cpp     # 云深处 Lite3 驱动
│   ├── agora/                      # ── Agora 音视频对讲 ──
│   │   ├── agora_service.h/.cpp    # 核心生命周期与媒体管线
│   │   ├── agora_bridge.h/.cpp     # av_* 指令拦截与遥测转发
│   │   ├── v4l2_capture.h/.cpp     # UVC 摄像头采集 (YU12/NV12/YUYV/MJPEG 协商)
│   │   ├── yuyv_convert.h/.cpp     # YUYV→NV12 软件转换
│   │   ├── mpp_mjpeg_decoder.h/.cpp # MJPEG→NV12 MPP 硬解 (720p/1080p 摄像头)
│   │   ├── mpp_encoder.h/.cpp      # RK MPP H.264 硬编
│   │   ├── alsa_capture.h/.cpp     # ALSA 麦克风采集
│   │   ├── alsa_player.h/.cpp      # ALSA 下行对讲播放
│   │   ├── av_pacer.h              # 视频发送节拍器
│   │   └── av_source.h             # 媒体源抽象接口
│   ├── config/                     # ── 配置管理 ──
│   │   ├── yaml_config.h/.cpp      # YAML 解析器与结构体
│   │   └── config.h                # 编译期协议常量 (Lite3 指令码)
│   └── util/                       # ── 工具库 ──
│       ├── log.h / log.cpp         # 日志模块
│       └── json.h / json.cpp       # JSON 解析器
└── test/
    ├── AGORA_WATCH_GUIDE.md        # Agora 音视频观看与对讲指引 (操作员侧)
    ├── web_demo_h264.html          # Web 拉流+双向对讲+音视频统计测试页
    ├── test_client.py              # TCP Server 测试客户端 (仪表盘/键盘控制)
    ├── test_external_server.py     # TCP Client 模拟外部控制端
    ├── test_mqtt_publish.py        # MQTT 指令测试发布器 (纯标准库)
    ├── test_rtm_cmd.py             # RTM 信令联调工具 (封装 hello_rtm)
    ├── test_rtcm_cmd.py            # RTCM 低延迟信令联调 (封装 hello_rtcm)
    └── agora_ab/                   # Agora 最小 A/B 排障验证工具 (独立 CMake)
```

> **构建依赖**：`third_party/agora_sdk`（声网 SDK）、`third_party/alsa`、`third_party/rockchip_mpp`，
> 由 `scripts/prepare_agora_env.sh` 从板端/官方包准备；Mosquitto 依赖见 `lib/README_MOSQUITTO.md`。

---

## 3. 核心模块说明

**device/ (设备驱动层)**

| 模块 | 说明 |
|------|------|
| IDeviceDriver | 统一抽象接口，屏蔽不同厂商机器人的硬件差异 |
| Lite3Driver | 云深处四足机器狗驱动，基于 UDP 二进制指令码，内置 20ms 心跳保活和状态接收多线程 |
| YunjiDriver | 云迹服务机器人驱动，基于 TCP URL 字符串指令 |

**control/ (指令翻译层)**

| 模块 | 说明 |
|------|------|
| InputAdapter | 将外部输入的文本、单字符（WASD）或 JSON 解析为统一的 InputCommand |
| CmdTranslator | 多设备管理器，根据指令目标动态分发给对应的设备驱动；包含 WASD 速度积分逻辑 |

**network/ (网络通信层)**

| 模块 | 说明 |
|------|------|
| TcpServer | 监听外部控制端连接，支持多客户端并发接入 |
| TcpControlClient | 作为客户端连接外部中心服务器，断线自动重连 |
| MqttClient / MqttBroker | 接入外部 MQTT 或自带内置 Mosquitto 进程，统一通过 `device/command/#` 和 `device/telemetry` 收发业务 |

**agora/ (音视频与信令层)**

| 模块 | 说明 |
|------|------|
| AgoraService | 封装声网 RTSA 生命周期，管理 V4L2 采集 + MPP 编解码 + ALSA 音频，处理 SDK 关键帧请求、带宽自适应等回调 |
| AgoraBridge | 拦截并处理 `av_*` 专属指令（入会、开关视频等），同时转发业务遥测至 RTM/RTCM 通道 |
| 视频管线 | 自动适配 V4L2 格式：YU12/NV12 零转换直编；YUYV 软件转 NV12；MJPEG 经 MPP 硬解转 NV12（支持 720p/1080p）。协商规则：优先 YUV420 裸格式，YUYV 与 MJPEG 按可达分辨率与请求的匹配度竞争（详见 `docs/AGORA_INTEGRATION.md` 第 8 节）。随后送 RK3588 MPP 硬编码输出 H.264，支持动态码率调整与强制 I 帧 |
| 音频管线 | ALSA 采集 16kHz/单声道 PCM，交由声网 SDK 内置 Opus 编码推流；下行对讲内置环形缓冲消除网络抖动 |

---

## 4. 支持设备

| 设备 | 厂家 | 通信方式 | 默认地址 | 特点 |
|------|------|---------|---------|------|
| SC668s | 云迹 | TCP (URL指令+JSON返回) | 192.168.10.10:31001 | 导航/遥控/急停/状态订阅 |
| Lite3 | 云深处 | UDP (二进制指令码) | 192.168.1.120:43893 | 模式切换/离散移动/特殊动作/20ms心跳 |

### 4.1 设备感知按键映射

**通用按键（两个设备一致）**

| 键 | 云迹 SC668s | Lite3 |
|----|------------|-------|
| W | 前进 (速度递增) | 前进 (离散动作) |
| S | 后退 (速度递减) | 后退 (离散动作) |
| Space | 停止 | 停止 |
| H | 帮助 | 帮助 |
| Q | 退出 | 退出 |
| Tab | 切换设备 | 切换设备 |

**Lite3 专用按键（激活 Lite3 时）**

| 键 | 功能 | 指令码 |
|----|------|--------|
| A / D | 左平移 / 右平移 | voice 5 / 6 |
| Z | 站立模式 | 0x21010202 |
| 2 | 软急停 | 0x21020C0E |
| Y | 移动模式 | 0x21010D06 |
| U | 原地模式 | 0x21010D05 |
| X | 自主模式 | 0x21010C03（响应感知主机速度指令） |
| C | 手动模式 | 0x21010C02（响应手柄速度指令） |
| G | 打招呼 | 0x21010507 |
| J | 跳 | 0x2101050B |
| 1 | 扭身体 | 0x21010204 |
| N | 左转90° | voice 13 |
| E | 右转90° | voice 14 |
| R | 后转180° | voice 15 |
| F | 停止 (同空格) | voice 7 |

---

## 5. JSON 协议与操作指令全集

外部控制端可通过任意网络通道（TCP / MQTT / Agora RTM）下发以下 JSON 指令。若未填写 `device` 字段，默认发往当前"激活设备"；指定 `"device":"lite3"` 或 `"device":"yunji"` 可强制发往特定设备；指定 `"device":"all"` 发往所有已连接设备。

### 5.1 标准注册报文

```json
{"cmd":"register","edgeId":"edge-1","robotId":"lite3-1","device":"lite3"}
```

### 5.2 通用控制与设备切换

```json
{"cmd":"switch_device"}
```

### 5.3 云深处 (Lite3) 专属指令

**模式切换**（stand:站立, move:移动, inplace:原地, auto:自主, manual:手动）:

```json
{"cmd":"mode","mode":"stand","device":"lite3"}
```

**软急停**:

```json
{"cmd":"estop","flag":true,"device":"lite3"}
```

**离散动作控制**（底层通过语音指令码实现）:

```json
{"cmd":"action","action":"forward","device":"lite3"}       // 前进
{"cmd":"action","action":"backward","device":"lite3"}      // 后退
{"cmd":"action","action":"strafe_left","device":"lite3"}   // 左平移
{"cmd":"action","action":"strafe_right","device":"lite3"}  // 右平移
{"cmd":"action","action":"stop","device":"lite3"}          // 停止
{"cmd":"action","action":"greet","device":"lite3"}         // 打招呼
{"cmd":"action","action":"jump","device":"lite3"}          // 跳跃
{"cmd":"action","action":"twist","device":"lite3"}         // 扭身体
{"cmd":"action","action":"turn_left_90","device":"lite3"}  // 左转90度
{"cmd":"action","action":"turn_right_90","device":"lite3"} // 右转90度
{"cmd":"action","action":"turn_180","device":"lite3"}      // 后转180度
```

**轴连续控制**（支持 20Hz 持续发送，死区外生效）:

`value` 取值范围 [-32767, 32767]；死区内视为 0，机器人停止移动；正负决定速度方向。

```json
{"cmd":"axis","axis":"x","value":30000,"device":"lite3"}     // 前后平移 (正前负后, 死区±6553)
{"cmd":"axis","axis":"y","value":20000,"device":"lite3"}     // 左右平移 (正右负左, 死区±12553)
{"cmd":"axis","axis":"yaw","value":10000,"device":"lite3"}   // 左右旋转 (正右转负左转, 死区±9553)
{"cmd":"axis","axis":"height","value":1000,"device":"lite3"} // 身体高度 (仅原地模式, 死区±20000, 正值抬高)
```

> 注意：轴指令由 Lite3Driver 独立线程以 **50ms / 20Hz** 周期持续发送当前轴值；停止/急停时清零轴值并停止发送。

**步态切换**:

```json
{"cmd":"gait","gait":"low","device":"lite3"}       // 慢速
{"cmd":"gait","gait":"medium","device":"lite3"}    // 中速
{"cmd":"gait","gait":"high","device":"lite3"}      // 高速
{"cmd":"gait","gait":"crawl","device":"lite3"}     // 爬行
{"cmd":"gait","gait":"grip","device":"lite3"}      // 抓地
{"cmd":"gait","gait":"general","device":"lite3"}   // 通用
{"cmd":"gait","gait":"high_step","device":"lite3"} // 高抬腿
```

**自主模式速度控制**（范围: vx[-1,1] m/s, vy[-0.5,0.5] m/s, yaw[-1.5,1.5] rad/s）:

```json
{"cmd":"velocity","vx":0.3,"vy":0.0,"yaw":0.1,"device":"lite3"}
```

> 注意：速度指令要求机器人处于自主模式（测试工具在速度测试前会自动发送 `mode=auto`）。

**高级动作**:

```json
{"cmd":"continuous_motion","enabled":true,"device":"lite3"}  // 持续运动 (未受指令时原地踏步)
{"cmd":"save_data","device":"lite3"}                         // ⚠️ 保存故障数据并关闭运动程序 (高风险)
```

> 注意：`save_data` 为高风险指令，会清零电机力矩并关闭运动程序；测试工具默认要求输入 `YES` 二次确认。

### 5.4 声网 (Agora) 音视频专属指令

```json
{"cmd":"av_join","channel":"testChannel","uid":1001,"token":"你的Token(可选)"}
{"cmd":"av_leave"}
{"cmd":"av_video","enabled":true}    // 开/关视频推流
{"cmd":"av_audio","enabled":true}    // 开/关麦克风推流
{"cmd":"av_listen","enabled":true}   // 开/关下行对讲播放
{"cmd":"av_status"}                  // 状态查询 (回执经 RTCM/RTM 推回)
```

> `rtsa.auto_join: true` 时启动即自动入频推流，无需发送 `av_join`。

---

## 6. MQTT 通信

### 6.1 MQTT 角色

`lljs_ctrl` 支持两个独立的 MQTT 角色：

1. **MQTT Broker / Server**：由 `MqttBroker` 管理官方 Mosquitto Broker 进程，允许其它 MQTT Client 连接、PUB、SUB；
2. **MQTT Client**：由 `MqttClient` 使用官方 `libmosquitto.so` 连接 Broker，支持 SUB / PUB / 自动重连。

当 `mqtt.broker_enabled=true` 时，即使 `mqtt.client_enabled=false`，`lljs_ctrl` 仍会自动建立内部 MQTT Client 连接本机 Broker，用于接收其它客户端发送的控制 JSON。

### 6.2 Topic 设计

MQTT Topic 统一由 `src/network/mqtt_client.cpp` 管理（不在配置文件中配置），所有业务 Topic 均以 `device/` 开头：

```text
SUB: device/command/#     多级通配订阅过滤器
PUB: device/telemetry     遥测发布
```

`device/command/#` 可接收以下扩展层级：

```text
device/command
device/command/lite3
device/command/lite3/axis
device/command/lite3/gait
device/command/yunji
```

### 6.3 MQTT 控制消息

向 `device/command` PUB 与 TCP 完全相同的 JSON：

```bash
python3 test/test_mqtt_publish.py 127.0.0.1 1883 device/command '{"cmd":"mode","mode":"stand","device":"lite3"}'
```

收到 `device/command/#` 下任意 Topic 的 JSON 消息后，统一进入现有指令处理链（含 `av_*` 指令）。后续如需增加其它 Topic，可在 `MqttClient` 中增加独立订阅过滤器，不需要修改配置文件。

### 6.4 MQTT Telemetry

Lite3 的 `0x0901/0x0902/0x0903` 最新状态由 lljs_ctrl 发布到 `device/telemetry`，其它 MQTT Client 订阅该 Topic 即可获取机器人状态。

---

## 7. Lite3 状态接收

Lite3Driver 接收运动主机 UDP 上报：

```text
UDP 43897
   │
   ├── 0x0901 → RobotStateUpload (基本状态/步态/运动/电量/RPY/位置/速度/超声波)
   ├── 0x0902 → 12 个 joint_angle
   └── 0x0903 → 12 个 joint_vel
```

驱动内部保存最新 `Lite3State` 快照。

### TCP Telemetry

为了让远程测试工具观察状态，`lljs_ctrl` 每 **200ms** 向 TCP 对端发送最新快照：

```json
{"cmd":"telemetry","device":"lite3","code":"0x0901", ...}
{"cmd":"telemetry","device":"lite3","code":"0x0902", ...}
{"cmd":"telemetry","device":"lite3","code":"0x0903", ...}
```

这不是修改 Lite3 原始协议，而是本项目 TCP 测试/监控层的转发。

---

## 8. 配置说明

所有运行时参数通过 YAML 配置文件设定，模板见 `config/config.yaml`。关键段落摘录（完整字段及注释以模板为准）：

```yaml
# ── 全局配置 ──
device: lite3            # 连接设备: yunji / lite3 / both
log_level: info

# ── 外部控制端网络通道 (可同时开启) ──
network:
  mode: client           # 兼容旧配置，建议使用下方独立开关
  server_enabled: false  # 本机 TCP Server
  client_enabled: true   # 本机 TCP Client 主动连接
  mqtt_enabled: false    # MQTT 通道

# ── TCP Server / Client ──
server:
  bind: "0.0.0.0"
  port: 9000
client:
  server_ip: "175.24.177.82"
  server_port: 20001
  reconnect_interval_ms: 5000
  edge_id: "edge-1"
  robot_id: "lite3-1"

# ── 声网 (Agora) 音视频集成 ──
agora:
  enabled: true                # ★ 总开关
  app_id: "your_app_id"        # App ID（RTM 报 err=101 时先核对此项与 RTM 服务开通状态）
  area_code: "CN"              # CN / GLOB / NA / EU / AS / JP
  log_level: 5                 # -1(关), 4(ERROR), 5(WARNING), 7(INFO, 排障期)

  rtm:                         # RTM 信令（启动即常驻登录，指令通道入口）
    uid: "robot-1"
    mode: "both"               # peer / channel / both
    channel: "testChannel"
    operator_uid: "operator-1"
    ack_enabled: true          # av_* 指令执行结果回执

  rtsa:                        # RTSA 音视频通道（av_join/av_leave 控制）
    channel: "testChannel"
    uid: 1001
    rtcm_signaling: true       # 入频后启用 RTCM 低延迟信令路径
    auto_join: true            # 启动即入频推流
    subscribe: false

  video:                       # V4L2 + RK3588 MPP
    device: "/dev/video21"     # UVC 设备节点
    mode: "h264"               # h264: YUV/MJPEG→MPP硬编（默认）; yuv: YU12直传SDK
    width: 1280                # 720p; MJPEG 摄像头可上 1920x1080
    height: 720
    fps: 25                    # 建议 30（与摄像头档位对齐, 避免驱动取整）
    bitrate_kbps: 1000         # 720p 建议 1500-2000; 1080p 建议 2500-3000
    gop: 30                    # 建议≈帧率（约1s一个IDR）; Web入会时SDK会主动请求关键帧

  audio:                       # ALSA 双向对讲
    device_in: "default"       # ★ 板端推荐 "default"(经 /etc/asound.conf dsnoop 共享层);
                               #   直接写 plughw:N,0 会独占声卡, 与其他进程冲突且 USB 卡号易漂移
    device_out: "default"
    sample_rate: 16000
    channels: 1
    frame_ms: 20               # SDK 内置 Opus 编码
    listen: true               # 启动即开启下行对讲
```

> 配置文件格式校验：`./lljs_ctrl --check-config -c config/config.yaml`；
> 查看最终生效配置：`./lljs_ctrl --dump-config -c config/config.yaml`。

---

## 9. 编译构建

### 9.1 环境依赖

- 操作系统：Linux（推荐 Ubuntu 20.04/22.04）
- 编译工具：CMake ≥ 3.10, GCC/G++（支持 C++14）
- 第三方库：`libasound2-dev`（ALSA）、`libmosquitto-dev`（MQTT）、声网 RTSA SDK（`libagora-rtc-sdk.so`）、瑞芯微 MPP 库（RK3588）
- 交叉编译：`aarch64-linux-gnu-gcc`（`sudo apt install gcc-aarch64-linux-gnu`）

首次编译前执行环境准备脚本（从板端拷贝声网 SDK / ALSA / MPP 头文件与库到 `third_party/`）：

```bash
./scripts/prepare_agora_env.sh <板端IP> [root]
```

### 9.2 推荐方式：scripts/build.sh（与部署脚本闭环）

```bash
./scripts/build.sh        # 默认: arm 交叉编译 + Agora 集成 → build-arm/lljs_ctrl (配合 deploy.sh)
./scripts/build.sh x86    # 本机 x86 编译 (不含 Agora, 用于配置/指令逻辑测试) → build/lljs_ctrl
```

脚本内置前置检查（third_party 依赖、交叉编译器），缺失时给出修复指引。

### 9.3 CMake 手动构建

```bash
# ARM64 (板端, 实际部署使用)
cmake -S . -B build-arm -DBUILD_PLATFORM=arm -DLLJS_WITH_AGORA=ON
cmake --build build-arm -j$(nproc)

# x86_64 (PC, 配置/逻辑测试)
cmake -S . -B build -DBUILD_PLATFORM=x86
cmake --build build -j$(nproc)
```

> 注意：开启 Agora 需显式传入 `-DLLJS_WITH_AGORA=ON`，并确保 `third_party/` 下已准备好对应的头文件和库。

### 9.4 Makefile（快捷方式）

```bash
make help                 # 查看支持的指令
make                      # 默认纯控制端编译 (x86)
make PLATFORM=arm         # ARM 架构编译纯控制端
make AGORA=1              # 含声网音视频完整版 (x86)
make PLATFORM=arm AGORA=1 # 含声网音视频完整版 (ARM)
make check-all            # 编译检查 + Python 语法检查
make clean                # 清理产物
```

---

## 10. 部署与运行

### 10.1 部署到板端

```bash
./scripts/deploy.sh root@<板端IP>          # 默认部署到 /opt/lljs
./scripts/deploy.sh root@<板端IP> /opt/lljs
```

自动打包 `build-arm/lljs_ctrl` + `config/config.yaml`（板端已有则不覆盖）+ 随包动态库（声网 SDK / mosquitto / openssl / alsa / mpp）并 scp 到板端。

### 10.2 板端启动

```bash
./scripts/run.sh                          # 自动配置库路径 + 默认配置搜索
./scripts/run.sh config/config.yaml       # 指定配置 (启动前自动 --check-config 校验)
./scripts/run.sh config/config.yaml /tmp/lljs.log   # 额外落盘日志 (终端+文件)
```

或直接执行：

```bash
./lljs_ctrl -c config/config.yaml
./lljs_ctrl --check-config -c config/config.yaml    # 仅校验配置
./lljs_ctrl --dump-config -c config/config.yaml     # 查看最终生效配置
```

不指定 `-c` 时按以下顺序搜索默认配置：`./config.yaml` → `./config/config.yaml` → `/etc/lljs_ctrl/config.yaml`。

命令行参数：

```text
-c,  --config <file>       YAML 配置文件路径
     --check-config        校验配置后退出（配合 -c）
     --dump-config         输出最终生效配置后退出（配合 -c）
-V,  --version             显示版本
-h,  --help                显示帮助
```

> 日志仅输出到终端（stderr），systemd 部署时用 `journalctl -u <服务名> -f` 查看；前台运行建议用 `run.sh` 的日志落盘参数。

---

## 11. Python / Web 测试工具

### 11.1 Web 拉流与双向对讲（浏览器）

用 Chrome/Edge 打开 `test/web_demo_h264.html`（已预填 App ID 与频道 `testChannel`），点击「加入」即可验证视频画面、语音对讲，并通过「监测音视频统计」实时查看收码率/帧率/分辨率/丢帧。详细操作见 `test/AGORA_WATCH_GUIDE.md`。

### 11.2 RTM / RTCM 信令联调（PC 端）

```bash
# RTM (无需入频道, 机器人启动后即常驻可用)
python3 test/test_rtm_cmd.py -i <APP_ID> -p robot-1 --cmd '{"cmd":"status"}'

# RTCM (低延迟, 需机器人已入频)
python3 test/test_rtcm_cmd.py -i <APP_ID> -c testChannel -u 2001 --cmd '{"cmd":"av_status"}'
```

### 11.3 test_client.py（连接 lljs_ctrl 的 TCP Server）

```bash
python3 test/test_client.py <板端IP> 9000
python3 test/test_client.py <板端IP> 9000 --dashboard   # 直入仪表盘
python3 test/test_client.py <板端IP> 9000 --keyboard    # 直入键盘控制
python3 test/test_client.py <板端IP> 9000 --suite       # 自动测试
```

菜单包含：轴指令 / 步态切换 / 保存数据 / 持续运动 / 速度指令 / 接收信息 / 全部测试 / 仪表盘 / 键盘实时控制。

### 11.4 test_external_server.py（模拟外部控制端 Server）

配合 `network.client_enabled: true`，先启动本工具再启动 lljs_ctrl：

```bash
python3 test/test_external_server.py 0.0.0.0 9000
```

服务端显示客户端注册信息（edgeId / robotId / device），并实时打印 0901/0902/0903 遥测。支持 `--dashboard` / `--keyboard` / `--suite`，用法与 test_client.py 一致。

### 11.5 test_mqtt_publish.py（MQTT 指令发布器）

纯标准库实现，无需 paho-mqtt：

```bash
python3 test/test_mqtt_publish.py 127.0.0.1 1883 device/command '{"cmd":"status"}'
```

---

## 12. 实时仪表盘

```bash
python3 test/test_client.py 127.0.0.1 9000 --dashboard
python3 test/test_external_server.py 127.0.0.1 9000 --dashboard
```

仪表盘固定刷新显示：TCP/LISTEN 连接状态、0901/0902/0903 接收频率与总包数、机器人基本/步态/运动状态、电量、RPY / RPY velocity、位置 / 世界系速度 / 机体系速度、超声波、12 个关节角度、12 个关节速度。按 `Q` 或 `ESC` 退出。

---

## 13. 键盘实时控制

键盘模式直接通过 TCP JSON 控制 Lite3 的自主速度：

```bash
python3 test/test_client.py <板端IP> 9000 --keyboard
```

| 键 | 功能 |
|----|------|
| W / S | 前进 / 后退 |
| A / D | 左平移 / 右平移 |
| J / L | 左旋 / 右旋 |
| SPACE | 立即停止 |
| X | 切换自主模式 |
| Z | 停止速度并站立 |
| Q / ESC | 停止并退出 |

默认速度：vx=±0.30 m/s, vy=±0.20 m/s, yaw=±0.50 rad/s。

**Watchdog 机制**：Linux 终端无法可靠提供物理 key-up 事件，测试程序采用"按键事件刷新 + 50ms 周期发送 + 250ms 无按键自动回零"策略，避免终端失焦或按键重复停止后机器人保持最后速度。

> ⚠️ **实机测试必须确认机器人周围安全、具备急停条件。** 键盘模式只用于联调，不应替代正式安全控制系统。

---

## 14. 自动测试

```bash
python3 test/test_client.py <板端IP> 9000 --suite
python3 test/test_external_server.py 0.0.0.0 9000 --suite
```

自动执行：步态 → 持续运动 → 接收信息 → 轴指令 → 速度指令 → 保存数据。涉及机器人运动的测试要求输入 `YES` 确认，`save_data` 单独要求确认。

---

## 15. 常用命令速查

### TCP 单条指令测试

```bash
echo '{"cmd":"mode","mode":"auto","device":"lite3"}'   | nc <HOST_IP> 9000
echo '{"cmd":"gait","gait":"medium","device":"lite3"}' | nc <HOST_IP> 9000
echo '{"cmd":"velocity","vx":0.2,"vy":0,"yaw":0,"device":"lite3"}' | nc <HOST_IP> 9000
echo '{"cmd":"velocity","vx":0,"vy":0,"yaw":0,"device":"lite3"}'   | nc <HOST_IP> 9000
echo '{"cmd":"switch_device"}' | nc <HOST_IP> 9000
```

### TCP Client 模式说明

本机启动后主动连接外部 Server；首次连接失败、运行中断线均自动重连。外部 Server 发送协议与 TCP Server 接收协议一致：**每行一条指令**，支持单字符与 JSON。

---

## 16. 实机联调建议

建议按以下顺序进行：

```text
1. make check-all (或 ./scripts/build.sh 编译通过)
        ↓
2. 检查 Lite3 UDP 43893 / 43897 网络连通
        ↓
3. 启动 lljs_ctrl (./scripts/run.sh, 观察启动日志)
        ↓
4. 先确认 0901/0902/0903 是否有数据
        ↓
5. 进入实时仪表盘
        ↓
6. 测试步态 / 模式
        ↓
7. 小速度测试 velocity
        ↓
8. 测试轴指令
        ↓
9. 最后再测试保存数据
```

**状态链路确认**：`Lite3 → UDP 43897 → Lite3Driver → TCP telemetry → test_client`。若仪表盘显示 0901/0902/0903 均约 5Hz，说明 TCP Telemetry 快照转发正常（这是项目层每 200ms 的快照发送频率，不代表 Lite3 原始 UDP 上报频率）。

---

## 17. Agora 常见问题（排障速查）

| 现象 | 排查 |
|------|------|
| RTM 登录报 **err=101** | **App ID 无效或项目未开通 RTM 服务**——到声网控制台核实 App ID 并确认 RTM 已启用（与 RTC 分开开通）。注意 err=101 ≠ 110 |
| RTM 登录报 err=110 | 项目启用 Token 鉴权但 `rtm.token` 未填/过期（与 RTSA Token 不可混用） |
| Token 报错 109/110 | 填入 `rtsa.token` / `rtm.token`（两者不可混用） |
| Web 加入频道看不到画面 | 确认 `av_status` state=IN_CHANNEL 且 video_enabled=true；核对频道名/App ID；看板端启动日志 `[v4l2] 已打开 ...` 行确认摄像头协商结果 |
| 画面模糊/卡顿 | 用 web_demo「监测音视频统计」看收码率与帧率；收码率远低于 `bitrate_kbps` 多为上行带宽不足（SDK 自动降码率） |
| 音频冲突/设备打不开 | 板端 `device_in/device_out` 用 `"default"`（经 `/etc/asound.conf` dsnoop 共享层），不要写 `plughw:N,0` 独占声卡；USB 卡号会漂移 |
| 退出时 core dumped | RTSA SDK 退出阶段已知问题（`terminate called without an active exception`），不影响运行期功能 |

---

## 18. 设计要点与注意事项

| 设计 | 说明 |
|------|------|
| 双设备兼容 | 云迹 (TCP) + Lite3 (UDP) 同时连接，统一管理 |
| 设备感知按键 | 同一按键根据激活设备映射为不同指令 |
| Tab 切换 | 终端按 Tab 快速切换激活设备 |
| JSON 设备指定 | 远程指令可通过 `device` 字段指定目标设备 |
| 四路网络并行 | TCP Client/Server、MQTT、Agora RTM 同时工作，统一指令链 |
| 三层分离 | 网络通信、指令解析、设备驱动完全解耦 |
| 多厂家接口 | IDeviceDriver 抽象接口，新增厂家只需实现接口 |
| Lite3 心跳 | 内置 20ms 心跳线程，保持控制权 |
| 视频格式自适应 | YU12/NV12 直编、YUYV 软转、MJPEG 硬解，按分辨率匹配度自动协商 |
| 音频设备共享 | 板端走 ALSA default + dsnoop/dmix 共享层，多进程共存 |

**注意事项**：

1. Lite3 原始 UDP 协议使用小端字节序；控制端口默认 `43893`，状态接收端口默认 `43897`；
2. 轴指令需要持续发送，驱动内部使用 20Hz 发送循环；
3. 速度指令的范围必须符合 V1.0.7，且速度控制前应进入自主模式；
4. `save_data` 是高风险指令，可能关闭运动程序，实机慎用；
5. 键盘控制具备 250ms watchdog，但仍必须准备硬件/现场急停；
6. TCP Telemetry 是本项目增加的监控通道，不改变 Lite3 UDP 原始协议；
7. 不要把 `test/test_external_server.py` 暴露到不可信公网环境；
8. MQTT `broker_allow_anonymous: true` + `broker_bind: 0.0.0.0` 时，任何能访问 1883 端口的客户端都可控制机器人——一体机部署务必确保 1883 仅内网可达或开启鉴权；
9. 板端时区未对齐会干扰日志排障，部署时执行 `timedatectl set-timezone Asia/Shanghai`。
