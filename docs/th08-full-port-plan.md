# TH08 完整还原工程规划

> 目标一句话：**用户在 SakuraPod 上打开 TH08，体验到的内容、玩法、数值、画面、声音、菜单流程与操作手感，与记忆中的原版《东方永夜抄》一致。**
> 本文是实施蓝图，不是愿景描述。每个“已完成”都必须有对拍/验收证据；禁止用“简化版/占位版”冒充还原。

---

## 1. 终极目标与还原度定义

### 1.1 “一模一样”的六个维度

| 维度 | 还原要求 | 验收方式 |
|---|---|---|
| **内容** | 8 面（含 4A/4B）、Extra、17 个 Last Word、222 张符卡练习、33 份对话、14 个结局/Staff、113 个 ANM 资源、21 首 BGM、39 个音效、全部关卡文字/标题/加载图 | 资源清单逐项打勾 + 自动遍历启动 |
| **玩法系统** | ECL 全指令集、自机 12 套配置与射/子机/BOMB、人妖形态与人妖槽、9 类道具、Time Orb/小时钟/Last Spell、符卡收取/奖励/历史、Rank、擦弹、计分与 Extend | 功能测试 + 对拍原版参考实现逐帧状态 |
| **数值确定性** | 与原版一致的 RNG、定时器、ECL/子弹/插值定点与浮点语义、Rank 曲线、道具价值、符卡奖励衰减、分数公式 | 同输入/同种子下状态哈希逐帧一致（误差目标 = 0） |
| **呈现** | 原版素材、原版 ANM 动画/特效、符卡背景、激光、对话框与头像、关卡文字、HUD 布局、颜色/混合模式、转场 | 主机渲染截图与原版参考截图对拍 + 人工审阅 |
| **声音** | 21 首 BGM（标题/关卡/Boss/结局/Staff/Music Room）、39 个音效、循环点、淡入淡出、暂停、音量 | 事件表覆盖 + 实机听测 + 日志验证无欠载 |
| **流程与存档** | 标题菜单、角色/队伍选择、难度、Practice、Spell Practice、Replay、Music Room、Options、Result、Ending、Extra/Last Spell、暂停/Retry/GameOver、分数/符卡/练习/统计存档 | 流程走查脚本 + 重启后状态保留 |

### 1.2 硬性原则

1. **不砍内容、不降语义**：任何“暂不支持/近似处理/占位名字”都视为缺陷，必须有对应任务单并在最终版本前关闭。
2. **运行时以新引擎为主体重写**，旧移植 `archive/legacy-th08/` 只作**语义参考与对拍 oracle**，不编入固件。
3. **所有玩法逻辑以原版行为为准**：能精确对拍的一律精确对拍（定点/RNG/ECL/子弹/计分），不能对拍的以旧参考源码与实机观察为准。
4. **数据与引擎分离**：原版素材来自用户自己的 `th08.dat` / `thbgm.dat`（SD 卡），固件只带引擎与必要引导资源；避免分区与 flash 限制倒逼功能缩水。
5. **每个里程碑都有可运行版本、自动化验证与可回退提交**。

---

## 2. 现状差距（基线）

详见 `docs/th08-gaps.md`，摘要如下：

- **已有**：全新 60Hz 引擎骨架（460×460 渲染、双缓冲 QSPI、触控/按键、音频流+混音、设置/存档/退出）；ECL 运行时覆盖 Stage 1/2 所需子集；Stage 1、Stage 2（四难度掩码）、自研 Sakura Stage；标题/设置/暂停/结算；3 首 BGM + 9 个音效。
- **缺失**：
  - 关卡：Stage 3–8（含 4A/4B）、Extra、17 Last Word、符卡练习（`ecldata*sp`）、全部对话/结局/Staff。
  - 玩法：12 套自机与专属射击/子机/BOMB、人妖形态与人妖槽、9 类道具与 Point/Extend/Time Orb、符卡收取与 222 条记录、时间/夜/Last Spell、Rank、暂停 Retry、结果画面。
  - ECL：激光 op 114–121、异步上下文 135、中断 88/89/125/126、原生回调 136/137、特效 128/139/140/174、拖尾 157、清敌 95/清弹语义、Rank 152、血条分段 158、保护范围 82 等。
  - 渲染：无 ANM 执行器、无激光、无背景 `.std` 动态脚本、无 CJK/原版字体文本、无符卡背景/魔法阵/全部特效；只打包了 Stage1/2 的静态背景与 Boss 图集。
  - 音频：39 音效仅用 9；BGM 只 3 首且无 Boss 曲切换、无循环点/淡入淡出、无 Music Room。
  - 菜单/存档：无角色/难度选择、Practice、Spell Practice、Replay、Music Room、Options、Result、Ending；存档仅 1 个 `dm_hi`。
  - 性能：Normal 满足 60 目标；Lunatic 高弹量会撞 1400 发上限并掉到 30 FPS 以下。

---

## 3. 平台约束与关键工程结论

### 3.1 设备参数（实测/配置）

| 项 | 值 |
|---|---|
| SoC | ESP32-S31（RISC-V，双核 320MHz） |
| PSRAM | ~16MB（octal，当前配置 200MHz；可评估 250MHz），开机空闲 ~12.4MB，运行期可用 ~7–10MB |
| 内部 RAM | 启动空闲 ~116KB，进入游戏后仅剩 ~50–75KB（必须留给 I2S/DMA/栈/网络） |
| Flash | 16MB；`factory` 7.5MB、`assets` 4.65MB（系统字体）、`part0` 1MB、`pldata` 3MB |
| 显示 | 460×460 AMOLED，QSPI 4 线，配置 80MHz（40MHz 更稳但带宽减半） |
| 帧缓冲 | 460×460×2 = 423,200 B；QSPI 80MHz 理论 4×80Mbit/s=40MB/s → 约 10.6ms/帧（含开销约 13ms）；40MHz 约 21–26ms/帧 |
| SD | th08.dat 46.3MB、thbgm.dat 450MB（原版数据所在） |
| 当前固件 | TH08 版本约 6.39MB（含 2.33MB 内嵌 Stage1/2 资源包）；去掉内嵌包后引擎+UI 约 4.0MB |

### 3.2 由约束得出的关键决策

1. **全量资源放 SD，不塞 flash**
   - 原版 ANM 解压后总计约 98MB、BGM 450MB；全部内嵌不可行。
   - 决策：写离线编译器把用户 `th08.dat` + `thbgm.dat` 编译成 SD 上的按关卡/模块拆分的优化包（可选）；固件只保留引擎代码与最小引导 UI。加载画面/切关时从 SD 流式读取。
   - 兜底：保留从原版 `th08.dat` 直接解析（PBGZ/LZSS/ANM）的能力（开发期与无优化包时使用），内部统一到同一资源接口。
