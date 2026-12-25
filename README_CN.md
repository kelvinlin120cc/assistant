# ESP-Mosaico 智能助理 - 小智

一款运行于 ESP-Mosaico 开发板上的语音数字人助理。点击话筒说话，板上的数字人头像即可通过真实的云端大模型与你对话，同时在屏幕上实时显示文字回复。同一套 GSP 场景既能在 PC 上运行，也能在 ESP-Mosaico 硬件上运行。

[English README](README.md)

## 1. 功能体验

### 首页

![首页](docs/images/home.png)

首页刻意保持简洁，只保留头像和开始对话所需的三个入口：

- **数字人头像** —— 屏幕中央的数字人形象。
- **配置（左下齿轮）** —— 进入 WiFi 状态、音量与 device code（设备码）页面。如果尚未配置 WiFi，点击齿轮会直接进入热点选择页面。
- **话筒（中下）** —— 点击启动对话。正在聆听/回复时图标变为橙色；对话中再次点击可随时打断当前对话（丢弃待播放的回复并中止本轮会话）。
- **对话（右下）** —— 打开实时对话文字页面。

在 WiFi 已连接且已完成 xiaozhi.me 激活之前，话筒与对话图标显示为灰色且不可点击。首页不显示状态文字、设备码或诊断信息。

### 设置页

- **返回（左上）** —— 回到首页。
- **网络卡片** —— 显示已连接的 SSID 与信号强度；点击可打开热点选择页切换网络。
- **音量卡片** —— 0–100% 音量滑条与静音按钮，配置保存在应用 NVS（`assist_cfg`）中。任意页面沿屏幕左侧 60 px 区域上下滑动也可调节音量（每 12 px 一档）。
- **激活卡片** —— 显示 6 位设备验证码及绑定状态（待激活 / 激活成功 / 获取失败 / 待联网），获取失败时提供 **重试** 按钮。

在热点选择页切换网络时：

- 选择曾经成功连接过的 SSID 时，会直接重用已保存的密码自动连接，无需再次输入；若该密码已被路由器修改而连接失败，下次选择该 SSID 会重新打开密码页让你输入新密码。
- 密码页点击 **OK** 后立即离开密码页并显示 **Connecting...**。
- 连接成功会直接返回设置页，刷新显示新的 SSID 与连接状态，不重启设备、不中断正在进行的语音会话。
- 密码错误时显示 **密码不正确，请重试**，保持 8 秒便于阅读。若从未联网的设备连续 3 次在屏幕上配网失败，会启动 SoftAP 兜底热点供手机配网。

### 实时对话页面

![实时对话](docs/images/chat.png)

点击对话图标进入实时文字页面：

- 你说的话经识别后显示在 **我** 下方。
- 小智的回复以流式方式出现在 **小智** 下方，中文或英文均可，与正在播放的语音内容一致。
- 页面打开期间文字会自动刷新，句子逐句实时呈现，无需手动操作。
- 底部话筒按钮与首页话筒共享同一个激活状态：第一次点击激活后保持双向对话，只有再次点击才去激活；回复结束（TTS stop）或短时无对话都不会自动关闭话筒。
- **返回** 回到首页；激活状态与正在进行的对话保持不变。

支持英文对话：识别出的英文以及中英文混排文字都能在对话页面中正确显示。

### 工作原理（简述）

- WiFi 账号密码通过公开的 `mosaico_shared_get()` API 从 Vibe Mode 的共享配置中读取；密钥不会写入源码、构建产物或日志。未配置 WiFi 时，可通过热点选择页面联网。
- 首次启动时，设备查询小智 OTA 接口（`https://api.tenclass.net/xiaozhi/ota/`），显示 6 位激活码，并等待你在 xiaozhi.me 上完成绑定。绑定后，云端会话在空闲期间保持存活。
- 控制消息（MCP JSON-RPC、listen/abort、TTS 状态）通过 MQTT/TLS 传输；音频走独立的加密 UDP 通道（AES-128-CTR），Opus 帧按服务端选择的采样率编码。已验证的协议细节见 [`PROTOCOL.md`](components/app_xiaozhi_client/PROTOCOL.md)。
- 应用状态（聆听 / 思考 / 说话 / 空闲）统一由 `app_assistant_state` 管理，头像与音频流程不会出现状态不一致。
- 触摸输入由应用独立任务直接轮询 CST9220 控制器，并通过 `esp_gsp_inject_touch()` 注入 GSP，避免 GSP 的中断式触摸读取在切换场景后停摆，保证设置页 **返回** 等按钮始终可用。

## 2. 固件烧录与设备配置

所有操作都在 ESP-Mosaico 工作区根目录下、通过 `python mosaico.py` 完成，设备由 Mosaico Gateway 托管。请勿直接使用 `idf.py flash`、`esptool` 写入命令或 ESP-Iris 的设备写入命令。

