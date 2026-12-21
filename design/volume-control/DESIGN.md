# 音量控制方案 · 设置页音量卡

> 状态：**设计确认中**（尚未改固件代码）。设计稿：`settings.html`（480×480，GSP 坐标 1:1）。
> 导出图：`exports/settings-volume.png`（70%）、`exports/settings-volume-muted.png`（静音）。
> 设计稿已通过 check_design（对比度、字号、溢出、圆角安全区）。

## 1. 目标与非目标

**目标**

- 在设备上调节扬声器输出音量（0–100）与静音，拖动实时生效。
- 掉电保存：重启后恢复音量与静音状态。
- 音频通道未打开（未联网 / 未开始对话）时也能预设，通道打开后立即生效。
- 保持现有首页（头像 + 底部控制坞 3 图标）与对话页不变。

**非目标**

- 不做麦克风增益、TTS 云端音量、按应用分音量、物理按键调音量（物理键本次不接线，留作后续）。
- 不改共享配置（Vibe Mode 的 `mosaico_shared_get` 只有 wifi/brightness 等，没有音量）。

## 2. 方案选型

| 候选 | 结论 | 原因 |
|---|---|---|
| **A. 设置页新增音量卡（选中）** | 采用 | 设置页已有 WiFi 卡与验证码卡，加一张卡即闭环；GSP 原生 `slider` 支持；不破坏首页定稿；离线也能调 |
| B. 首页底部坞加第 4 个图标 | 否 | 三图标对称是上一轮定稿；首页"其它信息不呈现" |
| C. 只在对话页放音量 | 否 | 用户可能想在不发起对话时调音量；对话页空间已满 |
| D. 物理按键 | 否 | 板上 `BSP_BUTTON_AI_GPIO`/`BSP_BUTTON_BOOT_GPIO` 未接入应用；无屏幕反馈 |
| E. 侧滑抽屉 | 否 | GSP 无独立滚动容器，覆盖层成本高；多一层交互 |

代价：设置页内容多了一张 104px 高的卡，验证码卡从 266px 压缩到 152px（内容与字号不变，仅收紧留白），整页 480px 仍一屏放下。

## 3. 界面规格（480×480，GSP 坐标）

### 3.1 设置页总览

| 元素 | x | y | w | h | 说明 |
|---|---|---|---|---|---|
| `back` | 24 | 20 | 96 | 44 | 现有，不变 |
| `settings_title` | 140 | 26 | 316 | 34 | 现有，不变 |
| `net_card` | 28 | 76 | 424 | 96 | 现有，不变 |
| `volume_card` | 28 | 184 | 424 | 104 | **新增**，`#FFFFFF`，1px `#E4E2DB` 边框，radius 18 |
| `code_card` | 28 | 300 | 424 | 152 | 由 (28,186,424,266) 压缩 |
| `status_label` | 0 | 468 | 480 | 8 | 现有，opacity 0 |

### 3.2 音量卡（新增）

| 元素 | 类型 | 坐标 (x,y,w,h) | 样式 / 行为 |
|---|---|---|---|
| `btn_vol_mute` | 透明 button | (36,186,64,48) | radius 14，`#00000000`，callback `on_volume_mute` |
| `vol_icon_on` | image | (52,196,32,32) | `ic_vol_on.png`，bind `vol_icon_on_visible` |
| `vol_icon_mute` | image | (52,196,32,32) | `ic_vol_mute.png`，hidden，bind `vol_icon_mute_visible` |
| `vol_label` | label | (88,195,140,30) | 文本"音量"，font 20，`#23231F`，左对齐 |
| `vol_value` | label | (308,195,124,30) | 动态文本，font 20，`#23231F`，右对齐；bind `vol_value_text`，`font_charset: "0123456789%已静音"` |
| `volume_slider` | slider | (40,238,400,36) | `min:0 max:100 value:70 track_size:8 knob:true`，`bg_color:"#E4E2DB"`，`fg_color:"#FF4C01"`，`knob_color:"#FF4C01"`，callback `on_volume` |