2. **显示带宽与 60 FPS**
   - 480×480 全屏 80MHz 才能支撑 60fps；若 80MHz 出现稳定性问题（文档记录过 1px 黑竖线风险），必须通过“只刷游戏区 + HUD 局部刷新/双缓冲”或降目标维护可玩性，但**性能验收最低线 30fps，Normal 全关卡目标 60fps**。
   - 布局决策：保留“384×448 战场等比映射到 460×460（约 1.027×，水平居中约 33px）”的方案，确保战场几何/弹幕密度比例与原版一致；HUD 按原版信息结构重排到上下安全条（或用 460×345 完整 640×480 渲染 + 上下留白，原型阶段二选一，见 §16 待确认）。**以玩法几何正确为第一优先**。
3. **内部 RAM 极紧**
   - 大缓存（帧缓冲、背景、纹理、ECL/子弹/自机状态、音频流缓冲）全部 PSRAM；内部 RAM 只放 DMA 缓冲、LVGL、栈、音频 I2S、少量高频表。加载用 arena/pool，禁止碎片化。
4. **数值确定性依赖旧参考的数值层**
   - 旧参考使用 80-bit `Extended` 中间精度 + 单精度/舍入模式模拟 + 精确 RNG（`next16: (seed^0x9630)-0x6553` 旋转左移 2）。新运行时必须实现同样的数值语义并做对拍，不能直接用 `float` 近似替代 ECL/子弹物理计算（渲染可用快速路径）。
5. **游戏任务栈在 PSRAM，NVS/Flash 写入必须走内部栈 worker**（已踩坑，继续遵守）。

---

## 4. 总体架构

### 4.1 模块划分（建议）

```
components/danmaku/
  include/                 公共 API（session 与引擎边界）
  src/
    core/                  数值/时间/RNG/内存池
      dm_math.{h,cpp}      Extended/softfloat/Scalar 精确数值层 + 常用函数
      dm_rng.{h,cpp}       TH08 RNG（可存档/回滚/校验调用数）
      dm_timer.{h,cpp}     原版 Timer（帧/小数/秒取整规则）
      dm_arena.{h,cpp}     PSRAM 池/临时帧 arena
    data/                  数据与资源
      dm_pack.{h,cpp}      SD 优化包格式 v1 读取（manifest/按需加载）
      dm_archive.{h,cpp}   原版 th08.dat PBGZ/LZSS 读取（兜底/开发）
      dm_anm_load.{h,cpp}  ANM 解析（脚本+纹理），转换到运行态
      dm_assets.{h,cpp}    资源表/按关卡加载/卸载/LRU/纹理缓存
      dm_text.{h,cpp}      cp932/Shift-JIS 解码、字节码 msg、字符图集
    ecl/                   完整 ECL 运行时
      dm_ecl.{h,cpp}       指令解释/上下文/调用栈/异步槽/中断/时间轴
      dm_ecl_motion.{h,cpp} 移动原语 63–76/178
      dm_ecl_emit.{h,cpp}  发射器/子弹 extra/laser 配置
      dm_ecl_life.{h,cpp}  生命周期/阈值/超时/死亡子程序/符卡
      dm_ecl_scene.{h,cpp} 场景效果/清弹/道具/时钟/边界
      dm_ecl_native.{h,cpp} 原生回调 0–31 的实现（按关卡需要全实现）
      dm_ecl_anim.{h,cpp}  ANM 槽位/姿态/动画切换
      dm_ecl_spawn.{h,cpp} 敌机/使魔生成与父子关系
    game/
      dm_stage.{h,cpp}     关卡流程/时间轴/难度/练习/Last Spell/重试
      dm_enemies.{h,cpp}   128 敌机槽/伤害/保护/掉落/死亡/召唤
      dm_bullets.{h,cpp}   子弹对象池（目标 ≥2048）/模板/9 种弹型/extra
      dm_lasers.{h,cpp}    激光对象池 256/渲染/判定/开关
      dm_items.{h,cpp}     9 类道具物理/收集/奖励/自动收集/暂停点
      dm_player.{h,cpp}    自机运动/形态/槽/生命/死亡炸弹/无敌
      dm_shots.{h,cpp}     .sht 解析/12 套配置/射击流/子机/激光/命中
      dm_bombs.{h,cpp}     16 种 BOMB（角色+Last）与死亡炸弹
      dm_spells.{h,cpp}    222 符卡/开始结束/收取/奖励/历史/背景
      dm_time.{h,cpp}      Time Orb/小时钟/Last Spell/夜 Bonus
      dm_rank.{h,cpp}      Rank 增减/难度上下限/发射修正
      dm_score.{h,cpp}     计分/Extend/清弹奖励/结算/存档文件
      dm_dialogue.{h,cpp}  msg*.dat 程序/立绘/文本/选择/演出等待
      dm_background.{h,cpp} .std 背景脚本/ANM 对象/相机/滚动
      dm_replay.{h,cpp}    录制/回放/文件/内置 demo
      dm_practice.{h,cpp}  关卡练习/符卡练习/Last Word/解锁
      dm_save.{h,cpp}      分数/符卡/通关/练习/统计存档（SD+NVS）
    render/
      dm_gfx.{h,cpp}       RGB565 表面/填充/直线/混合/缩放/旋转/字符
      dm_anm_vm.{h,cpp}    ANM 脚本执行器（全部 opcode/插值/混合/UV）
      dm_sprite.{h,cpp}    精灵/纹理格式（565+mask/4444/8888→565）/缓存
      dm_fx.{h,cpp}        粒子/魔法阵/符卡背景/屏幕闪白/震动/拖尾
      dm_hud.{h,cpp}       原版 HUD 布局/符卡面板/Boss 血条分段/弹幕警告
      dm_ui.{h,cpp}        标题/菜单/选项/结果/音乐室/练习/回放 UI
    input/
      dm_input.{h,cpp}     触摸手势/拖拽/多点/按钮热区/按键映射/菜单光标
main/core/apps/danmaku/
  dm_session.cpp           面板接管/双缓冲/帧调度/电源/按键/退出
  dm_audio.cpp             BGM 流+循环点/音效混音/音量/淡入淡出/欠载处理
  dm_audio.h
  dm_platform.cpp          资源存储（SD/NVS）平台实现
tools/
  th08_full_pack.py        离线编译器：th08.dat/thbgm.dat → SD 优化包
  th08_pack_verify.py      包完整性/引用一致性检查
  th08_ecl.py              保留（反汇编/编译/统计）
  sim/                     主机模拟器（全系统/截图/自动脚本/对拍驱动）
  oracle/                  主机对拍参考（编译旧参考引擎/导出 trace）
docs/
  th08.md, th08-gaps.md, th08-full-port-plan.md
```

### 4.2 依赖规则

- `ui → game/render → ecl/core/data`，`game` 通过 `platform` 接口访问存储/时间/配置；引擎不 include LVGL/IDF 专有头（仅内存/日志小封装），便于主机模拟器复用。
- 所有跨模块数据接口在 `include/` 暴露 C/C++ 头；内部实现可自由重构。
- 不复制旧引擎的 `EclVm` C++ 类层次，按行为重写；旧源码仅作语义与对拍参照。

