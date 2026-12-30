# TH08 还原度核对清单（逐项对照 `th08-gaps.md` / `th08-full-port-plan.md`）

状态标记：`[x]` 主机模拟器已验证且与原版语义一致；`[~]` 部分实现/近似；
`[ ]` 未实现。每项必须能指出代码位置或验证方式。

> 验证方式：「sim」= `tools/sim/dm_sim` 可跑（含 1800 帧无 unsupported），
> 「src」= 已对照 `archive/legacy-th08` 语义移植但仍需对拍/实机确认。

## 1. 关卡与内容

| 项目 | 状态 | 说明 |
|---|---|---|
| 正式关卡 Stage 1–8（含 4A/4B） | [x] sim | 24 份原版 ECL 全部加载运行；Stage Select 可选 1–8/4A/4B；通关续关 |
| ECL 原始字节码（可变长指令 / op122 数据） | [x] sim | `dm_ecl.cpp` 按字节偏移执行，op122 244 字节完整 |
| 符卡练习 `ecldata*sp` | [~] | 已打包进 pack，运行时可按 variant 11..18 加载；菜单入口未做 |
| Extra / Last Word `ecldata_*` | [~] | 已打包（variant 21..26），Last Word 流程/解锁未做 |
| 关卡文本 `stgNtxt.anm` 标题卡 | [x] sim | 9 张卡（1–8/4A/4B）打入 full 包；开场黑屏 560 帧播放原版 4 条脚本（Stage N / 关卡名 / 诗句 / BGM 行），点击跳过 |
| 对话 `msg*.dat` + `face_*.anm` 立绘 | [~] sim | 33 份 msg 编译为 DLG1 UTF-8 程序，时间轴 op6/7 接入，对话框+换行+自动/点击推进；4 槽立绘 `face_*.anm`（19 个文件，126×254 / 254×254 表情差分）经对话指令 1/2/5/15/17 驱动、ANM 脚本滑入/淡入/压暗/退场，按 shot 与关卡选脸；op3 文本颜色（4 色说话人调色板，Configure 更新说话人色槽）+ Selection/ReadSelected 选择肢（两行高亮/压灰、触屏点选、FinalA/FinalB 分支）+ Skippable/TextboxVisible 已接，选择移动/确认音效 se_select00/se_ok00 已播；原版无配音资源 |
| 结局/Staff `.end` + JPG | [ ] | 未做 |
| 背景：各面静态底图 | [~] | 只打包 bg/bg2（Stage1/2）；Stage3–8 借用 Stage1 底图（bg ANM 全是 `.std` 用噪声贴图，静态替换无意义） |
| 背景：`.std` 动态脚本 | [ ] | 未实现 |
| 敌人/Boss 原版 ANM 图集与动画 | [~] sim | `dm_anm.*` 解释器（全 op 表）+ 16 张 enm 图集（enemy.anm、stg1–8enm、4A/4B、6 张 Extra）；ECL 54/55/56/57/58/59/60/61/62 全接、朝向姿态 update_pose、卫星动画；拖尾 op157、受击闪白(color2) 未做 |
| BGM 21 首 + Boss 曲切换 | [~] sim | 曲表已打包；各面道中/Boss/Last Spell 按 `stage*.std` 与对话 op7 Music 切换（Extra 用 th08_16/20）；仅剩循环点/淡入淡出/Music Room |
| 音效 39 个 | [~] | 已打包 9 个；39 个音效表未全量接入 |
| 菜单：标题/关卡选择/设置/暂停/结算 | [x] sim | 标题 GAME START/STAGE SELECT/SETTINGS/EXIT；3x3 关卡选择；暂停 RESUME/RETRY/TITLE/SETTINGS/QUIT；通关结算页（SCORE/HI/GRAZE/TIME ORBS/CAPTURED/POINT VALUE） |
| 菜单：角色/难度选择 | [x] sim | GAME START → 12 配置角色选择 → 难度选择 → Stage1；StageSelect 直接用当前角色 |
| 菜单：Extra / Practice 等 | [~] sim | 标题新增 EXTRA（6 角色 Extra/Last Word：variant 21–26）与 SPELL PRACTICE（1–8 面 variant 11–18）页面；Replay/Music Room/Options/Ending 未做 |

## 2. 玩法系统