### 2.1 准备工作

- 一块 ESP-Mosaico 开发板（ESP32-S31），带屏幕、麦克风与扬声器。
- Python 3.10+、Git 2.28+，以及固定在指定提交 `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe` 的 ESP-IDF。
- 已检出本项目工作区并连接好设备；设备应交给 Gateway 托管，Gateway 占用期间不要直接打开 USB/串口。

### 2.2 空白或未验证设备的首次安装

先烧录基础固件 Vibe Mode（保留的维护固件）：

```sh
python mosaico.py recover
```

`recover` 会写入经过审核的基础固件并确认 Vibe Mode 就绪，但**不会**安装本应用。

### 2.3 在 Vibe Mode 中配置 WiFi

进入 Vibe Mode 的共享信息设置，填写并保存 `wifi_ssid` 与 `wifi_password`（密码留空表示开放网络）。应用启动时通过 `app_config_load_wifi()` 读取这些值；密码为空是合法的，缺少该键才表示未配置 WiFi。凭据保存在共享的 `sysmeta/shared` 中，不在本仓库内。

如果跳过这一步直接安装应用，点击首页的齿轮——未配置 WiFi 时会直接进入热点选择页。

### 2.4 安装 / 更新应用

首次安装，或分区表、外部资源发生变化时，使用 `system-update`（它会写入应用、分区表与资源镜像，同时保留固定的 Vibe Mode 前缀与 bootloader）：

```sh
python mosaico.py iris system-update --project projects/assistant
```

若已有构建好的固件包、无需重新构建，可进入项目目录执行（**不要**同时传 `--project` 与 `--bundle`）：

```sh
cd projects/assistant
python ../../mosaico.py iris system-update --bundle build/assistant-system-update.irisfw
```

如果仅应用代码变化，且分区表与资源同设备上完全一致，可使用更快的方式：

```sh
python mosaico.py iris app-update --project projects/assistant
```

若分区表不匹配，`app-update` 会拒绝并提示改用 `system-update`；请勿通过修改分区表来绕过该检查。如需构建 Iris UART 链路而非默认传输方式，参见 [项目指南](AGENTS.md) 与 `sdkconfig.*.defaults` overlay。

验收标准不只是上传成功：同一个 Device ID 需要完成 normal → Vibe Mode → normal（Boot ID 更新）、状态健康，并显示上述首页。如果更新后字节已写入但设备仍停留在 Vibe Mode，可重试已安装的应用：

```sh
python mosaico.py iris run-app --project projects/assistant
```

如果 Gateway 崩溃遗留了占用记录，可用以下命令清理：

```sh
python mosaico.py iris reconcile --device-id <Device-ID> --project projects/assistant
```

### 2.5 绑定设备到 xiaozhi.me

1. WiFi 连上后，设备查询小智 OTA 接口（`https://api.tenclass.net/xiaozhi/ota/`），并在设置页显示 **6 位激活码**（小智平台验证码）。
2. 在手机或电脑上打开 **xiaozhi.me**，登录并添加新设备，输入该 6 位激活码。设备会在激活码显示期间轮询最多十分钟；该码在设备被绑定前是稳定的，重启也不会失效。
3. 绑定成功后，OTA 响应不再携带激活码，设备进入正常联网运行状态。设置页显示已绑定状态，首页的话筒与对话图标随之变为可用状态。

### 2.6 日常使用

- 点击首页 **话筒** 开始说话；再次点击可打断当前回复并立即重新聆听。
- 点击 **对话** 可在交谈过程中查看实时文字。
- 点击 **齿轮** 查看 WiFi 状态、调节音量/静音以及查看设备码；未配置 WiFi 时会打开热点选择页。
- 沿屏幕左侧边缘上下滑动可调节音量。

### 组件说明

各职责由独立的 `app_*` 组件承担，`main` 只作为组合根：

- `components/app_config` —— 从 Vibe Mode 读取共享 WiFi/配置。
- `components/app_wifi_prov` —— 热点选择页与站点连接。
- `components/app_xiaozhi_client` —— OTA/激活、MQTT 控制、加密 UDP 音频（`PROTOCOL.md`）。
- `components/app_audio_bridge` —— ES8311 采集/播放与 Opus 编解码。
- `components/app_assistant_state` —— 当前状态的唯一数据源。
- `components/app_chat_log` —— 对话文字缓冲。
- `components/app_status_ui` —— GSP 首页、设置页与对话页。
- `components/app_display` —— BSP 到 GSP 的显示与触摸归属；向应用暴露 CST9220 句柄用于触摸桥接。

依赖方向为 `main -> app_* -> ESP-GSP/BSP`；任何应用组件都不依赖 `main` 或兄弟组件。每个组件的 README 都记录了其接口约定。