---

## 5. 数据与资源管线

### 5.1 数据源与实际体量

| 类别 | 文件数 | 原始大小 | 说明 |
|---|---|---|---|
| ANM | 113 | 97.98MB | 贴图 + 脚本；最大 `eff09sk/al` 8.1MB、`title01` 7.0MB、各面背景 0.8–2.8MB、`face_*` 共 ~40MB |
| ECL | 24 | 0.96MB | 9 份正式（含 4A/4B）+ 9 份 `sp` + 6 个 Extra/角色 Last Word |
| JPG | 37 | 4.16MB | 标题/选择/结局画面 |
| 音效 WAV | 39 | 2.06MB | 原版 `se_*.wav`（44.1k/22.05k 混合） |
| 对话 msg | 33 | 0.11MB | 字节码对话脚本（per stage/team） |
| 背景 `.std` | 18 | 0.07MB | 背景对象/相机脚本 |
| 符卡配置 `.sht` | 8 | 0.01MB | 射击流定义 |
| 文本 ANM | 9 | ~2.3MB | `stgNtxt.anm` 关卡标题/文字 |
| 其它 | — | — | `thbgm.fmt`、`thbgm.dat` 450MB、`musiccmt.txt`、`*.end`、`demorpy*.rpy`、`th08_0100d.ver` |

规模常量（来自 `ScoreFile.hpp`）：`spell_count=222`，`shot_count=12`，`stage_count=9`，`difficulty_count=5`，`last_word_count=17`。对象池参考：旧参考 `BulletState` 容量 128（移植降级值），完整版必须按原版容量设计（目标 ≥2048 子弹 / 256 激光 / 128–256 敌机 / 256 道具 / 128 弹幕槽 / 32 效果）。

### 5.2 离线编译器 `tools/th08_full_pack.py`

- 输入：用户提供的 `th08.dat`、`thbgm.dat`、`fonts`（可选原版 `cp932.bin/blend.bin/msgothic.ttc`）。
- 输出：SD 卡 `th08/` 下的优化包（目录或单文件索引），按**关卡/模块**拆分，便于流式加载：
  - `core/`：通用纹理（player00–03、etama、enemy、eff、ascii、front、loading、title、faces 公共目录）、字体/字符表、
  - `stageN/`：`ecldataN` 编译、`stgNbg`/`stgNenm`/`stgNtxt`、`stageN.std`、`msg*.dat` 编译、该面 `face_*`、背景图
  - `spell/`：符卡练习/Last Word（`ecldata*sp`、`ecldata_*`、对应 Boss/背景/`stgenm_*`）
  - `audio/`：BGM 表（含循环点）+ 39 个重采样 WAV 索引（BGM 本体仍在 thbgm.dat 流式读取）
- 编译内容：
  - **ECL**：解析/校验后编译为固定记录（保留完整 opcode 与参数/变量掩码/难度位），跳转/调用地址解算为索引；保留 op122 的完整 244 字节数据（解码出符卡号/立绘/奖励/SJIS 名/所有者/评论）；记录每个阶段的敌机/符卡元数据。
  - **ANM**：解析脚本与贴图，脚本指令预处理为运行态索引；贴图转 RGB565/ARGB4444/掩码/调色板（按原版缩放/透明语义），可选择 half 策略但要按 460/640 实际显示比例验证不失真；按文件内脚本引用统计。
  - **msg/std**：字节码保持原样或轻量预处理；消息文本/立绘引用建立索引。
  - **字体**：从原版 `ascii.anm`/`cp932` 提取字形映射（HUD/对话原文像素级还原）；如对话需要 TTF 再补充 Noto CJK 烘焙子集（仅覆盖原版文本用到的字符）。
  - **音效**：统一重采样到 44.1kHz 立体声 s16le（保留多声道/循环音效标记）。
  - **BGM 表**：解析 `thbgm.fmt` 全部字段（含循环点；需进一步逆向字段 20/24 等）并写包。
- 校验：引用完整性（ECL 引用的子程序/脚本/ANM 索引/字库字符/贴图）、大小预算、每阶段 PSRAM 峰值估算；`th08_pack_verify.py` 在 CI/构建前检查。

### 5.3 运行时资源加载

- `dm_pack` 读取 SD 上包（或 `dm_archive` 直接读 `th08.dat`）→ 统一 `AssetStore`。
- 进入关卡：显示原版 Loading 图（`loadingNN.anm`），后台任务读入该关卡所需资源到 PSRAM；加载完成/加载画面可跳过；离开关卡按引用计数释放（保留通用纹理）。
- 纹理缓存：LRU + 固定池；按“文件+纹理索引”引用；当前关卡 + 下一关预读。
- 每阶段 PSRAM 预算（目标值，需实测校准）：
  - 帧缓冲 2×423KB
  - 通用纹理（player/etama/enemy/ascii/front/loading/reset）≈1.5–2.5MB
  - 当前关卡背景/敌人/文字/对话/face ≈2–4MB
  - 运行时状态（ECL 128×context、子弹 2048、激光 256、道具 256、特效、UI 缓存）≈1.5–2.5MB
  - 音频流缓冲 ≈0.2MB
  - 合计 ≈6–9MB，需在 16MB PSRAM 内留 ≥2MB 余量；不足时通过纹理压缩（4444→565+mask、缩小）、按需纹理页换入解决。
- 读取吞吐基准：首次进入关卡应在可接受时间（目标 ≤3s，Loading 画面可见）；切关不重启会话。

### 5.4 字体与文本

- HUD/标题/菜单：使用原版 `front.anm` + `ascii.anm`/cp932 字符表，保证数字/英文/日文像素外观一致。
- 对话：原版 `msg*.dat` 文本 + `face_*.anm` 立绘 + 原版字体；若字符图集缺失则按 `cp932.bin` 映射烘焙。
- 本地化：默认原文（日文/原版英文 UI）；可选中文翻译仅作为覆盖层，不改变原版文字资产（待确认，见 §16）。

---

## 6. 核心玩法系统重写计划

### 6.1 数值与确定性（先做）

- 实现 `Extended`（80-bit 中间精度模拟）与 `Scalar`（运行时精度/舍入可切换）以及原版三角函数/atan2/sqrt/取余；ECL、子弹、道具、插值、计分全部走该数值层。
- 实现 TH08 RNG（16 位 LCG，`seed/backup/calls`，可存档与回滚）；固定回放种子后所有随机行为可复现。
- 实现原版 `Timer`（帧计数、小数累加、每秒取整、暂停语义）。
- 目标：与旧参考引擎在主机上同种子、同输入逐帧状态哈希一致（误差 0）；性能热点（渲染坐标转换等）可单精度快速路径，但任何影响玩法状态的运算必须先对拍证明等价。

### 6.2 ECL 完整运行时

