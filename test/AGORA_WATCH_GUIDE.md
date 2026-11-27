# Agora 音视频观看与对讲指引（操作员侧, Web）

机器人端把 H.264 视频 + PCM(→Opus) 音频推到声网频道，操作员用浏览器即可观看/对讲。

## 1. 前置条件

- 机器人端已按 `docs/AGORA_INTEGRATION.md` 启动，且 `av_join` 已入频
  （或 `agora.rtsa.auto_join: true`）；
- 你持有同一个 App ID；
- 浏览器: Chrome / Edge / Safari 均可（H.264 解码为浏览器标配能力）。

## 2. 观看音视频

**方式一（推荐）: 本仓库测试页**

1. 用浏览器（Chrome/Edge）直接打开 `test/web_demo_h264.html`（双击本地文件即可）；
2. 页面已预填 App ID（与 `config.yaml` agora.app_id 一致）与频道 `testChannel`，
   核对无误后点击 **加入**；
3. 稍候即可看到机器人摄像头画面、听到麦克风声音；页面默认发布本地麦克风（双向对讲）；
4. 点「监测音视频统计」可实时查看收码率/帧率/分辨率/丢帧，用于验证板端推流质量
   （720p MJPEG 时应看到约 1280x720、收码率接近 `video.bitrate_kbps` 配置值）。

**方式二: 声网官方 Web 示例页**

1. 打开 <https://webdemo.agora.io/example/quickStart/videoAndVoiceCalling/index.html>；
2. 填写:
   - **App ID**: 与机器人配置（`config.yaml` agora.app_id）一致；
   - **Channel**: `testChannel`（即 `agora.rtsa.channel`）；
   - **User ID**: 随意（如 2001），不与机器人 uid(1001) 冲突；
   - Token 鉴权项目还需填 RTSA Token（官方页面对应 "RTC Token"）。
3. 点击 **Join** 即可观看；对讲同样开启页面麦克风即可。

## 3. 发送控制指令

音视频频道内走 RTCM 低延迟路径（推荐，需与机器人同频道）:

```bash
python3 test/test_rtcm_cmd.py -i <APP_ID> -c testChannel -u 2001 --cmd '{"cmd":"axis","axis":"x","value":3000,"device":"lite3"}'
```

或走 RTM（无需入频道，机器人启动后即常驻可用）:

```bash
python3 test/test_rtm_cmd.py -i <APP_ID> -p robot-1 --cmd '{"cmd":"mode","mode":"stand","device":"lite3"}'
```

指令格式与 TCP/MQTT 完全相同（见项目 README「JSON 协议」一节），
外加音视频专用的 `av_*` 指令:

| 指令 | 说明 |
|------|------|
| `{"cmd":"av_status"}` | 查询 Agora 状态（回执经 RTCM/RTM 推回） |
| `{"cmd":"av_join","channel":"testChannel","uid":1001}` | 入频推流（`rtsa.auto_join: true` 时启动已自动入频） |
| `{"cmd":"av_leave"}` | 退频 |
| `{"cmd":"av_video","enabled":false}` | 关闭视频发送 |
| `{"cmd":"av_audio","enabled":false}` | 关闭音频上行 |
| `{"cmd":"av_listen","enabled":true}` | 开启下行对讲播放 |

## 4. 常见问题

| 现象 | 排查 |
|------|------|
| 加入频道看不到画面 | 确认机器人 `av_status` state=IN_CHANNEL 且 video_enabled=true；确认频道名/App ID 一致；看板端启动日志 `[v4l2] 已打开 ...` 行确认摄像头协商出的分辨率/格式（MJPEG 720p 时应约 1280x720） |
| 画面有但模糊/卡顿 | 用测试页「监测音视频统计」看收码率与帧率；收码率远低于 `video.bitrate_kbps` 多为上行带宽不足（SDK 会自动降码率）；帧率低查板端 CPU 占用 |
| 有画面没声音 | 确认 `av_audio` enabled；ALSA 采集设备名正确（板端走 `default`，底层由 `/etc/asound.conf` 的 dsnoop 共享层提供；`arecord -D default -d 3 /tmp/t.wav` 验证有无声） |
| 对讲无声 | 确认 `av_listen` enabled；`aplay -l` 查看播放设备；若音调异常调 `agora.audio.play_sample_rate` |
| RTM 登录报 err=101 | **App ID 无效或该项目未开通 RTM 服务**——到声网控制台核实 App ID 并确认 RTM 已启用（与 RTC 分开开通）；注意 err=101 ≠ 110（110 才是 Token 问题） |
| Token 报错 109/110 | 项目启用了 Token 鉴权但配置未填/过期——填入 `rtsa.token`/`rtm.token`（两者不可混用） |
| Error 105 | App ID 鉴权方式不匹配（项目为 App ID 模式时 Web 端也要选 App ID） |
| 板端进程退出 core dumped | RTSA SDK 退出阶段已知问题（`terminate called without an active exception`），不影响运行期功能；core 文件注意定期清理 |
