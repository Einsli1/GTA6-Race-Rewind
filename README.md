# Race Rewind 1.0.0 — GTA VI 赛车倒转 Mod

适用版本：**GTA VI Xbox Series 1.0.2.1**（`game_scarlett_master.exe`，PE 时间戳 `6AF783D4`）  
运行环境：**VODKA 0.8.x** + **VISE 0.9.7**（实测环境）  
类型：VISE 原生 C++ 插件（`.asi`），不是修改游戏文件的补丁。仅用于单人离线模式。

## 功能

- **只在赛车比赛中生效**；普通自由活动时按 Y 不会触发。
- 长按手柄 **Y** 倒转，松开 Y 停在当前位置，按 **A** 从倒转到的位置继续。
- 按 **B** 取消倒转，回到按下 Y 时的位置继续。
- 记录并同步倒转玩家和所有已识别对手的车辆：位置、朝向、速度、角速度、引擎/车身健康值。
- 默认保留最近 **12 秒** 的行车记录，每秒采样 20 次；可以在同一场比赛中连续多次倒转。
- 倒转时游戏世界减速到 0.01 倍，并屏蔽全部游戏输入，避免按 Y 时下车或触发其他动作。
- **比赛计时随倒转回退**；松开 Y 等待 A 期间 HUD 计时完全停住，按 A 后从回退后的时间继续。
- **比赛期间默认开启无车损保护**：对玩家和对手关闭引擎/车身/轮胎/车轮/部件损伤标志；本轮实测引擎健康值保持 `1.00`（车身日志 `0.99..1.00`），不再撞几下就引擎归零强制退赛。比赛结束后恢复可受伤状态。
- 屏幕上显示 `REWIND` 面板（已倒转秒数、进度条、操作提示），需要 VISE overlay 开启。
- 支持 XInput 手柄和键盘后备按键；配置文件可关闭倒转对手、关闭计时回退、关闭无车损等。

## 操作

| 输入 | 动作 |
|---|---|
| 长按 **Y**（Xbox 手柄） | 开始倒转；继续按住会一直往回倒，直到记录最早处或松开 |
| 松开 **Y** | 停在当前位置；`require_confirm = 1` 时等待 A；设为 0 则立即继续 |
| 按 **A**（Cross） | 从当前倒转到的位置继续比赛 |
| 按 **B**（Circle） | 取消倒转，回到按下 Y 时的位置继续 |
| 点一下 **Y** 就松开 | 在按住时间不足 `start_delay_ms` 时自动取消，不会卡住 |
| 键盘后备 | 按住 **Backspace** 倒转，**Enter** 继续，**Esc** 取消 |

说明：

- Y 按住约 0.15 秒后倒转才开始；这段时间内世界会暂时减速、输入会被屏蔽，所以误触不会让角色下车。
- 如果按 A 时 Y 还按着，继续后输入保持屏蔽，直到松开 Y。
- 如果倒转过程中窗口失去焦点、打开菜单、玩家离开车辆或比赛结束，倒转会取消并恢复状态。
- 手柄通过 XInput 读取；PlayStation 手柄按键名称可能不同（Cross = A、Circle = B、Triangle = Y）。XInput 收不到输入时可用键盘后备。

## 安装

1. 安装 VISE **0.9.7 或更新版本**到包含 `vodka.exe` 的 VODKA 目录。
   - 最简单的办法：VODKA 启动器 → **Mods → VISE** 安装/更新；
   - 或下载 VISE 的 `VISE-Runner-Bundle-*-windows-x64.zip`，用其中安装脚本安装。