- 覆盖全部 24 个 ECL 文件用到的 opcode（当前缺失：95、114、115、116、117、118、119、120、121、154、157、167、170、171、172 等；详见 §附录 B）。
- 完整实现：
  - 上下文：主上下文 + 4 个异步槽（op 135 生成/运行/结束）；调用栈；返回值；等待计时；时间轴 0–3。
  - 中断/调用：op 88/89/125/126；Boss 槽 8 个；`pending_interrupt`；Boss 间调用/读变量；异步脚本复制 locals。
  - 生命周期：op 127–134、138、160、175、177、182、183（Boss 注册/注销、生命、阈值子程序、超时、死亡子程序、保护等）。
  - 运动：63–76、178（含反弹边界、环绕目标、极坐标、随机方向、缓动 0–7、镜像 0x40000）。
  - 发射：96–113（9 种弹型、层数、Rank 修正、extra 槽 18 个、周期发射 105/106、重复 shot 107/108）。
  - 激光：114–121、154、167、170–172（起始/持续/停止/宽度/长度/碰撞/颜色/贴图/音效）。
  - 生成：90–94（敌机/使魔、继承 locals、父链/使魔列表与效果圈、镜像/偏移、清理子体）。
  - 场景：95（清敌+得分）、124 音效、128/139/140/174 效果、141–144 道具、146 计时、147/148 关卡/Boss 状态、158 血条分段、161/162 清弹、163/164 符卡特效参数、168 散射道具、176 玩家失能、179–181 时钟、184 符卡标记。
  - 原生回调：op 136/137，实现 0–31 全表（尤其 9/11/25 大激光、4/7/12/14/16/21/27/28/29 发射器、2 妖精反弹、8 使魔环绕、18 倍速、19 当前符卡、23 Boss 名、24 已收取符卡、26 暂停等）。
  - 动画：54–62（ANM 槽位/姿态/切换/方向镜像）。
  - 难度：指令难度位/时间轴位与规则同原版；Rank 修正公式。
- 数据结构：128 敌机槽（或原版容量），每槽 ECL VM 上下文/发射器/暂停标志/掉落/符卡关联；时间轴执行器独立。
- 验收：Stage 1–8 全部 ECL 运行无 “unsupported/ignored” 日志；对拍参考实现的每帧状态。

### 6.3 子弹与激光

- 子弹池（目标 2048，按原版容量可配置）：位置/速度/角度/速度/加速度/额外状态 7 组/额外配置 18 组/标志/层/碰撞半径/精灵模板/状态（正常/生成/取消/消失）/擦弹位/计时器。
- 弹型 0–8、层数、ending_speed、spread、angle；Rank 对 count/layers/speed 的修正；9 个发射模板（0–20 索引，含各尺寸/形状/颜色）。
- 子弹 extra 全部：`0x1` 加速、`0x10` 加速向量、`0x20` 旋转/加减速、`0x40/0x80/0x100` 定时变向变速、`0x400/0x800/0xc00` 边界反弹、`0x2000` 保护、`0x4000` 换模板、`0x20000`、`0x40000` 取消、`0x80000` 音效、`0x400000/0x800000` 环绕折返、`0x1000000` 等；按旧参考 `BulletMotion/BulletUpdate/BulletCancel/BulletScoreCancel` 逐项还原。
- 碰撞：自机判定/擦弹/道具吸附半径按 `.sht`；子弹生成动画/取消动画（ANM 槽位）；擦弹计分、擦弹音效、Rank 变化。
- 激光池（256）：参数/状态机（start/duration/stop/hitbox 窗口）、渲染（ANM 条/端点）、碰撞（矩形/线判定）、取消与得分、音效、关联发射器。
- 绘制：按层（layer 0–7）排序、ANM 模板驱动（含每帧动画）、调色板偏移、屏幕外裁剪优化。
- 验收：同种子对拍弹幕坐标/类型/存在时长；视觉对拍每面典型弹幕。

### 6.4 自机与射击（12 套配置）

- 解析 8 个 `.sht`（`ShotResource`）：`ShotProfile`（hit/graze/item 半径、collect line、速度、对角线速度、死亡炸弹次数等）与 `ShotStream/ShotDefinition`（周期/敌机瞄准/外侧 bomb/激光/目标瞄准/子机瞄准/随机散布/轨道瞄准；追踪/加速/激光更新；激光绘制/爆炸/激光命中）。
- 12 套角色配置（4 队 + 8 单人）：`player00..03.anm` 图集/精灵、射击流、子机/使魔（紫/爱丽丝/蕾米/妖梦/幽幽子选项系统）、初始 BOMB 数与 BOMB 类型、速度/擦弹/收集半径、动画。
- 人/妖形态（PlayerForm）：低速/高速切换形态、过渡帧与特效、判定点显示、形态对人妖槽/道具/时间球/射击的影响；`gauge`（-111…+111 阈值/奖励状态）。
- 移动：按键/拖拽各自的原版速度（normal/focus/diagonal）、边界、历史轨迹（选项跟随）、无敌/死亡/复活/死亡炸弹（deathbomb 窗口与消耗）。
- 射击：`ShootingTimer`、power 等级（0/8/24/48/80/128 阈值）、弹幕创建/更新/命中；子机（选项）类型与轨迹/发射；与 BOSS/敌机/符卡的伤害。
- BOMB：按 `PlayerBombPatterns` 实现 16 种（含 Last 版本）：时长、无敌、消弹、伤害、范围、动画/音效/残影、Multiplier 减速；释放条件（bombs、死亡炸弹）。
- 生命/炸弹：初始/上限 8、道具 Extend、死亡掉 P、残机归零流程、Game Over/Retry。
- 验收：12 套配置切换与各自射击/BOMB/子机对拍；命中/擦弹/道具半径按 `.sht` 数值一致。

### 6.5 道具系统

- 9 类：Power(0)、Point(1)、BigPower(2)、Bomb 碎片(3)、满火力(4)、Extend/1UP(5)、擦弹分(6)、Time Orb(7)、小 Point(8)；含满火力时 Power→小 Point 转换、道具超上限丢弃、生成位置过滤。
- 物理/状态：下落（不同初始速度/重力/拖尾）、自动收集（collect line / 低速 / 全屏吸收 / 死亡/炸弹/满火力触发）、homing 到玩家、越界回收、池容量与链表/快照（可简化内部实现但行为一致）。
- 价值/奖励：Point 按高度线性价值与 human bonus 翻倍、Point Value 成长、Point Extend 阈值表（难度相关/Extra 表）、Extend 优先加命再满则加炸弹、Power 加/大 P 加 8/满 P 触发清弹与消弹音效/满 P 转换、Bomb 碎片加弹、擦弹分价值、Time Orb 价值与 Time 增加/UI 高亮、Rank 增加（收集加 rank）。
- 绘制：原版道具子弹动画/上下屏幕指示/闪烁。

### 6.6 符卡系统