| 项目 | 状态 | 说明 |
|---|---|---|
| ECL 指令集（含激光/异步/中断/native/动画槽） | [x] sim | 114–121/154/167/170–172、135、88/89/125/126、136/137；Stage1–8 无 unsupported |
| 原生回调 0–31 全表 | [~] | 2/3/5/6/10/13/15/17/18/19/20/22/23/24/30/31 有效果，4/7/21 结界反弹(warp)，9/11/25 巨激光，12/14 幻影弹；16/27/28/29 已实现（familiar 命中/弹变敌/倍速），26 仅记录标志 |
| 敌人拖尾 op157 | [ ] | 仅分派为空操作 |
| 动画槽 54–62 | [ ] | 空操作（无 ANM 执行器） |
| 子弹池 / 9 弹型 / 层 / rank 修正 | [~] | 池 1400，96–104 弹型按层/rank；子弹 extra 仅 0x40/0x100 |
| 子弹 extras 全量 | [~] sim | 按 BulletCreation/BulletMotion 语义移植：0x1 加速、0x10 恒力、0x20 旋转加减速、0x40/0x80/0x100 间歇变换、0x400/0x800/0xc00 边界反弹、0x400000/0x800000 越界环绕、0x20000 定时清除、3 级 extra 链式激活；0x2000 脱屏保护已做；0x4000/0x1000000/0x80000 跳过 |
| 自机碰撞/擦弹/擦弹计分 | [~] | 半径固定；擦弹 +120 分；未按 .sht/难度区分 |
| 激光池 64 + 状态机 + 碰撞/擦弹 + 渲染 | [x] sim | op114/115 创建；蓄力/持续/收缩；矩形段碰撞 |
| 自机 12 套配置（4 队 + 8 单人） | [~] | .sht 已按 character 映射；无角色选择 UI；单人子机固定 4 点布局 |
| 人/妖形态（focus） | [~] | focus 切 .sht；形态阈值/演出未做 |
| 人妖槽阈值与 HUD | [~] sim | 角色阈值表（character 3/10/单人限幅）与加成判定；底栏上方人妖槽条；BOMB/Time Orb 涨落 |
| 自机射击流 `.sht` | [x] sim | create 1/5/6/7/8 + update 1/3/4/5；20 帧脉冲；火力阈值选流 |
| 子机（4 options） | [~] | 单人有 4 点布局与子机激光；轨迹/环绕/角色差异未做 |
| BOMB 8 角色×人/妖 + Last 版 | [~] | 按角色/形态取 BOMB，时长/伤害/清弹节奏/Last 加长；专属弹幕/画面未做 |
| 死亡炸弹窗口 | [~] sim | 有弹时被弹进入 8 帧窗口，窗口内 BOMB = 死亡炸弹（耗 2 弹，Last 版），否则死亡 |
| 生命/炸弹上限/道具 Extend | [~] | 道具 Extend 可+命/加弹；死亡掉 P 未对齐原版 |
| 9 类道具与结算 | [x] sim | 见 `item_collect` |
| Time Orb / 点值成长 / Point Extend | [x] sim | 见 `add_time_orbs` / `point_extend_threshold` |
| last_spell_requirement quota 表 | [x] src | 32 项表已编码；Last Spell 判定未做 |
| 小时钟 clock_time / Stage8 夜 Bonus | [~] | 字段有；op179/180/181 未接演出；夜 Bonus 未结算 |
| 符卡：真实符卡名/所有者/奖励 | [x] sim | op122 → 222 张表 + 中文图集 |
| 符卡：阶段流程（清弹/计时/收取/失败/超时/奖励衰减/历史 222 条） | [~] sim | op122 清弹+计时+奖励衰减+收取判定+奖励分+Time Orb 奖励（阈值公式），HUD 显示 BONUS；记录数组有；失败演出/历史 UI 未做 |
| Rank 系统 | [~] | `ecl_add_rank`/`op152` 发射修正；擦弹/道具加 rank 有；曲线/难度上下限未做 |
| 计分 / Extend 计分 | [~] | 主要来源已有；公式细节未完整对拍 |
| 存档（12 角色×5 难度/222 符卡/通关/统计） | [ ] | 仅 `dm_hi` 与设置项 |

## 3. 渲染与演出

| 项目 | 状态 | 说明 |
|---|---|---|
| 460×460 RGB565 快速渲染、按 y 排序弹幕 | [x] | 保留 |
| 中文文本（符卡名/所有者） | [x] sim | UTF-8 + 14×14 图集 414 字（仅符卡表用字） |
| 原版 HUD 布局（人妖槽条/符卡面板/分段血条/道具指示/警告） | [~] | 顶栏 SCORE/HI/LIFE/BOMB、底栏 POWER/GRAZE/TIME/PT、Boss 血条+名+符卡名 |
| 激光渲染 | [x] sim | 光带 + 高亮核心 |
| 符卡背景/魔法阵/特效/屏幕震动/闪白 | [~] | flash 计时器有；op128/139/140 特效、魔法阵未渲染 |
| 关卡标题/加载图/警告感叹号/箭头 | [ ] | 未做 |

## 4. 音频

| 项目 | 状态 | 说明 |
|---|---|---|
| BGM 流播放 + 3 首场景曲 | [~] | 标题/Stage1/Stage2，无 Boss 曲 |
| 音效 9 个 | [~] | 9 个原版音效混音 |
| 39 音效 + 21 BGM + 循环点/淡入淡出/Music Room | [ ] | 未做 |

## 5. 工程/验证

| 项目 | 状态 | 说明 |
|---|---|---|
| 主机模拟器（截图/输入脚本/关卡/难度） | [x] | `tools/sim/dm_sim` |
| 全关卡×难度无 unsupported 检查 | [x] | 每轮提交前跑 |
| 主机 oracle 对拍（编译旧参考导出 trace） | [ ] | 未做 |
| 性能矩阵 / 长时 soak | [ ] | 需真机；本机无设备 |
| 文档同步（th08.md / th08-gaps.md / 本清单） | [x] | 每里程碑更新并 push |

## 下一批工作顺序

1. BOMB 角色化 + 死亡炸弹窗口 + 自机死亡流程。
2. 符卡阶段流程（计时/奖励衰减/收取判定/记录）与 Last Spell 门槛判定。
3. 对话系统（msg*.dat 字节码 + face 立绘）与关卡标题/警告。
4. 角色/难度选择菜单；Practice/Spell Practice 入口（ECL 已在包内）。
5. 子弹 extras 全量 + 原生回调剩余（弹幕变换/巨激光）；敌人/Boss ANM。
6. 音效/BGM 全量；存档/Replay/Result；oracle 对拍。