2. 从 [GitHub Releases](https://github.com/Einsli1/GTA6-Race-Rewind/releases) 下载 `race-rewind-v1.0.0.zip` 并解压。
3. 把 `plugins\race-rewind.asi` 和 `plugins\race-rewind.ini` 复制到 `<VODKA 目录>\plugins\`。
4. 也可以直接在解压目录运行安装脚本：
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1 -VodkaDir "D:\Games\VODKA"
   ```
   不给 `-VodkaDir` 时，脚本会尝试在当前位置和上级目录中自动寻找 `vodka.exe`。
5. 检查 `<VODKA 目录>\vise.ini`：
   ```ini
   [vise]
   enable_overlay = true
   game_tick = frame
   ```
   `enable_overlay` 只影响屏幕上的 REWIND 提示；关闭后倒转本身仍可用。`game_tick = frame` 建议保留默认值。
6. 启动游戏，在 `<VODKA 目录>\vise.log` 中应看到：
   ```text
   [INFO] race-rewind: race timer hooks scaled=on unscaled=on
   [INFO] race-rewind 1.0.0 ready: race_mode=on slipstream=on opponents=on controls=on hud=on test_mode=off
   ```
7. 进入任意赛车比赛，坐进车辆，长按 Y。

**只复制游戏文件时**：如果 VISE 尚未安装，`.asi` 不会被加载；VISE 缺失时 `install.ps1` 会给出警告。

## 配置

配置文件位于插件旁边的 `race-rewind.ini`，修改后需要重启游戏。所有数值读取时均做上下限保护，所有键都支持 `RACE_REWIND_*` 环境变量覆盖（环境变量优先于 INI）。

| 键 | 默认值 | 含义 |
|---|---|---|
| `enabled` | `1` | 总开关；`0` 关闭整个 Mod |
| `test_mode` | `0` | 开发/测试用：`1` 时允许在非比赛中倒转。正常游玩请保持 `0` |
| `max_seconds` | `12.0` | 保留多少秒的记录（2–30） |
| `capture_hz` | `20.0` | 每秒记录多少次（5–30） |
| `rewind_speed` | `2.0` | 倒转速度：每按住 1 秒回退多少秒记录（0.25–8.0） |
| `start_delay_ms` | `150.0` | Y 要按住多久才开始真正倒转（0–1500）；不足视为误触 |
| `min_rewind_seconds` | `0.35` | 至少需要多少秒历史记录才允许开始倒转 |
| `require_confirm` | `1` | `1`：松开 Y 后等待 A；`0`：松开 Y 立即继续 |
| `rewind_opponents` | `1` | `1`：对手车辆也一起倒转；`0`：只回退玩家车辆 |
| `rewind_race_timer` | `1` | `1`：比赛计时随车辆回退并在等待 A 时冻结；`0`：计时按游戏默认方式运行 |
| `disable_vehicle_damage` | `1` | `1`：比赛期间关闭玩家和已识别对手的车辆损伤；`0`：保留游戏默认车损 |
| `freeze_world` | `1` | `1`：倒转时世界减速到 0.01 倍；`0`：世界按正常速度继续跑 |
| `disable_controls` | `1` | `1`：倒转时屏蔽全部游戏输入；`0` 不屏蔽 |
| `hud` | `1` | `1`：显示 REWIND 面板；需要 VISE overlay |
| `log` | `1` | `1`：写 `race-rewind.log` 到插件旁边，并写 VISE 日志 |
| `restore_angular_velocity` | `1` | `1`：同时记录和恢复车辆角速度 |
| `rewind_button` | `Y` | 倒转键：`A/B/X/Y/LB/RB/BACK/START/LS/RS/DPAD_UP/DPAD_DOWN/DPAD_LEFT/DPAD_RIGHT/off` |
| `resume_button` | `A` | 继续键 |
| `cancel_button` | `B` | 取消键 |
| `keyboard_fallback` | `1` | 是否启用键盘后备 |
| `key_rewind` | `Backspace` | 键盘倒转键 |
| `key_resume` | `Enter` | 键盘继续键 |
| `key_cancel` | `Escape` | 键盘取消键 |

常用环境变量示例：`RACE_REWIND_TEST=1`、`RACE_REWIND_OPPONENTS=0`、`RACE_REWIND_RACE_TIMER=0`、`RACE_REWIND_DISABLE_DAMAGE=0`、`RACE_REWIND_MAX_SECONDS=20`。正常使用不需要设置。

## 工作原理

1. **比赛检测**：在 1.0.2.1 的两个引擎函数前挂接检测：
   - `MISC::_SET_GLOBAL_RACE_MODE`（RVA `0x04A8FAA0`）；
   - `VEHICLE::SET_ENABLE_VEHICLE_SLIPSTREAMING`（RVA `0x04A8F420`）。
   
   任一标志为真时视为比赛进行中；两者都关闭时视为比赛结束。普通自由活动不会调用这些比赛入口。
2. **对手识别**：挂接 `VEHICLE::_SET_RUBBER_BANDING_PARAMS`（RVA `0x04A910E0`），检查 96 字节参数块中比赛专用的固定字段（与 Honest Races 的做法一致），提取对手车辆句柄。
   - 对手句柄在比赛开始前就可能由游戏脚本设置好，因此列表在比赛开始时不清空，而是在比赛结束时清空；这样不会把新比赛发车格上的对手丢掉。
   - 句柄去重；数组满了以后从环形位置覆盖，不会无限累积旧句柄。
3. **记录**：每 0.05 秒记录玩家车辆和已识别对手的位置、旋转、速度、角速度、引擎/车身健康值，形成环形历史缓冲。
4. **倒转**：冻结世界（时间倍率 0.01）、屏蔽输入，并在每一帧把车辆写回历史记录对应时刻的状态。倒转步长使用真实 QPC 时钟，不受游戏时间倍率影响。
5. **计时回退**：挂接 `MISC::GET_GAME_TIMER`（RVA `0x03E85810`）和 `MISC::_GET_GAME_TIMER_NON_SCALED_CLIPPED`（RVA `0x03E857D0`）。
   - 进入倒转时，把缩放后的游戏时钟冻结在当前有效值；继续按住 Y 时让它随倒转目标往回走。
   - 松开 Y 等待 A 时，缩放时钟被冻结，HUD 计时不会继续走。
   - 按 A 后，把累计倒转时间和倒转界面停留期间损失的游戏时间写成持久偏移；按 B 时只补偿停留时间，车辆与计时回到按下 Y 时的时刻。
   - 比赛结束后偏移保留 3 秒让结算界面读完，然后恢复为正常游戏时钟。
6. **无车损**：比赛进行中周期性地对玩家和已识别对手车辆关闭受伤、可见损伤、部件破坏、爆胎、断轮等标志。比赛结束后恢复为可受伤状态。
7. **继续**：按 A 时把选定时间点的车辆状态再施加一次并恢复健康值，把时间倍率改回 1.0，然后从该点继续录制。取消则恢复到按下 Y 时的起点。
8. 录制时间轴在继续后重整为“当前时刻”，因此可以连续多次倒转。倒转会截掉晚于继续点的历史，避免重复回放未来的状态。
9. 所有钩子安装前都校验目标函数头部字节；版本不符时直接失败，不会写入错误地址。

## 从源码构建

依赖：

- Windows x64、Visual Studio 2022（MSVC 19.44+，C++20）；
- CMake 3.24+；
- VISE Offline SDK（`VISE-Offline-Luau-*-windows-x64.zip`，其中包含 `VISEConfig.cmake`）。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_PREFIX_PATH="C:\path\to\VISE-Offline-Luau-0.1.0-windows-x64"
cmake --build build --config Release --parallel 8
```

输出为 `build\modules\Release\race-rewind.asi`。把该文件和 `race-rewind.ini` 复制到 `<VODKA 目录>\plugins\`。

插件依赖 VISE 的脚本线程 Tick、原生调用、函数钩子和手柄/键盘输入能力。代码里不包含任何游戏文件或游戏资源。

## 验证结果

测试环境：Windows x64、VODKA 0.8.1、VISE 0.9.7、GTA VI Xbox Series 1.0.2.1（PE 时间戳 `6AF783D4`）。详见 [docs/verification.md](docs/verification.md) 和 [最新一场比赛的原始插件日志](docs/evidence/latest-race-rewind.log)。

### 真实比赛

- **对手车同步**：在一场 16 辆赛车的比赛中（玩家 + 15 辆对手），日志记录：
  ```text
  race-rewind: freeze at (-6784.15, 2143.57, 18.20), 16 vehicle(s), 2.6s of history
  race-rewind: freeze detail: 15 opponent handle(s) known, 15 still exist, 15 captured besides the player
  ```
  玩家实测确认“现在其他车也一起回退了”。此前日志中出现过只记录 `1 vehicle(s)` 的问题，原因是比赛开始时误清了提前收集的对手句柄；该问题已修复。
- **比赛计时回退**：实测确认倒转后 HUD 计时随车辆一起后退；在最新构建中，松开 Y 等待 A 时 HUD 计时完全停住。日志示例：
  ```text
  race-rewind: scaled clock thawed: raw advanced 66 ms while frozen, commit back 11307 ms, new base 15322 ms
  race-rewind: race timer rolled back by 11.3s (total 15.3s offset this race)
  ```
  冻结期间缩放时钟只前进了 15–66 ms（来自 0.01 倍世界时间），提交时已按倒转量补偿并保留正确的计时偏移。
- **无车损**：日志记录 `race-rewind: vehicle damage disabled for 16 race vehicle(s)`；多轮倒转期间，全部 16 辆车的引擎健康值保持 `1.00..1.00`，玩家车身健康值保持 `0.99..1.00`，未再出现引擎归零导致的强制退赛。修复前的日志曾在类似比赛中出现 `engine 0.00..1.00` 和玩家 `engine 0.00`。比赛结束后日志记录：
  ```text
  race-rewind: race vehicle damage restored
  race-rewind: script clock offsets restored after race end
  ```
- **比赛检测**：比赛开始/结束日志由游戏自身的原生调用触发，未使用测试模式。

### 离线与工具验证

- 独立 VISE SDK 宿主加载测试：插件可无游戏 init/tick/shutdown，缺少游戏时保持禁用，不崩溃。
- VISE Doctor（0.9.7）：运行环境 HEALTHY，插件导出 `vise_plugin_init`/`vise_plugin_shutdown` 正确。

### 尚未验证

- REWIND 面板的实际显示画面（回调注册成功，VISE overlay 已开启；未单独对该面板截图）。
- 其他比赛类型、长时间多场比赛的稳定性。
- 检查点进度和竞速脚本/AI 内部状态没有回退（见“已知限制”）。

## 已知限制

- **只支持 GTA VI Xbox Series 1.0.2.1**。其他游戏版本上钩子字节校验会失败，插件会保持加载但禁用倒转；`vise.log` 会写出具体是哪个钩子失败。
- **检查点和比赛脚本状态不会回退**。车辆和比赛计时会回到倒转点，但当前检查点索引、路线进度、对手 AI 脚本状态和竞速脚本内部状态仍使用当前值。因此跨过检查点后倒转，检查点不会取消；这是与 Forza Horizon 完整状态倒转的主要区别。
- **比赛计时通过全局脚本时钟实现**。在比赛期间，所有调用 `GET_GAME_TIMER` 或 `GET_GAME_TIMER_NON_SCALED_CLIPPED` 的脚本都会看到偏移；比赛结束后约 3 秒恢复。可能有其他脚本的计时器与比赛计时一起被移动。等待 A 时冻结的是缩放的 `GET_GAME_TIMER`；`GET_GAME_TIMER_NON_SCALED_CLIPPED` 只按倒转量偏移，不会在等待期间冻结。
- **钩子冲突**：VISE 对同一个函数只允许一个插件挂钩。如果其他插件已经占用了比赛模式、尾流、橡胶带或两个计时函数中的任意一个，本 Mod 的对应功能会失败并写入日志。计时钩子不可用时，车辆倒转仍可使用，但比赛计时不会回退。
- **无车损只覆盖已识别的参赛车辆**。没有通过橡胶带参数上报的对手车辆不会被同步回退，也可能仍会受伤。车身健康在本轮实测中记录了 `0.99..1.00` 的轻微变化，但引擎未再归零。
- **倒转期间只是把时间倍率降到 0.01，不是完全暂停世界**；比赛时钟由计时钩子单独冻结。如果关闭 `freeze_world`，其他车辆和环境会照常运动。
- **仅处理载具**；步行比赛、非车辆状态下的比赛不生效。
- 未在多人模式测试，也不建议在多人模式使用。
- 本 Mod 不写存档文件；正常游玩时只改写车辆实体、比赛时钟钩子返回值、车辆损伤标志和比赛脚本关注到的实体状态。异常退出可能留下临时实体，由游戏自动保存处理。

## 故障排查

- **按 Y 没反应**：确认当前在赛车比赛中且坐在车里；查看 `vise.log` 中 `race-rewind 1.0.0 ready:` 行的 `race_mode`、`slipstream` 是否为 `on`。如果出现 `another plugin already hooks it`，禁用冲突插件。
- **计时没有回退**：查看 `vise.log` 是否有 `race timer hooks scaled=on unscaled=on`。若两个都是 `off` 或出现 `scaled timer hook failed`，说明计时钩子被其他插件占用或游戏版本不匹配；车辆倒转仍会工作。
- **仍会被撞坏**：确认 `disable_vehicle_damage = 1`；并确认日志出现 `vehicle damage disabled for N race vehicle(s)`。只有被橡胶带参数上报的对手会被保护。
- **没有 REWIND 提示**：检查 `vise.ini` 的 `enable_overlay = true`；即使不显示提示，倒转仍可用。也可以设 `hud = 0` 关闭。
- **画面卡在慢动作**：本 Mod 在窗口失焦、打开菜单、离开车辆或比赛结束时都会自动恢复时间倍率。异常时关闭游戏重启即可；时间倍率只存在于当前进程内存。
- **想完全关闭**：把 `race-rewind.ini` 的 `enabled` 改为 `0`，或删除 `.asi` 文件。
- 详细日志在 `plugins\race-rewind.log`（每次启动会重写）和 VODKA 目录的 `vise.log`。

## 致谢 / 许可

- **VISE** by letilav0 — MIT。提供插件 ABI、脚本线程 Tick、原生调用、函数钩子、HUD 覆盖层和 XInput 环境。
- **Honest Races** by utachiwana — MIT。比赛橡胶带参数块的字段识别方法和 VISE 原生钩子写法参考了该项目；没有使用其代码包或游戏文件。
- 本插件以 MIT 许可发布；详见 [LICENSE](LICENSE) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- GTA、Grand Theft Auto 及相关商标属于其权利人；本 Mod 不包含任何游戏文件，仅适用于玩家自己合法拥有的单人游戏。本 Mod 与 Rockstar Games、Take-Two Interactive 无关。