- op122 解码：符卡号（0–221）、立绘索引、奖励、SJIS 名称、所有者名、练习评论；初始化符卡状态/倒计时。
- 符卡阶段：开始（清弹、符卡背景 ANM、魔法阵、面板、音效/标题提示）、进行（HP/计时/奖励衰减、时间奖励/Last Spell 判定）、结束（收取 CAPTURE / 失败 / 超时 / 避弹等级；清弹与取消敌机/得分/掉道具；播放收取/失败演出）。
- 222 张符卡的记录（名称/所有者/难度/尝试/收取/练习最佳）；符卡面板 UI（原版字体/布局/阶段血条/计时）。
- 与 Time/Last Spell：时间球收集数 vs 每面每难度 quota（`quotas[]` 表）、Last Spell 触发与奖励、Stage 8 夜长 Bonus。
- 验收：每张符卡的名称/编号/奖励与 ECL 一致；收取/失败/超时结果与参考一致。

### 6.7 时间 / 夜 / 关卡流程

- 关卡时间轴（ECL timeline 0..3，含对话/消息/信号/等待/Boss 中断/难度过滤）；关卡开始/加载/标题卡/对话/Boss 战/通关/进入下一面/Game Over/Retry。
- Time Orb 收集、`time_orbs/total_time_orbs`、`last_spell_requirement` 表、`clock_time`（0–12，每 15 帧 +1 的演出）、夜 Bonus 结算公式（Stage 8：`(12-clock)*2000000`）、Stage 8 结束/结局分支。
- 每面背景/音乐/敌机/Boss 选择表（含 Stage 4A/4B 分支条件）。

### 6.8 对话、关卡脚本与演出

- `msg*.dat` 字节码解释器：消息/立绘（`face_*.anm` 的 4 个 portrait 槽位与文本行）/选择项/等待/演出指令/中断/队伍与难度分支；与旧参考 `Dialogue.cpp` 对拍。
- 关卡标题/文字（`stgNtxt.anm`）、加载画面（`loading*.anm`）、Stage Clear、Boss 名/符卡名、警告叹号/箭头。
- `.std` 背景脚本：对象/相机/滚动/层/动画（`BackgroundFlow/BackgroundObjects/BackgroundScript`），配合 `stgNbg.anm` 材质渲染原版动态背景。

### 6.9 菜单与流程（完整列表）

- 启动/标题动画（`title01.anm` 7MB 原版动态标题）：原版标题菜单（Start / Extra / Practice / Spell Practice / Replay / Music Room / Options / Quit）。
- 角色/队伍选择（12 配置、立绘/名称/难度）；难度选择；开始游戏。
- Practice：关卡选择（每面+难度）、符卡练习（222 张、按角色/关卡筛选/锁定规则/Last Word）。
- Replay：列表/播放/录制控制（重试/减速等）；内置 `demorpy*.rpy`。
- Music Room：21 曲目名称/评论/播放/解锁；Options：音量/BGM/SFX、按键、窗口、其他原版选项。
- 游戏内 Pause 菜单（Resume/Retry/Return to Title/Options/Key Config 等）；Game Over/Retry。
- Result 画面：分数/点/擦弹/被弹/炸弹/符卡/时间/夜 Bonus/总评/最高分；各难度/角色记录更新。
- Ending/Staff：14 个 `.end` 脚本 + 37 张 JPG、滚动 Staff、结局分支（角色/难度/条件）。
- Extra / Last Word：解锁条件、17 个 Last Word 战、失败/成功流程。

### 6.10 存档、Replay 与统计

- 分数/记录文件（SD `/sdcard/th08/save/` + NVS 小键）：12 角色 × 5 难度 HiScore、222 符卡记录（名称/尝试/收取/练习最佳）、通关记录（含 Retry/无 Retry）、练习记录、统计（PlayTime、被弹/炸弹/擦弹/时间球等），格式自带版本与校验，支持原子写入/掉电安全；兼容迁移当前 `dm_hi`。
- Replay：确定性回放（RNG seed + 每帧输入 + 关键状态校验），录制/保存/读取/播放/列表/导出（可选兼容原版 `.rpy` 若可行）；重试/暂停/减速种子处理与旧参考一致。
- 目标：关机重启后所有记录保留且与旧参考字段语义一致。

---

## 7. 渲染系统

### 7.1 画面输出与布局

- 输出 460×460 RGB565 双缓冲，QSPI 80MHz 异步；保留 `dm_gfx` 快速路径。
- 原版 640×480：战场 384×448 + 四周 HUD/边框。设备方形屏方案（推荐 A，原型阶段确认）：
  - A：战场按 460/448=1.0268 等比映射（384→394 宽，居中 33px 边），HUD 重排至上下安全条（半透明/原版素材重排版）；玩法几何与原版 1:1 比例。
  - B：完整 640×480 帧等比缩到 460×345（0.719×），上下各 57px 黑边放 HUD；UI 布局更接近原版截图但战场小、文字需缩放。
  - 决策点：§16；无论哪种，弹幕坐标/碰撞/自机判定均按原版逻辑坐标，渲染层做统一变换。
- 原版 HUD：分数/HiScore/残机/符卡(炸弹)/Power/Graze/点/时间/人妖槽/符卡面板/Boss 血条分段/剩余时间/弹幕警告/道具提示/文字弹幕。

### 7.2 ANM VM 完整实现

- 依赖旧参考 `AnmExecutor/AnmVm/AnmLayout` 语义：脚本指令全 opcode（精灵设置、跳转/循环、位置/缩放/旋转/翻转/显示、颜色 RGBA 插值、混合模式、UV 滚动、插值 0–6、中断、停止/结束/隐藏、锚点、裁剪/可见性等）。
- 每实例 3 槽位（ECL/子弹/道具/激光/背景）；执行预算与错误处理（非法数据必须拒绝并记录，不得崩溃）。
- 混合模式：无、alpha、加法、乘算等原版语义（RGB565 快速实现；alpha 用 4bit/8bit 精度与原版视觉对齐）。
- 渲染：精灵矩形裁剪、缩放/旋转（affine）、镜像、颜色调制、UV 滚动、层（z）排序/偏移（战场 640×480 坐标系到 460×460 的偏移）。
- 纹理解码：运行时由包内预转换纹理直读 RGB565/ARGB4444/索引色；不逐帧解码 PNG/JPG。

### 7.3 特效、背景与文本

- 效果：`eff01–09` 全套、符卡背景（魔法阵/旋转/闪烁）、Boss 气场、子弹/道具动画、敌机拖尾、爆炸/清弹粒子、屏幕震动/白闪/变暗、时钟特效。
- 背景：`.std` 脚本 + `stgNbg.anm` 多层滚动/动画/雾/3D 感对象（摄像机）；若全 3D 背景在 ESP32 过重，按旧参考已实现的背景渲染路径做等价简化需以参考截图对拍通过（仍须视觉一致，不得只剩静态图）。
- 文本：原版字符图集 + 像素字体渲染；消息文本换行/立绘/对话框/选择光标；所有菜单文本；CJK 字体从 `cp932.bin`/原版图集还原。
- 阶段目标：与旧参考渲染（主机截图）在同帧状态逐区域对比（允许设备像素密度差异但构图/颜色/元素必须一致）。

### 7.4 渲染性能预算（关键）