- 图标资源：`assets/ic_vol_on.png` / `assets/ic_vol_mute.png`（32×32 RGBA，透明底，深灰 `#3A3A36`），实现时拷入 `components/app_status_ui/ui/`。
- 两态图标切换沿用话筒图标已验证的"两张图 + visibility bind"模式。
- 滑块手柄直径按控件高度 36px 渲染（GSP slider 语义）；轨道左右各留 18px 半径，拖动范围 0..100。

### 3.3 验证码卡（压缩，内容不变）

- `code_title` (20,12,300,24)，font 15。
- `sec_code` container (20,38,384,112)（原 196 高）：
  - `activation_code` (0,0,384,56)，font 44，居中 `#FF4C01`；
  - `code_state` (0,58,384,22)，font 15，居中 `#55554F`；
  - `code_hint` (0,80,384,22)，font 15，居中 `#6C6C66`，文本"在 xiaozhi.me 输入此验证码完成绑定"（单行可容纳）。
- `sec_bound`（hidden）：标题"激活成功" font 24 `#2F6B4F` @ (0,14,384,36)；副文"已绑定小智平台账号" font 15 @ (0,58,384,22)。
- `sec_failed`（hidden）：标题"获取失败" font 24 `#FF4C01` @ (0,0,384,34)；一行提示"未取到验证码 · 检查网络后重试" font 15 @ (0,38,384,20)；`retry` button (122,68,140,44) font 20 "重试" callback `on_retry`。
- `sec_offline`（hidden）：标题"待联网" font 24 @ (0,6,384,34)；"连接 WiFi 后自动获取" font 15 @ (0,46,384,20)；"验证码由小智平台按设备下发" font 15 @ (0,66,384,20)。

### 3.4 顺带的收敛（不改结构，只改数值）

- 设置页字号收敛为 4 档：**15 / 20 / 24 / 44**。`net_name` 23→24，`net_chev` 26→24，`sec_*` 标题 34→24，`retry` 18→20。
- `net_chev` 颜色 `#B9B7AF`→`#6C6C66`（对比度 2.01:1 → 约 5.4:1；箭头是操作提示，不能淡到看不清）。
- 静音态文本用 `#23231F`（橙色 20px 在白底只有 3.34:1，不达标），靠静音图标 + "已静音" 文本传达状态。

## 4. 交互规则

1. **拖动滑块**：GSP 在值变化/提交时触发 `CALL`（`on_volume`，`event->arg` 为 0..100 的提交值）。立即 clamp 到 0..100，实时应用到 codec；`vol_value` 显示 `"N%"`；若当前是静音态，**拖动即解除静音**（图标切回 `ic_vol_on`）。
2. **松手保存**：最后一次变化后防抖约 400 ms 写 NVS，避免拖动过程中反复写 flash。
3. **点喇叭图标**：切换静音。
   - 静音：输出置 0，图标切 `ic_vol_mute`，文本"已静音"，滑块**保持记忆位置不动**；立即写 NVS。
   - 取消静音：恢复记忆音量，图标切回 `ic_vol_on`，文本恢复 `"N%"`；立即写 NVS。
4. **离线可调**：音频通道未开时只更新目标值并持久化；`APP_XZ_EVT_CHANNEL_OPEN` 里 `app_audio_bridge_init()` 成功后立刻 `app_audio_bridge_set_volume(effective)`。
5. **默认值**：50、未静音（与 `app_audio_bridge.c:163` 现有 `esp_codec_dev_set_out_vol(spk, 50)` 一致）。
6. 状态模型：`volume ∈ [0,100]`、`muted ∈ {false,true}`、`effective = muted ? 0 : volume`。

## 5. 持久化

- 应用自有 NVS 命名空间 **`assist_vol`**（与面包屑 `assist_dbg` 分开；不写共享配置）。
- key：`volume`（u8，0..100）、`muted`（u8，0/1）。
- 读：`nvs_open(..., NVS_READONLY)` + `nvs_get_u8`；缺键/读失败 → 默认 50/false；越界 clamp。
- 写：`nvs_open(..., NVS_READWRITE)` → `nvs_set_u8` → `nvs_commit`；失败只打日志，不影响 UI。
- 只在 `wifi_picker_task`（内部 RAM 栈，`xTaskCreate`，main.c:1510）里写 NVS；**不要**在 PSRAM 栈的音频任务里碰 flash/NVS。

