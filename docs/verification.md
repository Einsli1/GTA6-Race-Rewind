# 验证记录

测试环境：

- Windows x64
- VODKA 0.8.1
- VISE 0.9.7
- GTA VI Xbox Series 1.0.2.1（`game_scarlett_master.exe`，PE 时间戳 `6AF783D4`）

原始插件日志：[docs/evidence/latest-race-rewind.log](evidence/latest-race-rewind.log)

## 结果摘要

| 项目 | 结果 | 证据 |
|---|---|---|
| 真实 16 车比赛中的比赛检测 | 通过 | 日志中的 `race start detected` / `race end detected` |
| 对手车辆同步回退 | 通过 | 日志 `16 vehicle(s)`、`15 captured besides the player`；使用者实机确认“其他车也一起回退了” |
| 比赛计时回退 | 通过 | 使用者实机确认计时随倒转后退；日志中的 `race timer rolled back` |
| 松开 Y 等待 A 期间计时冻结 | 通过 | 使用者实机确认“完全停住了”；日志中的 `scaled clock thawed ... raw advanced 15–66 ms while frozen` |
| 比赛期间无车损 | 通过（日志验证） | 日志中的 `vehicle damage disabled for 16 race vehicle(s)`；多轮倒转/碰撞期间引擎健康值保持 `1.00..1.00` |
| 比赛结束清理 | 通过 | 日志中的 `race vehicle damage restored`、`script clock offsets restored after race end` |
| 离线宿主 / VISE Doctor | 通过 | VISE SDK host 加载测试；VISE Doctor HEALTHY |

## 1. 真实比赛实测

本轮测试是一场 16 辆车（玩家 + 15 辆对手）的赛车比赛，没有使用 `test_mode`。

### 1.1 比赛检测与对手同步

插件日志：

```text
race-rewind: 4 race opponent(s) known
race-rewind: 15 race opponent(s) known
race-rewind: race start detected by the title hooks
race-rewind: vehicle damage disabled for 16 race vehicle(s)
race-rewind: freeze at (-6784.15, 2143.57, 18.20), 16 vehicle(s), 2.6s of history
race-rewind: freeze detail: 15 opponent handle(s) known, 15 still exist, 15 captured besides the player
```

使用者实机确认：其他参赛车也随玩家一起回退了。

之前版本曾出现：

```text
race-rewind: freeze at (...), 1 vehicle(s), ...
```

原因是比赛开始时清空了对手句柄，而标题在比赛模式标志被观察到之前就可能把新发车格的对手参数发出来；清空后这些对手不会再被上报。修复后对手句柄只在**比赛结束**时清空，比赛开始前收集到的发车格对手会保留下来。

### 1.2 计时回退与等待 A 时冻结

VISE 日志确认两个计时钩子都安装成功：

```text
[INFO] race-rewind: race timer hooks scaled=on unscaled=on
```

日志中的计时回退：

```text
race-rewind: race timer rolled back by 1.1s (total 1.2s offset this race)
race-rewind: race timer rolled back by 11.3s (total 15.3s offset this race)
```

等待 A 时底层缩放时钟仍会以 0.01 倍前进，但插件会把这段时间补偿掉；例如：

```text
race-rewind: scaled clock thawed: raw advanced 66 ms while frozen, commit back 11307 ms, new base 15322 ms
```

使用者实机确认：松开 Y 等待 A 的 2–3 秒内，HUD 比赛计时完全停住。

实现方式：

- 使用 `MISC::GET_GAME_TIMER`（RVA `0x03E85810`）和 `MISC::_GET_GAME_TIMER_NON_SCALED_CLIPPED`（RVA `0x03E857D0`）。
- 倒转期间冻结缩放时钟并让它随倒转目标回退；按 A 后把累计回退量和倒转界面停留时间保存为偏移，按 B 时只补偿停留时间，使车辆和计时都回到按下 Y 的时刻。
- 比赛结束后偏移保留 3 秒再恢复，覆盖结算界面读取计时的时间。

### 1.3 比赛期间无车损

日志：

```text
race-rewind: vehicle damage disabled for 16 race vehicle(s)
race-rewind: freeze health: engine 1.00..1.00 body 0.99..1.00; player engine 1.00 body 0.99
```

同一场比赛的多轮倒转中，全部 16 辆车的引擎健康值保持 `1.00..1.00`，玩家车身健康值保持 `0.99..1.00`，没有再次出现引擎归零或强制退赛。加入无车损之前的测试日志中，曾出现：

```text
race-rewind: freeze health: engine 0.00..1.00 body 0.88..1.00; player engine 0.00 body 0.90
```

无车损会在比赛期间对玩家和已识别对手应用实体/车辆损伤保护标志，并按 1 秒间隔重刷，防止比赛脚本重新打开损伤。比赛结束时恢复可受伤状态。

### 1.4 比赛结束清理

```text
race-rewind: race end detected by the title hooks
race-rewind: race vehicle damage restored
race-rewind: script clock offsets restored after race end
```

## 2. 离线与工具验证

- 独立 VISE SDK 宿主（`vise-sdk-host.exe`）加载插件：可以无游戏 init/tick/shutdown，缺少游戏时保持禁用，不崩溃。
- VISE Doctor（0.9.7）检查：运行环境和插件 HEALTHY；`race-rewind.asi` 正确导出 `vise_plugin_init` 和 `vise_plugin_shutdown`。
- 钩子安装前校验目标函数头部字节；失效时插件会写入日志并禁用对应功能，不会写入错误地址。

## 3. 回归修复记录

- **只回退玩家车**：对手句柄在比赛开始时被清空。改为比赛开始时保留、比赛结束时清空；显式暂停时继续沿用现有句柄并在录制时按存在性过滤。
- **等待 A 时计时仍前进**：第一版只按倒转量偏移时钟，没有消除等待期间的时钟前进。现在倒转期间直接冻结 `GET_GAME_TIMER` 的返回值，恢复时补偿底层时钟前进和倒转回退量。
- **车损导致强制退赛**：比赛期间关闭车辆损伤标志；该功能默认开启，可用 `disable_vehicle_damage = 0` 关闭。
- **其他代码审查修复**：连续倒转的历史缓冲截断、`restore_angular_velocity = 0` 语义、比赛起止双标志、配置环境变量覆盖、日志关闭、异常安全和关闭时计时/时间倍率恢复。

## 4. 尚未验证

- REWIND 面板的实际显示画面（HUD 回调注册成功、VISE overlay 已安装，但未对该面板单独截图）。
- 其他比赛类型、更长时间的多场比赛稳定性。
- 检查点进度和竞速脚本/AI 内部状态没有回退。
- 未单独做输入设备仪器记录；测试通过使用者的实际 Y、A、B 操作完成。
- 无车损只覆盖已识别参赛车辆；未知对手车辆可能仍会受伤。车身健康值仍可能出现极轻微变化（本轮到 `0.99`），但引擎未再归零。