- 目标：Normal 全关卡 60 FPS；Lunatic 最坏场景（如 Stage 8 高弹量）≥30 FPS，并尽量 45+。
- 预算（16.6ms/帧 @60）：
  - 面板传输：异步 QSPI 与渲染重叠；80MHz 下全屏约 10–13ms 已接近帧预算 → 优化传输策略（只发游戏区 460×448=412KB；HUD 区域仅变化时发；或用 60/80MHz 实测）。
  - 背景：预烘焙/缓存条带整行复制（目标 ≤4ms）；动态 `.std` 背景仅在需要的区域重绘缓存。
  - 子弹/激光/精灵：预裁剪精灵行 run-length/4px 批量复制、按 y 排序（已做）、避免每像素分支；目标 2000 弹 ≤8ms；必要时对子弹层用硬件 PPA/并行空核（Core1 音频占用，谨慎）。
  - ANM/特效：限制同屏特效数量；缓存预渲染帧。
  - 文字/HUD：缓存不变文本，仅局部重绘。
- 性能工具：组件级计时埋点（update/GC/render/bg/bullets/effects/hud/DMA wait），串口 1 秒汇总；主机模拟器可跑无设备逻辑性能（非渲染时序）。每个里程碑回归测试。
- 若 60fps 不可达：优先保 30fps 稳定；通过降低内部渲染分辨率 + PPA 放大（保持 460×460 面板输出）等方式评估，但必须保证可读性与原版观感。

---

## 8. 音频

- 音效：39 个 `se_*.wav` 全部编译/重采样并混音（多声部、优先级、声像 pan、循环音效、音量）；事件映射覆盖发射/命中/擦弹/道具/符卡/炸弹/死亡/菜单/Boss/警告等（旧参考 `SoundEffects.cpp` 事件表为准）。
- BGM：21 首（`th08_00..th08_20` 等）流式播放：
  - 解析 `thbgm.fmt` 全部字段（含循环点/速度等；若字段含义不确定需逆向验证）；
  - 按场景切换曲目（标题/关卡/Boss/结局/Staff；`Dialogue.cpp` 的 songs 表）；支持淡入淡出、暂停/恢复、跨曲不爆音、欠载保护；
  - Music Room 完整播放与解锁；
  - 与系统音乐播放器互斥/恢复逻辑保持现有会话行为。
- 音频与性能：音频任务固定 Core1，BGM 缓冲放 PSRAM（内部 RAM 留给 I2S DMA）；实时优先级防欠载；内存/卡顿测试。

---

## 9. 输入与交互

- 触控（主输入）：
  - 拖动相对移动（保留手指偏移）；多点触控支持判定与操作（评估 CST820 驱动能力，面板若仅单点则用按钮替代）；
  - 自动射击（默认开，可在设置切换为手动射击按钮）；低速/Focus 按钮（按住或切换两种模式可选）；BOMB 按钮；Pause 按钮/区域；
  - 菜单：点击/拖动列表；原版菜单流程用触控热区适配；
  - 触控灵敏度/死区设置；防误触（拖动后松手不触发点击）。
- 硬件按键：上键短按暂停、下键短按 BOMB、上键长按退出（保留）；可在 Options 配置。
- 输入状态进入 Replay 录制（逐帧按键位图），确保回放确定性。
- 输入延迟：触控读取与逻辑帧对齐（≤1 帧）。

---

## 10. 性能、内存与加载工程

- **加载**：进入关卡/符卡练习/Replay 时显示 Loading 画面并在后台加载；切关不重启会话；加载失败/资源缺失给出明确提示而不是半初始化。
- **PSRAM**：统一 arena/pool，禁止频繁 malloc/free；资源释放后归还池；运行时监控 `heap_caps` 日志。
- **内部 RAM**：目标始终保留 ≥30KB 连续 DMA 块；任何新增内部分配需说明峰值；避免在任务栈放 PSRAM 的任务里碰 flash/NVS。
- **稳定性**：长时间（30min+）自动运行 Stage 1–8/Lunatic/符卡练习无 assert、无 OOM、无泄漏（heap 稳定）、无看门狗。
- **性能验收矩阵**：每个阶段 × 难度（Easy/Normal/Hard/Lunatic）在自动演练下的 FPS p95/p1、渲染时间、内存峰值、加载时间；记录到 `docs/perf-report.md`。

---

## 11. 测试与验证方案

### 11.1 主机对拍（最高优先级）

- 在主机上编译旧参考引擎（仅玩法/ECL/ANM 语义，不含旧 ESP32 渲染），提供统一 driver：
  - 输入脚本（按键/时间/随机种子/难度/角色/关卡）→ 每帧状态导出：RNG calls、敌机位置/生命/阶段、子弹列表（位置/类型/状态/extra）、激光、道具、自机位置/生命/炸弹/形态/槽/火力/擦弹/分数、符卡状态、计时/时钟/时间球、对话/背景状态；
  - 与我们的新运行时在主机模拟器上输出同样字段逐帧 diff（哈希比对 + 首个差异定位）。
- 覆盖：全部 9 个正式 ECL、9 个 sp、6 个 Extra/Last Word、4 难度、全部 12 自机、全部射击流/BOMB/道具/符卡；固定种子回放对比。
- 特殊项逐条测试：Rank 变化、擦弹、Point 价值/Extend、Time Orb/Last Spell、Boss 阶段切换/超时、死亡炸弹、符卡收取/失败/超时。

### 11.2 画面/音频验证

- 主机渲染器输出整帧 PPM/PNG；对拍旧参考渲染器在相同状态帧的输出做差分（enemy/bullet/ANM/UI 分层检查）；关键场景人工审阅。
- 设备：定期抓缩略图/全屏（串口/网络日志）确认色彩/布局；音频检查日志（无欠载、曲目切换正确）并人工听测。
- 资源清单检查：`th08_pack_verify.py` 确保每个 ECL 引用的 ANM/脚本/字体/贴图全部存在，无“缺失”日志。

### 11.3 设备自动化

- `CONFIG_TH08_AUTOSTART` 模式：
  - 自动演练全部关卡（按难度/自机/练习），统计 FPS/内存/加载时间/异常日志；
  - 脚本注入触摸/按键事件测试暂停/菜单/设置/存档/退出；
  - 30–60 分钟 soak；重启后验证存档/记录/设置保留；
  - 日志中禁止出现 `assert/Guru/unsupported/ignored/missing`。
- 回归清单：每次提交必须跑主机单测 + 至少一轮设备自动演练。

---

## 12. 分阶段里程碑与排期

> 估算为 1 名熟悉该代码库的工程师投入（含测试），并行可压缩。总工期约 12–18 周。每个阶段结束需满足退出标准并提交可运行版本。