## 6. 代码接入点

1. **`components/app_status_ui/ui/main.json`**：按 §3 新增音量卡、压缩 `code_card`、收敛字号与箭头颜色；新图标拷入 `ui/`。
2. **`components/app_status_ui/include/app_status_ui.h`**：新增
   - `esp_err_t app_status_ui_set_volume(app_status_ui_handle_t h, int volume, bool muted);`（同步滑块值、百分比文本、两个图标可见性）
   - `bool app_status_ui_is_volume_event(const esp_gsp_event_t *event);`（`on_volume`）
   - `bool app_status_ui_is_volume_mute_event(const esp_gsp_event_t *event);`（`on_volume_mute`）
3. **`components/app_status_ui/app_status_ui.c`**：实现以上；事件判定沿用现有模式（`ESP_GSP_EVENT_CALL` + 生成的事件谓词）；文本用 `esp_gsp_set_text`，滑块用 `esp_gsp_set_value`（生成的 bind id）。
4. **`components/app_audio_bridge/`**：直接复用已有 `app_audio_bridge_set_volume(int)` / `app_audio_bridge_get_volume(void)`（`include/app_audio_bridge.h:76-81`，0=mute..100=max，未初始化返回 `ESP_ERR_INVALID_STATE`）；不改实现。静音先用 `set_volume(0)`，如实测需要再用 `esp_codec_dev_set_out_mute`。
5. **`main/main.c`**：
   - 状态：`s_volume`、`s_volume_muted`、`s_volume_pending`（-1 表示无）、`s_volume_mute_pending`、`s_volume_save_deadline`。
   - `on_ui_event`（main.c:470）：音量事件只记录 pending 并 `xTaskNotifyGive(s_picker_task)`；静音事件同理。
   - `wifi_picker_task`（main.c:696）：`vTaskDelay(pdMS_TO_TICKS(APP_PICKER_TICK_MS))`（main.c:811）改为 `ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(APP_PICKER_TICK_MS))`，让拖动反馈 ≤ 1 个 tick（500ms 轮询对滑块太慢）；循环顶部消费 pending：应用音量（`INVALID_STATE` 忽略）、`app_status_ui_set_volume()`、按防抖写 NVS。
   - 开机恢复：UI 创建后、`nvs_flash_init` 成功后 `volume_load()` 并刷新 UI。
   - `APP_XZ_EVT_CHANNEL_OPEN`（main.c:1046）`app_audio_bridge_init` 成功后立即 `app_audio_bridge_set_volume(effective)`。
   - 并发说明：`set_volume` 在 `wifi_picker_task`（内部栈）调用，与 `APP_XZ_EVT_CHANNEL_OPEN` 的 init 同属应用任务域；若实测与播放任务并发写 ES8311 有异常，再在 `app_audio_bridge` 内加互斥。

## 7. 验证计划

1. 设计稿：`check_design` 通过（default / muted 两态），`look_design` 人工确认布局。
2. 固件构建：`idf_low_noise_build.py --project projects/assistant --idf-path D:\Tool\esp-idf-vibe build`，确认 0 error、bundle 体积仍小于 1 MB 分区。
3. 模拟器（gsp-sim）优先验证：设置页三卡布局、拖动滑块、点喇叭切静音、静音下拖动自动取消静音、验证码四态仍可切换。
4. 真机（`python mosaico.py iris --project projects/assistant ...`）：
   - 设置页拖动滑块，扬声器音量随拖动变化（对话播放 TTS 时验证）；
   - 点喇叭静音/恢复，图标与文本同步；
   - 重启后音量与静音状态保持；
   - 未联网时调音量，联网建立通道后按预设值输出；
   - 触摸注入不可用（mosaico CLI 无 tap 命令），真机交互需手点确认。
5. 回归：首页三图标与对话页布局不变；`activation_code` 四态显示正常。

## 8. 待确认

- 是否接受验证码卡由 266px 压到 152px（内容不变，仅收紧留白）以给音量卡让位。
- 静音下拖动滑块是否自动解除静音（本方案：是，与 iOS/Android 习惯一致）。
- 默认音量 50 是否合适（可改为 60–70）。