| 阶段 | 内容 | 关键交付 | 退出标准 | 估算 |
|---|---|---|---|---|
| **P0 基础设施与数据管线** | 精确数值层（Extended/Scalar/RNG/Timer）与主机对拍框架；`th08_full_pack.py`（全资源→SD 包）与 `dm_pack/dm_archive` 读取；每阶段 PSRAM/加载基准；ANM/ECL/msg/std 解析器与校验 | 主机 oracle 可跑旧参考并导出 trace；全资源包可生成/校验；新引擎能加载任一阶段资源并用假关卡显示 | 数值层/RNG 单测通过；资源包覆盖 24 ECL/113 ANM/39 SFX/21 BGM 表；PSRAM/加载数据 | 1.5–2 周 |
| **P1 核心玩法运行时** | 完整 ECL VM（含激光/async/中断/native/动画）；子弹池+全 extras+碰撞/擦弹/取消；激光；自机 12 配置/.sht/选项/形态/槽/射击；9 类道具；符卡系统；Time/Clock/Last Spell；Rank；计分/存档结构 | 主机上 Stage 1/2 与参考逐帧对拍；全系统单元测试 | Stage1/2 全难度/全自机/全 BOMB 对拍通过；全部 ECL 无 unsupported；符卡/道具/时间/符卡记录行为一致 | 3–4 周 |
| **P2 渲染/ANM/文本/背景** | 完整 ANM VM 与渲染（缩放旋转/混合/插值/UV）；原版纹理管线与缓存；HUD/符卡面板/弹幕警告；`.std` 背景与动态背景；对话/立绘/关卡文本/加载图；特效/魔法阵/屏幕效果 | 主机渲染截图与参考逐区对比；设备可显示 Stage1/2 完整原版画面 | Stage1/2 画面达到原版构图/元素/色彩；ANM 全部 opcode 支持；文本无缺字 | 2.5–3 周 |
| **P3 全量内容接入** | Stage 3–8（含 4A/4B）ECL/背景/敌人/Boss/音乐；Extra/17 Last Word；12 个 sp 符卡练习 ECL 与对应资源；全部对话/结局/Staff；关卡标题/加载 | 全关卡/练习可从标题或自动测试进入并通关 | 24 个 ECL 全运行；所有关卡画面/音乐/对话/结局可用；packs 覆盖 100% 资源 | 2–3 周 |
| **P4 菜单/存档/Replay/Practice** | 原版标题动画与菜单、角色/队伍/难度选择、Practice、Spell Practice 列表、Replay 录放/内置 demo、Music Room、Options、Result、Ending/Staff、Extra 解锁、暂停/Retry/Game Over | 完整流程走查 + 存档落盘 | 所有原版菜单流程可用；重启后记录保留；Replay 可录可放并与原版确定性一致 | 2–3 周 |
| **P5 音频全量** | 39 SFX 事件映射/混音；21 BGM 完整循环点/场景切换（关卡/Boss/结局/Staff/Music Room）；淡入淡出/暂停/欠载 | 音频事件表/听测报告 | 所有场景音画同步；无欠载/爆音；Music Room 全曲可听 | 1–1.5 周 |
| **P6 性能与稳定性** | 设备性能剖析与优化（背景/子弹/激光/特效/传输）；Lunatic 高弹量目标；内存/加载/soak；QSPI 时钟稳定性验证与回退方案 | 性能报告 + 优化版本 | Normal 全关卡 60fps 目标；最坏 ≥30fps；30–60min soak 无异常；内存达标 | 2–3 周 |
| **P7 验收与打磨** | 全套对拍回归、设备自动演练、缺陷清零、文档/发布构建（去掉调试 autostart 或保留可选）、用户操作手感微调 | 发布候选版 + 验收报告 | 验收矩阵全部通过；“零占位/零简化”清单清零 | 1.5–2 周 |

**关键路径**：P0 数值/资源 → P1 ECL/子弹/自机 → P2 ANM/文本 → P3 全内容 → P6 性能验收。建议 P2 渲染与 P1 部分并行（不同人/子代理），P4 菜单可在 P2 渲染完成后尽早并进。

---

## 13. 风险登记与缓解

| 风险 | 影响 | 概率 | 缓解 |
|---|---|---|---|
| 渲染带宽不足（全屏 460×460 @60 需 80MHz） | 60fps 不可达/撕裂/黑线 | 中 | 先做带宽与 80MHz 稳定性实验；局部刷新/只刷游戏区；必要时 PPA 放大；性能验收允许 30fps 最低线 |
| ECL/定点语义对拍不精确 | 弹幕与计时偏差、回放不一致 | 中 | 复用参考数值层语义并建立逐帧 trace diff；先做黄金用例 |
| ANM 脚本/动画复杂、资源量 98MB | 实现工作量大、加载慢/内存超 | 高 | 阶段化加载+缓存；编译期预解析/校验；先做 Stage1 纹理/脚本基线再推广；对拍参考渲染器 |
| 全量资源超 PSRAM/内部 RAM | OOM/卡顿 | 中 | 按阶段流式加载+LRU；纹理压缩（4444/565/缩放）；每个阶段做 PSRAM 峰值预算与 soak |
| SD 读取速度/稳定性 | 加载慢、BGM 欠载 | 中 | 预编译优化包（无 LZSS/无解压）；按块预读；Loading 画面与异步预取；实测 SD 吞吐 |
| 参数/公式细节缺失（符卡奖励、Rank、夜 Bonus、循环点） | 数值不一致 | 中 | 以旧参考源码 + 实机/数据逆向核对，写单测固定行为 |
| 内部 RAM 紧张（I2S DMA/网络/LVGL） | 音频启动失败/崩溃 | 中 | 全部大缓存 PSRAM；内部 RAM 预算表 + CI 检查；会话期间释放非必要缓存 |
| 触控手感与原版差异 | 体验不符 | 中 | 可配置射击/低速/多点方案；保留硬件键；真机反复试玩与延迟测量 |
| 范围过大导致长期半成品 | 无法收敛 | 高 | 按里程碑交付可运行版本并保持主干可玩；每阶段有最终验收清单；不做“临时占位”合入主干 |
| 版权/数据分发 | 不能公开携带原版资源 | 低 | 固件不含原版素材，仅读用户自有 th08.dat/thbgm.dat；工具不入库生成物 |

---

## 14. 代码重构与清理清单

1. **保留**：`components/danmaku` 现有渲染快速路径（`dm_gfx` 基础 blit/文本）、会话双缓冲/帧调度/音频基础设施、SD/配置 worker 模式；将逐步扩展为上述模块结构。
2. **重写**：`dm_ecl.cpp`（拆分为完整 ECL 模块）、`dm_game.cpp`（拆分为 game 子模块）、`dm_stage1.cpp`/自研 Sakura Stage 作为附加关卡保留但默认隐藏（或移到 `extra` 菜单），不混在原版流程中。
3. **移除/替换**：内嵌 `game_pack.bin` 方案（改为 SD 优化包为主；可保留小体积开发包）；旧的“占位英文符卡名/简化道具/通用 BOMB”全部删除，替换为原版数据驱动实现。
4. **旧参考目录**：`archive/legacy-th08/` 不参与固件构建，仅作为语义/对拍参考；不要从新引擎 include。
5. **测试基础设施**：`tools/sim` 扩展为全系统模拟器（输入脚本、状态 trace 导出、截图、oracle diff）；`tools/th08_ecl.py` 保留反汇编/编译/统计；新增 `tools/th08_full_pack.py`、`tools/th08_pack_verify.py`。
6. **文档**：每次阶段完成更新 `docs/th08.md`、`docs/th08-gaps.md`、`docs/th08-full-port-plan.md`、性能报告与验收清单。
7. **提交纪律**：小步提交，每条提交可独立构建/测试；不把破坏性大重构与玩法改动混在一起；保留 `main` 可回退点。

---

## 15. 第一个迭代（Sprint 1）具体任务清单

1. 在主机上编译旧参考玩法层（剥离 ESP32 文件/图形层）并跑通 Stage1，导出 trace JSON/二进制格式；定义 trace 字段。
2. 实现 `core/dm_math`（Extended/Scalar/RNG/Timer）并从旧参考移植单测（RNG 序列、三角、加减乘除、舍入）；通过相同输入输出验证。
3. 实现 `tools/th08_full_pack.py` v0：打包 Stage1 所有资源（ECL 编译、ANM 解析、纹理转换、msg、face、stg1txt、bg、audio 表）+ `th08_pack_verify.py`。
4. 实现 SD 包读取与新会话启动流程（Loading 画面），在设备上从 SD 加载 Stage1 资源（沿用现有 Stage1 逻辑先跑通加载/释放与 PSRAM 峰值日志）。
5. 搭建 `tools/oracle` 对拍脚本：固定种子+输入脚本跑 Stage1 前 600 帧，对比旧参考与新引擎状态（此时新引擎逐步替换 ECL/子弹实现）。
6. 更新 `docs/th08-gaps.md` 任务状态表，开始 P1 的 ECL 完整化（先补 95/128/异步/中断/native，跑通 Stage 1–2 剩余模式）。

---

## 16. 待确认的决策点

1. **屏幕布局**：A（战场 1:1 比例映射 460×460，HUD 重排上下条）还是 B（完整 640×480 缩放 460×345 + 上下黑边 HUD）？建议 A。
2. **资源来源**：接受“PC 离线编译 `th08.dat`→SD 优化包”作为正式流程吗？还是必须支持设备上直接解析原版 `th08.dat`？计划两者都做（优化包为主、原档兜底）。
3. **文本语言**：默认原版日文/原文 UI（像素级还原），还是提供中文替换？可做“原文默认 + 可选中文补丁”。
4. **自机选择范围**：12 套配置（4 队 + 8 单人）全做，确认单人配置是否只用于 Practice/Last Word 流程。
5. **Replay/存档兼容**：需要兼容原版 `.rpy`/`score.dat`，还是采用自有格式（仅保证功能与数据语义一致）？若兼容需额外逆向投入。
6. **Extra/Last Word**：是否随首版一起上线，还是作为 P3 末尾的独立里程碑？计划包含但可排在最后验收。

---

## 附录 A：原版数据统计（来自 `th08.dat`）

- ECL：24 个（0.96MB）：`ecldata1..8`（含 4a/4b）、`ecldata1sp..8sp`、`ecldata_al/rm/sk/ym/yy/yk`；Stage1 53 subs/1455 insns，Stage8 156 subs/3268 insns。
- ANM：113 个（97.98MB）：`title01` 7.2MB、`eff09al/sk` 8.1MB×2、`face_*` 30 个约 40MB、`stgNbg` 0.8–2.8MB、`stgNenm` 0.13–0.39MB、`stgNtxt` 0.26MB×9、`player00..03`、`etama`、`enemy`、`front`、`ascii`、`loading*` 12 个。
- 音效 39 个（2.06MB）：bonus/bonus2/border/cancel00/cardget/cat00/damage00/damage01/enep00/enep01/extend/graze/gun00/invalid/item00/item01/kira00/kira01/kira02/lazer00/lazer01/nep00/ok00/ophide/opshow/option/pause/pldead00/plst00/power0/power1/powerup/select00/slash/tan00/tan01/tan02/timeout/timeout2。
- BGM：`thbgm.fmt` 21 首（`th08_00`…`th08_20`、`th08_13b`），44.1kHz 立体声 16bit。
- 对话 `msg*.dat` 33 个；结局 `*.end` 14 个 + JPG 37 张（4.16MB）；背景脚本 `.std` 18 个；射击配置 `.sht` 8 个；内置 Replay 4 个。
- 常量：`spell_count=222`、`shot_count=12`、`stage_count=9`、`difficulty_count=5`、`last_word_count=17`。

## 附录 B：旧参考源码 → 系统映射（重构时查阅）

| 旧参考文件 | 用途 |
|---|---|
| `EclVm/EclProgram/EclMotion/EclEmitter/EclLifecycle/EclControl/EclScene/EclNative/EclNativeProjectiles/EclAnimation/EclSpawn/EclInterpolation/EclVariables/EclTimeline` | 完整 ECL 语义（含原版回调/生命周期/时间轴） |
| `BulletState/BulletCreation/BulletPattern/BulletMotion/BulletUpdate/BulletCancel/BulletScoreCancel/BulletDrawing/BulletFlow/BulletTemplates` | 子弹/激光对象、弹型、extra、取消、得分、渲染 |
| `PlayerSetup/PlayerForm/PlayerGauge/PlayerMotion/PlayerMovement/PlayerLife/PlayerCollision/PlayerShots/ShotFiring/ShotResource/ShotUpdate/ShotHit/ShotDraw/ShotResource/PlayerOptions/PlayerBomb*` | 自机/射击/形态/槽/炸弹/子机 |
| `ItemSystem/ItemPool/ItemRewards/ItemUpdate` | 9 类道具与奖励 |
| `SpellSystem/SpellFlow/SpellPresentation/SpellHistory/SpellBackground/SpellDrawing/SpellProgress/SpellUpdate` | 符卡系统/记录/背景/UI |
| `Dialogue/MessageProgram/TextRaster/JapaneseFonts/Localization` | 对话/文本/原版字体 |
| `AnmExecutor/AnmLayout/AnmResource/AnmLibrary/AnmRenderer | ANM 脚本/纹理/渲染 |
| `BackgroundFlow/BackgroundObjects/BackgroundScript/BackgroundView` | `.std` 动态背景 |
| `Enemy*/EnemyPhases/EnemyDrops/EnemyFamiliars/EnemyRetirement.*` | 敌机系统、阶段/掉落/使魔/退休 |
| `ScoreFile/GameplayStart/GameplayScene/Result*/Ending/Practice*/Replay*/MusicRoom/Title*/UiMenus/Options` | 分数/流程/练习/回放/音乐室/标题/菜单/结果/结局 |
| `Rng/Timer/GameMath/Arithmetic/GameValues/GameGauge` | RNG/计时/数值/游戏值/槽 |
| `PlayerBomb*.cpp`、`ShotResource` | 炸弹模式与 `.sht` 解析 |
