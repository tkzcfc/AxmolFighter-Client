# mugen 战斗模拟 ECS 重写设计（sim v2）

> 成员退场回放契约：当前 `.mgrp` 为 **v25**，快照为 **30**、setup 封套保持 **3**。终局哈希 `finalWorldHash` 包含 v30 快照，回放读取拒绝 v24。回放 v24 在 `SystemCommand` 末尾追加标签 6 `RemoveParticipantCommand{uint32_t slot}`；既有标签 0–5 的编码不变。下文 v24 及更早版本的阶段记录保留为历史。退场命令允许重复及不存在的槽位，活动槽位查询幂等忽略；权限和 party 资料处理由权威上层负责，不加入世界快照布局。

> 状态：S0–S8 全部完成（2026-11-18）。`mugen::sim` 是唯一战斗与城镇模拟实现；`sim_legacy/`、`core/bt/`、`core/ecs/System.h` 与 `MG_NEW_SIM` 已删除。
> 第 8 阶段旧结构清理已实施（2026-12-02）：类型化技能条目键、Buff 技能目标与叶子标记已落地。该阶段快照 28、`.mgrp` v21：v28 追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`；此前 v27/replay20 的 S4e 布局中，active/boundSkill/target/spineElapsed/rootEffects、持有者 hitCritical、排队 AbilityRef 与 Ordinary/Capability 分类最初以 INERT 前置布局引入，现已承载 §5.10 的限定能力规则；S4e 实施当时未再改变该反射表示。26/19 保留为 S4c/S4d 布局历史：既有 `BuffListComponent` 中的 `summonDeathHook{holder, serial}` 与 `dummyRattleSerial` 两个反射槽已用于 S4c 的真实 Entity 一次绑定、当前回调归属、once-bye 与能力键 rattle；现行规则及边界见 §8.1，旧 X4 提案不作当前语义依据；v25/v18 保留为 F2a 惰性反射字段、DeathCompleted 队列与类型化表现载荷的历史。setup 封套保持版本 2（`PlayerSetup.clickRunMode`）；当时回放 v21 随 v28 的 Portal 句柄字段更新 world/hash 契约；此前 v20 随 v27 的 Ability 布局更新该契约，v19 保留为 S4c/S4d 先前契约，均不新增事件流，setup、输入、帧格式、protobuf、ConfigArchive 与归档不变，不是完成的 P3。S4c 与 S4d 实施 Oracle2/3 已 CLOSED APPROVE WITH LIMITS，S4e 初次实施 Oracle1/3 已 CLOSED APPROVE WITH LIMITS；不宣称自然准入可达、线上产物证明、源 RoleGroup/ECS 全遍历/挂起顺序等价、任意 release-mask 或原始 Lua 查询/出生时序等价，Command 通配与触发范围限制保留。完成当前 S4e 审查与交接后停在 S5a 前；P3、S5 死亡/HP/命中特效顺序及物理房间/视图仍未完成，无 Gate3、本轮提交/推送或 golden 重写。v24/v17 追加 `CopyRunState`、放置/掉落可选元数据与传送门类型化 limit/value，保留为历史；v23/v16 的 `HitImpact` 表现队列升级保留在 §8.1。protobuf 仅追加 `BattlePlayerSpec.click_run_mode=12`；当前 canonical pack/verify 的整个归档与 S4e 前逐字节一致，沿用 S4d 配置 schemaHash `4170948001678182558`（21466237 字节，SHA256 `b22ee96f9825a1b190c20061dbef5206a5a25a0d64006b8be4f2de9456e75842`），无新配置字段或载荷——该句自 2026-12-10 起为历史：live 包现含 P6 未提交表与新增反射字段 `BuffOp.inkSpineId`（作者字段 `buff_rule.inkSpineId`，行 55 BuffSuperBlind=3010；BuffSuperBlind 降级持久化 `BuffOp{Visual, InkScreen, inkSpineId}`，`inkSpineId<=0` 为降级错误，`inkSpineId>0` 须在 `res_spine` 有同 id 行），schemaHash `7073513250190217224`，22133946 字节，SHA256 `2a9926dc63a2dff14043b40f3264ecb69d51de301055e26c13fb24beb53dfa62`；该阶段使用快照 29 / 回放 23，但 BuffSuperBlind 场景因 `PresentationEvents` 参与哈希而改变 `finalWorldHash`（apply-only 发射：`visualCue` 仅在合上时携带 `CueEvent.id`，`PresentationSystem` 仅对 `ev.id>0` 发射 `InkScreen`，解除不产生事件）。布局沿用 `RoleDef.vertexPos`、`SkillDef.crazyVariantSkillId`、`BuffOp.summonRoleId` 三个既有打包字段；既有 `AddBaseRatio` 枚举成员与类型化谓词载荷在 S4d 只改内容。源表 `crazy_attack` 只提供降级输入，不进入序列化 schema。S4d 前的 S4c 历史归档为21466225 字节，SHA256 `88edf8d39ad99996d4cea4e4340133aee34a49f3b575b428ed2aa6c069d8af8c`；更早的 S4c 前归档 SHA256 `4303690c83c07515544d36b02c09eee898945acdff68ef900e34fe531a7513f4` 保留为历史。S4c 当时恰有三条配置的既有 `SummonLink.summonRoleId` 从0填为310348，相对该前基线仅九个归档字节变化，大小与 schema 不变；不据此归因 S4d 的载荷字节差异。P2 历史 schemaHash 为 `897940254764509627`。客户端与战斗服必须一起重编。旧快照或回放按实际版本校验拒绝读取（含此前27/20），不做兼容转换。P1 快照23/回放16已通过 headless Debug、74 份 golden 摘要逐字节比对、双端构建、`battle_tests`、规则检查与选定引擎套件验证。P2 已交付（root `d92a43c8d458275bcbb524b27b16188a812b8008` / Client `015b1a52f9a2139649a559e94f756a5aa221f043`），转换器 selftest/pack/verify 与规则通过，重建 CLI 74 份逐字节一致。父级 S4d 早期 Debug945/945 用例、397192/397192 断言保留为历史；最终执行为 Debug946/946 用例、397303/397303 断言及 Release battle1034 PASS/0 FAIL、rules 通过，转换器全部 selftest 与 pack/verify 通过记录保留；显式重建 CLI 为72/74，仅有既经源证据协调的 Mage min/max 失败，完整比较日志与已接受的 S4c 逐字节一致。S4d 未重新导出 actual，不宣称新的 actual 或 golden 一致。父级 S4e 整体 Debug967/967 用例、405905/405905 断言、零跳过，最终相关 focus9/391；shared7/4137、policy7/1151、effects8/1640、Apply/Event13/2771 均通过，Release battle1034 PASS/0 FAIL 且正常完成，rules 退出0/空输出；全部已报告转换器 selftest（含46项新增 Ability 检查）及 pack/verify 通过。显式重建 CLI 为72 PASS/2 已接受的 Mage min/max FAIL，整个比较日志与已接受的 S4d 逐字节一致；没有新的 S4e Mage actual 导出，不宣称74/74、actual 导出或 golden 一致。先前失败与 fixture 修正仅作历史。历史计数、P2 交付记录、Gate2 与离线 smoke 见[根 README](../../../README.md)。完整 P3 边界的引擎 Release、真实游戏观感与舒适度仍待验收，顿帧受控测量见 §3.4。迁移切片中的旧版本记录仅说明当时状态；当前输入契约见 §3.5、§8.5，施法与 AI 见 §6.1、§7，编码边界见 §5.6.1。HUD 翻页逻辑由 `HudPagingTest` 覆盖，翻页截图尚未视觉验收。
> 适用范围：`Source/mugen/sim`、`core/ecs`、`conf/battle` 运行时表、`AxmolFighter-Tools/config_converter` 降级流水线。
> 阅读顺序：§1 → §3（帧调度）→ §4（数据）→ 其余按需。§11 是需要用户拍板的问题清单。
> 约定：本文位于 `Source/**` 下，按仓库规则不写参照产品名，统一称“参照工程”；参照语义见仓库根 `Reference/` 下的“结构 / 战斗逻辑 / 战斗配置 / AI 与行为树”四篇文档。代码注释不得引用本文路径。

---

## 0. 术语

| 术语 | 含义 |
|---|---|
| 旧实现 / legacy | 现在的 `sim/`。迁移开始时机械改名为 `sim_legacy/`（命名空间 `mugen::sim_legacy`）并冻结，只接受影响 golden 输出的修复 |
| 新 sim | 本文设计的 `sim/`（命名空间 `mugen::sim`），从零编写，不链接旧实现 |
| 参照工程 | Reference/ 文档描述的原 Lua 工程，战斗语义的最终来源 |
| 阶段（Phase） | 帧内的有序区段。阶段之间、阶段内的系统之间都有固定顺序 |
| 系统（System） | 一个自由函数 `void runXxx(World&)`，本身不持有状态，只读写组件/单例/事件队列 |
| 规则库（rules） | 无状态函数库（伤害公式、Buff 准入、扣血、施法开始/结束……），只写本域组件并可向队列追加事件，可被多个系统调用 |
| 请求 / 事实 | 两类事件。请求（`XxxRequest`）可能被拒绝，由唯一的所有者系统排空；事实（`XxxEvent`）描述已经发生的事，可被多个系统只读 |
| 同步点 | 把生成请求实体化（command buffer 回放）的固定位置，见 §3.2 中的 `SpawnFlushSystem` |
| 出生阶段 | 实体被实体化时所在的同步点，决定它本帧是否参与推进（规则 R3） |
| 效果摘要 | 旧实现导出的 golden 文本，用于松等价比对，格式见附录 A |

---

## 1. 目标、非目标与决策

### 1.1 目标

| 编号 | 目标 | 衡量方式 |
|---|---|---|
| G1 | 真 ECS：数据（组件、单例）与逻辑（系统函数）分离；一个文件（`sim/Schedule.cpp`）给出整帧调度 | 读 `Schedule.cpp` 即可知道一帧里谁在何时读写什么 |
| G2 | 系统之间只经组件与确定性事件队列通信；共享逻辑放在无状态规则库 | 系统 `.cpp` 之间无 include；规则库依赖方向单向（§2.4） |
| G3 | 可扩展：新 Buff = 配置里组合 op；新技能 = 时间轴数据；新怪物行为 = 调整怪物树分支 | 143 条在用规则全部由约 25 种 op 表达（§5.8） |
| G4 | 保持既有确定性约束：无浮点、序列化或决定遍历顺序的状态里无 unordered 容器、无 `std::function`、唯一 RNG、多实例 | `check_rules.ps1` 覆盖 `sim/`；快照往返与哈希测试 |
| G5 | 与旧实现松等价（D0-3） | 附录 A 的效果摘要比对全部通过 |
| G6 | 学习友好：每个 ECS 概念（阶段、查询、事件、命令缓冲、标签组件、单例）在代码里有一个清楚的落点 | 本文 §3、§4 与代码一一对应 |

### 1.2 非目标

- 不做教条式纯 ECS：角色状态机保留为“组件数据 + 转移系统”，状态体可以用 `switch`。
- 不做多线程/并行调度，不做 archetype 存储；沿用现有 sparse-set `ComponentPool`。
- 不追求与旧实现比特级一致（不比哈希），不比较 AI 决策。
- 不移植参照工程中未加载的系统；第 6 阶段已实现 `skill_leaf.castMode=HoldRelease`，尽管当前源数据没有此类条目，使用测试构造配置覆盖。
- 特效动作由时间轴驱动。S8 已删除 `core/bt`。怪物决策使用 `sim/ai` 内的专用行为树（§7）。
- S0–S8 重写时保留输入格式；第 6 阶段替换玩家输入，第 7 阶段加入有序迟到步骤，第 8 阶段清理技能条目与 Buff 目标；暂停预输入改为单槽、WorldSetup 移除 mapKey/stageId 后的历史回放为 v13。当前快照/回放版本及后续状态字段沿革见 §8.1；protobuf 消息结构不变（P-8、§8.5）。

### 1.3 已定决策（用户确认，视为约束）

| 编号 | 决策 |
|---|---|
| D0-1 | 同仓重写。旧 `sim/` 机械改名为 `sim_legacy/` 并冻结（只接受影响 golden 输出的修复）；新代码直接使用最终名 `sim/`。`core/`、`conf/`、`avatar/` 复用；`core/ecs` 允许小幅增补（系统调度、事件队列） |
| D0-2 | 新 sim 不链接旧实现。等价性经文件形式的 golden“效果摘要”检查，导出工具由独立通道构建 |
| D0-3 | 松等价：帧数据（命中帧、取消窗口、无敌帧、顿帧）±1 帧；RNG 受控（暴击强制 0%/100%）时伤害数值相等；Buff 施加/到期 ±1 帧；位移终点在小容差内；AI 决策不比较，只要求运行合理。同帧内部顺序可自由选择，但必须成为显式文档规则（§3.3） |
| D0-4 | 运行时使用新配置格式；参照形状的 Lua 表由 `config_converter` 映射。共存期间转换器同时输出新旧两套 |
| D0-5 | 首批内容：PVP 英雄 + 一个 PVE 关卡。旧实现未移植的 Buff 规则与“攻击变身”只在新 sim 实现，规格取自参照工程 |
| D0-6 | 顺序：无头 sim + 测试先行；垂直切片 1 之后接渲染；网络/回滚最后；战斗服最后切换；然后一次提交删除 `sim_legacy`（打 tag `legacy-sim`） |
| D0-7 | 目标是清晰结构、可读、可扩展，是学习 ECS 的项目。不教条：角色状态机保留为组件数据 + 转移系统 |

### 1.4 本文提出、需要评审的设计决策

| 编号 | 决策 | 理由 | 详见 |
|---|---|---|---|
| P-1 | **同步规则链例外**：命中微管线、施法开始/结束、动作片段进入/退出、Buff 计时这些点上，直接调用规则库（Buff 触发、Buff 准入、扣血、强制打断），立即生效；其余跨阶段通信一律走队列 | 旧实现的伤害与扣费依赖“前置触发 → 立即生效 → 本次计算”的顺序（例如 BeforeHit 时加的子 Buff 影响本次伤害；PrepareSkill 打开的 TP 消耗窗口影响本次扣费；同帧多段命中逐段叠层）。全部改成队列批处理会改变伤害数值，违反 D0-3 | §4.6、§6.6 |
| P-2 | **出生阶段门控**：实体记录出生帧与出生同步点；只有“角色时间轴”生成的实体在出生帧继续参与推进，其余下一帧起行动 | 精确复刻旧实现“组内创建”的帧语义。否则 `next_effect` 链（4893 个特效配置了后继）每代累积 1 帧偏差，超出 ±1 容差 | §3.3 R3 |
| P-3 | 角色状态改为单值枚举 `RoleStateId` + 唯一转移系统；旧的状态位掩码作为派生值提供给条件与 SkillAi | 位掩码混合（Run 与 Idle 同时置位、Idle 与 Hit 同时置位）难读且转移分散；条件仍需要位语义 | §6.4 |
| P-4 | Buff 生命周期状态机（execute_type / times / interval / reset_type / 叠层）原样移植；“规则类”改为数据化 op；数值修正改为“按来源登记的修正栈”，失活时按来源整体撤销 | 生命周期已被旧实现与测试验证；op 化消除 162 个类；登记式修正消除“加了又减错”的撤销缺陷 | §5 |
| P-5 | 特效不再使用行为树，特效动作与技能动作共用一套时间轴（`TimelineSystem`） | 特效树本质是“动作片段 × n → 销毁”的顺序执行，正好是时间轴 | §6.2、§6.8 |
| P-6 | 特殊能力（`special_ability`，854 行）并入同一套“触发点 + 条件 + op”解释器 | 它与 Buff 的触发模型相同（事件、条件、概率、CD、生成特效/挂 Buff） | §5.10 |
| P-7 | 表现层（`render/`、`ui/`）只依赖 `sim/view/*`、`sim/present/PresentationEvent.h`、`sim/World.h` 外观与网络/回滚外观，不 include 组件头 | 组件布局可自由演进；UI 现在直接 include `sim/skill/Skill.h`、`sim/buff/BuffPool.h` | §8.4 |
| P-8 | S0–S8 时保留玩家输入；第 6 阶段改为状态/边沿，第 7 阶段在 `PlayerInput` 增加有序 `lateSteps`；`PlayerSetup` 创角职业仍由 `roleId` 推出 | protobuf 继续用 bytes；当前快照 30 / `.mgrp` v25，脚本使用 dir/press/release/tap | §3.5、§8.5 |
| P-9 | 配置：仍是单一 `config.bin`、单一登记表；新运行时表放 `conf/battle/`；删除旧实现时，参照形状的战斗表结构迁入转换器作为“源表结构”，不再进入运行时 | 少一个加载器与文件；终态运行时只含新格式 | §9 |

---

## 2. 目录布局与命名约定

### 2.1 源码树

```text
Source/mugen/
├── core/                      复用。core/ecs 增补 EventQueue.h、Schedule.h（§4.1）
│   └── serialize/             ByteBuffer 独占存储；Endian.h 六个大端原语；Hash 独立使用小端输入
├── conf/                      复用。新增 conf/battle/*.h（新运行时表，§9）
│   └── map/LayerDocument      地图字节解析、对象根校验和文档寿命；字段解释与 IO 留在各加载入口
│   └── keys/AttributeCurveKey 属性曲线 profile/level 显式联合键；不改变配置行与归档格式
│   └── validation/ConfigSemantics 归档保留的配置语义校验；成功后才发布归档和派生索引
├── avatar/                    复用（MotionPlayer、.motion/.box、avatar.bin）
│   └── data/SpineAssetQuery   resSpine 到动作路径的共享查询；缩放与查询时机留在装配入口
│   └── data/AvatarAssetArchive 三张有序资源表的构建/归档数据；AvatarAssetCache 私有持有并负责加载、绑定和只读查询
├── render/                    渲染接入切片后只依赖 sim/view 与 PresentationEvent（P-7）
│   └── battle/WorldPresenter  两个公开入口共用私有批次管线；分别保留世界序号和显式交付策略
│   └── debug/DamageBoxDebug  碰撞盒调试绘制；几何与反射留在 core/math/DamageBox
├── sim_legacy/                旧实现，冻结，命名空间 mugen::sim_legacy
└── sim/                       新实现，命名空间 mugen::sim
    ├── World.h / World.cpp    世界外观：init / tick / serialize / deserialize / clone / hash
    ├── Schedule.h / .cpp      ★唯一帧调度表 kSchedule（阶段、系统名、函数指针），§3.2 的代码形态
    ├── Components.h           ★唯一组件登记 MG_COMPONENT_LIST（上限 64，计划约 37 个，§4.2）
    ├── Singletons.h           ★唯一单例登记 MG_SINGLETON_LIST（含全部事件队列，§4.3）
    ├── Events.h               ★全部事件结构体（请求、事实，§4.4）
    ├── WorldSetup.{h,cpp}     初始 roomId/所选 copyId 与统一引用校验；PlayerSetup 职业由 roleId 推出
    ├── base/                  帧/毫秒换算、SpawnStage、强类型配置 id、eachActive 查询小工具
    ├── input/                 FrameInput/PlayerInput、InputTypes、ControlQuadrant；InputHistory（历史环与按下沿写入）；InputSampler（客户端采样状态/边沿，不进 World）
    ├── intent/                PlayerControlComponent、PlayerInputStateComponent、IntentComponent；PlayerIntentSystem
    ├── ai/                    AiBrain、BehaviorTree、AiFacts；AiSystem
    ├── skill/                 SkillEntryKey、SkillBookComponent、SkillCastComponent、ActionTimelineComponent；SkillRequest / Cooldown / Timeline 系统；
    │                          LoadoutBook（装配枚举/技能簿构建）；skill::rules（beginCast / endCast / forceInterrupt / 消耗 / 取消判定）
    │   └── timeline/          ClipPlaybackQuery（角色/特效片段的配置副本与播放计算）；时间轴执行仍在 TimelineRules
    ├── role/                  RoleStateComponent、HitStateComponent；RoleFsm / HitReaction / Locomotion 系统；HitStateRules 推进倒地闩与计时，FSM 持有转换
    ├── motion/                TransformComponent、DisplacementComponent、FollowComponent；DisplacementSystem / FollowSystem；MapRegion 完整加载成功后替换区域，合法空地图与加载失败分开
    ├── anim/                  MotionStateComponent、HitboxesComponent；Animation / Hitbox 系统
    ├── combat/                ContactMemoryComponent、HitTrackerComponent、HealthComponent、PauseComponent；Collision / Combat 系统；
    │                          ContactRules（接触路由）；formula/（伤害、闪避、标准伤害纯函数）；health::rules（扣血、护盾、锁血、死亡判定）
    ├── stats/                 StatsComponent（基础值 + 修正栈）、StatusFlagsComponent；StatId 表；stats::rules
    ├── buff/                  BuffListComponent、AbilityListComponent；BuffTickSystem；buff::rules（准入、触发分派、op 解释器）；
    │                          BuffEval 通过只读 Query 求值 ValueExpr/Predicate；可变 Exec 执行；AbilityRules 持有根登记/出生继续边界
    ├── life/                  SummonComponent、TransformLinkComponent、LifetimeComponent、InactiveComponent/DespawningComponent 标签；
    │                          DeathSystem / TransformSystem / DespawnSystem、SpawnFlushSystem；EntityFactory 分派/队首排空，EffectAssembly 装配特效
    ├── room/                  RoomState、CopyRunState、障碍/物品/传送门组件；RoomSpawnRules 原型装配；GoodsRules 收集准入；RoomDirector / Obstacle / Interact 系统；PVP 规则；CampHealthSummary 共享纯查询
    ├── present/               PresentationEvent（载荷沿用旧版并少量新增）；PresentationSystem
    ├── view/                  只读查询：WorldView（可视实体）、HudView（HUD 数据）、WorldFacts（tick 内输入事实）
    ├── net/                   LockstepAuthority、NetCodec、NetBattleSync；LocalInputSchedule 持有本地排程历史与前沿；InputTiming 持有时钟/延迟/反馈状态
    ├── rollback/              RollbackSession 持有预测/统计/探针及回滚协调；SnapshotHistory 持有快照环与保留下界；PresentationDelivery 持有去重键环和待交付事件
    ├── replay/                .mgrp v17（含 lateSteps）；场景脚本读取在 TestsHeadless/sim_cli
    └── debug/                 EffectSummaryWriter（附录 A）、TraceRecorder（不入快照）
```

每个领域目录内的组件写在 `XxxComponents.h`，由根 `Components.h` 统一 include 后登记。

### 2.2 构建目标与共存

| 目标 | 内容 | 使用者 |
|---|---|---|
| `mugen_core` / `conf` / `avatar` | 不变 | 全部 |
| `mugen_sim_legacy` | `sim_legacy/**` | 客户端（直到渲染接入切片）、战斗服（直到切片 7）、旧测试、摘要导出工具 |
| `mugen_sim` | `sim/**` | `mugen_sim_tests`、`mugen_sim_cli`；切片 5 起客户端；切片 7 起战斗服 |
| `mugen_legacy_cli export-summary` | 效果摘要导出（独立通道） | CI、开发者本地 |
| `mugen_sim_cli compare-summary` | 用新 sim 跑同一场景并与 golden 比对 | CI |

- 任何二进制都不同时链接两套 sim。客户端在切片 5 用编译开关 `MG_NEW_SIM` 选择（默认 `OFF`，S7 前联网模式继续跑旧实现）；战斗服在切片 7 直接切换。
- 机械改名同时改命名空间（`mugen::sim` → `mugen::sim_legacy`）、include 路径、CMake 目标与所有使用方（`ui/`、`render/`、战斗服、测试、工具），之后旧实现不再改。
- `check_rules.ps1` 的默认路径加上 `sim_legacy`；新 `sim` 沿用同一套禁令。

### 2.3 命名约定

| 对象 | 约定 | 例 |
|---|---|---|
| 组件 | 名词 + Component；可拷贝的反射结构体；可有只读辅助成员函数；无虚函数、无拥有指针 | `TransformComponent`、`HealthComponent`、`BuffListComponent` |
| 标签组件 | 空结构体，`MG_REFLECT(T)` 支持零字段 | `InactiveComponent`、`DespawningComponent` |
| 系统 | 动词/名词 + System；文件 `XxxSystem.cpp`，入口 `void runXxx(World&)`；文件头注释四行“读 / 写 / 消费 / 产生”，与 §3.2 表一致 | `CombatSystem`、`runCombat` |
| 规则库 | `namespace mugen::sim::<领域>::rules`，函数名动词开头 | `buff::rules::admit` |
| 请求事件 | `XxxRequest` | `SpawnRequest` |
| 事实事件 | `XxxEvent`，字段是已发生的值 | `HitEvent` |
| 运行时配置 | `conf::battle::XxxDef` | `BuffDef`、`ClipDef` |
| 枚举 | `enum class`；与配置数值对应时在注释写出对应关系 | `TriggerPoint::BeforeHit = 3` |
| 成员 | `class` 非公开数据成员用 `m_` 前缀；`struct`（ECS 组件、单例、事件、视图、配置表、输入帧等纯数据聚合，最多附带轻量值方法）字段统一用无前缀裸名 `camelCase` | `HealthComponent::hp`；`World::m_ecs` |

### 2.4 依赖规则

- `sim/` 不 include `sim_legacy/`。`core/` 不依赖 `sim/`。
- 系统之间不 include 彼此；系统只依赖组件头、`Events.h`、规则库头。
- 规则库依赖单向：`combat::rules` → `buff::rules` → `stats::rules` / `health::rules`；`skill::rules` → `buff::rules`。`buff::rules` 不依赖 combat/skill（所需上下文由 `TriggerContext` 传值）。
- `render/`、`ui/` 只 include：`sim/World.h`、`sim/WorldSetup.h`、`sim/view/*`、`sim/present/PresentationEvent.h`、`sim/input/*`、`sim/net/*`、`sim/rollback/*`、`sim/replay/*`。

---

## 3. 帧调度

### 3.1 阶段总览

```text
P0 FrameBegin → P1 Input → P2 Tick → P3 Intent → P4 Action → P5 Movement → P6 Animation
   → P7 Collision → P8 Combat → P9 Lifecycle → P10 Room → P11 Present → P12 FrameEnd
```

与最初草图（输入 → 意图 → 技能时间轴 → 状态机 → 移动 → 动画/采样 → 碰撞 → 命中 → 伤害/Buff → 死亡/生命周期 → 表现）的两处调整：

1. 增加 **P2 Tick**（CD、Buff 计时、资源回复、顿帧倒计时），放在意图之前。旧实现每个角色的更新都先跑这些计时再消费输入，Buff 到期、眩晕解除与按键在同一帧内的先后关系由此保持。
2. **状态机在时间轴之前**。时间轴是 Attack 状态的“状态体”：先由 FSM 决定本帧是否仍在 Attack（上一帧被打、已死亡则不再推进施法），再推进时间轴，避免被取消的施法多跑一帧。时间轴只设置“完成/切招”标志，由 FSM 在下一帧转移（与旧实现一致）。

“伤害”与“Buff 施加”不是两个独立阶段，而是 P8 中逐个接触执行的命中微管线（§6.6，P-1）。

### 3.2 调度表

本表就是 `sim/Schedule.cpp` 中 `kSchedule` 的内容。`SpawnFlushSystem` 是同步点，执行同一个 `runSpawnFlush`，并给新实体标记当前出生阶段（R3）。

| # | 阶段 | 系统 | 读 | 写 | 消费 | 产生 |
|---|---|---|---|---|---|---|
| 0.1 | P0 FrameBegin | ClockSystem | `FrameInput` 系统命令（暂停、慢放）、`SlowMotion` | `WorldClock`、`SlowMotion`、`RoomState.paused`；清空 `PresentationEvents` | — | — |
| 0.2 | P0 | ScheduledActionSystem | `ScheduledActions`、`WorldClock` | `PauseComponent`（延迟顿帧）、`RoomState`（波次到时） | — | — |
| 1.1 | P1 Input | InputSystem | `FrameInput`、`PlayerSlots`、`TransformComponent.towardX`、`input_rule` | `PlayerInputStateComponent`（方向/held/连发相位/历史）、`PlayerControlComponent.requests`；木偶的 `TransformComponent`/`MotionStateComponent`/`RoleStateComponent` | — | `RoomRequest` |
| 2.1 | P2 Tick | CooldownSystem | `SkillBookComponent`、`StatsComponent`(CD 缩放) | `SkillBookComponent`（CD、次数、SkillAi 计时） | — | `CastEvent`(ColdEnd)；同步触发 SkillColdEnd |
| 2.1b | P2 | ArtifactSystem | `ArtifactSlotsComponent`、`PlayerControlComponent.requests`、`RoleStateComponent`、`StatusFlagsComponent`、`WorldClock` | `ArtifactSlotsComponent`（冷却/延迟递减与施放）；排空请求中的 `Artifact1`/`Artifact2` | `PlayerControlComponent.requests` 的神器按键（唯一排空者） | 同步触发 BeforeArtifactSkill / AfterArtifactSkill |
| 2.2 | P2 | BuffTickSystem | `BuffListComponent`、`AbilityListComponent`、`BuffDef` | 两个列表的计时；经 op 写 `StatsComponent`/`HealthComponent`/`StatusFlagsComponent`/`SkillBookComponent` | — | `BuffEvent`、`HpEvent`、`DeathRequest`、`SpawnRequest`、`CueEvent` |
| 2.3 | P2 | VitalsTickSystem | `HealthComponent`、`StatsComponent`、`SkillCastComponent`(狂暴)、`IdentityComponent`(→`RoleDef`)、`SummonComponent`、`HitStateComponent`、`ComboMeterComponent` | MP 回复、狂暴 EP 消耗（每毫秒 `RoleDef::crazyEpDecayPerMs` × `CpCostScale`，归零即退出狂暴）、狂暴计时、受击保护计时、连击超时与衰减、召唤正寿命递减（零到期写入负哨兵并走 `health::rules::expireSummon`）、`MoveClock`、生命/能量采样 | — | `DeathRequest`(召唤到期)、同步触发 AfterCrazy |
| 2.4 | P2 | PauseTickSystem | `PauseComponent` | `PauseComponent`（顿帧/定身递减并计算 `paused`） | — | — |
| 3.1 | P3 Intent | AiSystem | `AiBrain`、`TransformComponent`、`HealthComponent`、`RoleStateComponent`、`SkillBookComponent`、`TauntTableComponent`、`HitStateComponent`(受击记录) | `IntentComponent`、`AiBrain`、`SkillBookComponent`（AI 尝试）；准备 Buff 的同步副作用；RNG | — | — |
| 3.2 | P3 | PlayerIntentSystem | `PlayerControlComponent`、`PlayerInputStateComponent.direction`、`StatusFlagsComponent`(canControl)、`PauseComponent`、`RoleStateComponent` | `IntentComponent`；逐帧排空 `PlayerControlComponent.requests`，暂停时覆盖单槽 `pending` 及松开/方向状态；非 Attack 时按方向电平生成移动，Attack 中保留象限供 FreeMove，无法控制时仍转交松开边沿 | — | — |
| 4.1 | P4 Action | SkillRequestSystem | `IntentComponent`、`SkillBookComponent`、`SkillCastComponent`、`StatsComponent`、`HealthComponent`、`StatusFlagsComponent`、`RoleStateComponent` | `SkillCastComponent`（当前施法/缓存下一招/nextRun）、`SkillBookComponent` | — | `CastEvent`(Prepared)；同步触发 BeforePrepareSkill |
| 4.2 | P4 | RoleFsmSystem | `RoleStateComponent`、`SkillCastComponent`、`IntentComponent.move`、`HitStateComponent`、`HealthComponent`、`DisplacementComponent` 事件位、`MotionStateComponent` 完成位 | `RoleStateComponent`；进入/退出动作写 `MotionStateComponent`、`DisplacementComponent`、`SkillCastComponent`、`ActionTimelineComponent`（经 `skill::rules::beginCast/endCast`） | — | `StateEvent`、`CastEvent`(Began/Ended)；同步触发施法、连招、行为状态、ColdStart、UseTp/UseEp |
| 4.3a | P4 | TimelineSystem（角色遍，仅 `RoleStateComponent==Attack` 时推进） | `ActionTimelineComponent`、`SkillCastComponent`、`MotionStateComponent` 完成位、`StatsComponent`(动作速率) | `ActionTimelineComponent`、`SkillCastComponent`（取消窗口、切招）、`TransformComponent`（瞬移/转向）、`DisplacementComponent`（片段位移） | — | `SpawnRequest`、`TransformRequest`、`CueEvent`、`ActionEvent`；同步：片段 Buff、BeforeRoleSkillAction/After |
| 4.3s | P4 | SpawnFlushSystem | `SpawnRequest` | 新实体（出生阶段 RoleTimeline：本帧参与 4.3b、P5、P6） | `SpawnRequest` | `SpawnEvent` |
| 4.3b | P4 | TimelineSystem（特效遍） | 同上（特效实体）；`DisplacementComponent` 事件位、`IntentComponent`(片段控制) | 同上；特效片段放完时经 `life::rules::despawn` 打 `DespawningComponent`；autoRelease 2/3 命中数达标在特效遍末尾回收 | — | `SpawnRequest`（子特效、召唤）、`DespawnRequest`、`CueEvent` |
| 4.3t | P4 | SpawnFlushSystem | | 新实体（出生阶段 EffectTimeline：下一帧起行动） | `SpawnRequest` | `SpawnEvent` |
| 4.4 | P4 | HitReactionSystem | `RoleStateComponent`（受击族、死亡）、`HitStateComponent`、`DisplacementComponent` 事件位 | `HitStateComponent`（硬直/倒地计时）、`DisplacementComponent`（落地反弹策略）、挣脱请求 | — | — |
| 4.5 | P4 | LocomotionSystem | `RoleStateComponent`（移动/待机/被推/木偶）、`IntentComponent.move`、`StatsComponent`(移速)、`StatusFlagsComponent`(canMove) | `DisplacementComponent`（控制速度）、`TransformComponent`（朝向） | — | — |
| 5.1 | P5 Movement | DisplacementSystem | `DisplacementComponent`、`TransformComponent`、`StatsComponent`、`StatusFlagsComponent`、`MapRegion` | `TransformComponent`、`DisplacementComponent`（积分、事件位、内建策略反应） | — | — |
| 5.2 | P5 | FollowSystem | `FollowComponent`、主人/目标的 `TransformComponent` | `TransformComponent` | — | — |
| 6.1 | P6 Animation | AnimationSystem | `MotionStateComponent`、`StatsComponent`(动作速率)、`PauseComponent` | `MotionStateComponent`（时间、循环、完成位） | — | — |
| 6.2 | P6 | HitboxSystem | `MotionStateComponent`、`TransformComponent`、avatar 资源（只读进程缓存） | `HitboxesComponent` | — | — |
| 7.1 | P7 Collision | CollisionSystem | `HitboxesComponent`、`TransformComponent`、`IdentityComponent`(阵营)、`ContactMemoryComponent` | `ContactMemoryComponent` | — | `ContactEvent` |
| 8.1 | P8 Combat | CombatSystem（命中微管线，§6.6） | `ContactEvent`、`EffectInfoComponent`、`HitTrackerComponent`、`HitDef`、`StatsComponent`、`BuffListComponent`、`StatusFlagsComponent`、`RoleStateComponent`、`SkillCastComponent` | `HitTrackerComponent`、`HealthComponent`、`BuffListComponent`(同步准入)、`PauseComponent`、`HitStateComponent`(受击请求与记录)、`SkillCastComponent`(强制打断)、`ComboMeterComponent` | `ContactEvent`(特效→角色/水晶) | `HitEvent`、`HpEvent`、`DeathRequest`、`SpawnRequest`(受击特效)、`DespawnRequest`、`CueEvent`；RNG |
| 8.2 | P8 | ObstacleSystem | `ContactEvent`(特效→障碍、角色↔障碍) | `ObstacleState`、`TransformComponent`(推回) | `ContactEvent` | `DespawnRequest`、`SpawnRequest`(掉落) |
| 8.3 | P8 | InteractSystem | `ContactEvent`(物品、传送门) | `GoodsState`、`PortalState`、`BuffListComponent`(拾取) | `ContactEvent` | `RoomRequest`(传送) |
| 8.s | P8 | SpawnFlushSystem | | 新实体（出生阶段 Combat） | `SpawnRequest` | `SpawnEvent` |
| 9.1 | P9 Lifecycle | DeathSystem | `DeathRequest`、`HealthComponent`、`IdentityComponent`、`TransformLinkComponent`、`SummonComponent` | `RoleStateComponent`(死亡请求位)、`ComboMeterComponent`(击杀) | `DeathRequest` | `DeathEvent`、`SpawnRequest`(ko/死亡特效、掉落) |
| 9.2 | P9 | TransformSystem | `TransformRequest`、`IdentityComponent`、`TransformComponent`、`HealthComponent`、`PlayerSlots` | 新形态实体、旧形态加 `InactiveComponent`、`TransformLinkComponent`（互链） | `TransformRequest` | `SpawnEvent`、`CueEvent`(TransformSwap) |
| 9.3 | P9 | DespawnSystem | `DespawningComponent`、`LifetimeComponent`、`EffectInfoComponent`、`TransformLinkComponent`、`DespawnRequest` | 主人消失时的随主特效、Buff 清理、`ScheduledActions` 取消、变身组任一形态回收时其余一并回收 | `DespawnRequest` | `SpawnRequest`(后继特效；`next` 且非撞墙 EndClip)、`DespawnEvent` |
| 9.s | P9 | SpawnFlushSystem | | 新实体（出生阶段 Lifecycle） | `SpawnRequest` | `SpawnEvent` |
| 10.1 | P10 Room | RoomDirectorSystem（含 PVP 规则） | `DeathEvent`、`RoomRequest`、`RoomState`、`CopyRunState`、`IdentityComponent`、`HealthComponent` | `RoomState`；经 `room::rules` 写 `CopyRunState`；`SlowMotion`(KO 慢放)、复活 | `RoomRequest` | `RoomEvent`、`SpawnRequest`(波次) |
| 10.s | P10 | SpawnFlushSystem | | 新实体（出生阶段 Room） | `SpawnRequest` | `SpawnEvent` |
| 11.1 | P11 Present | PresentationSystem | 全部事实队列 | `PresentationEvents` | 事实（只读） | `PresentationEvent` |
| 11.2 | P11 | DebugSinkSystem（可选，挂外部输出，不入快照） | 全部事实队列 | 外部 `TraceSink` / 效果摘要 | — | — |
| 12.1 | P12 FrameEnd | RoomTransferSystem | `RoomState` 换房请求、`PortalStateComponent`、`CopyRunState` | 整个世界（保留玩家与跨房角色）；校验后 `enter`，再一次性扣钥匙 | — | — |
| 12.2 | P12 | FlushSystem | — | `flushDestroyed()`；清空全部请求/事实队列（Debug 断言请求队列已排空） | — | — |

“同步触发”指在该系统内直接调用 `buff::rules::fire(...)`（P-1）。

S4 状态：表中 AiSystem（3.1）、ObstacleSystem（8.2）、InteractSystem（8.3）、RoomDirectorSystem（10.1）、RoomTransferSystem（12.1）已按本表在 S4 落地（以代码为准）；其余系统在 S0–S3 落地。P2 Tick 的 Cooldown/BuffTick/VitalsTick/PauseTick、P4 的 SkillRequest/RoleFsm/Timeline/HitReaction/Locomotion、P8 的 Combat/Obstacle/Interact、P9 的 Death/Transform/Despawn 全部已实现。

### 3.3 同帧规则

| 编号 | 规则 | 来源 / 理由 |
|---|---|---|
| R1 | 阶段与系统顺序是全序。系统内按实体创建顺序遍历。`TimelineSystem` 分角色遍与特效遍，复刻旧实现“角色组先于特效组” | 旧实现 `World::tick` 组顺序 |
| R2 | 实体只在同步点创建，组件增删只在遍历之外进行（先收集再应用）。生成请求在业务发生处产生（时间轴结束处、命中处），同步点按入队顺序实体化，所以“创建顺序 = 入队顺序” | 避免遍历中组件池扩容使引用失效；创建顺序决定后续所有遍历顺序 |
| R3 | **出生门控**：`IdentityComponent.born = {frame, stage}`。出生帧内，`stage > RoleTimeline` 的实体不参与任何逐实体推进（时间轴、位移、跟随、动画、受击框）；所有出生帧内的实体都不参与本帧碰撞。效果：角色时间轴生成的特效本帧即跑特效遍、位移、动画；特效生成的子特效、受击特效、掉落、召唤物、波次怪下一帧起行动 | 复刻旧实现（组内创建、注册帧不碰撞），P-2 |
| R4 | **销毁即时可见**：请求销毁时立即加 `DespawningComponent` 标签；本帧之后的所有系统（碰撞、命中、触发分派、AI 选目标、跟随）都跳过它；物理回收在 12.2。遍历中打 `DespawningComponent` 标签是 R2 唯一允许的例外；同步规则链里不得增删其他组件（需要的组件由 EntityFactory 在生成时挂好） | 旧实现 `destroyRequested` 语义 |
| R5 | **命中顺序与互殴**：接触按（攻击实体创建序，目标创建序）排序，逐个走完整微管线。先处理的命中若打断对方施法，对方本技能 `autoRelease=0` 的特效立即 `DespawningComponent`，本帧不再命中（先手胜）；其余情况双方都命中（相杀），各自顿帧。攻击者本帧死亡不取消其在途特效 | 旧实现碰撞遍历顺序与 `clearSkillEffectsByInterrupt` |
| R6 | **伤害与死亡判定**：扣血即时生效；hp≤0 时同步触发 BeforeDeath（免死、锁血可改变结果）；仍≤0 则立即 `HealthComponent.dead = true`，本帧后续指向它的接触在门控处被拒；死亡状态由 DeathSystem 提请、下一帧 FSM 执行（受击族在自然出口转入，§6.5） | 参照工程 `modifyHp` 与“目标已死则返回” |
| R7 | **Buff 同帧增删**：准入同步生效；一次触发分派开始时固定实例序号列表，分派中新增的实例不接收本次触发；同帧先加后删 → Enter 与 Exit 都执行，两条 `BuffEvent` 都发；先删后加同 id → 新实例而非叠层；持续时间到期在 P2，先于本帧命中（到期的 Buff 不影响本帧伤害） | 旧实现 `dispatchEvent` 与更新顺序 |
| R8 | 顿帧/定身期间哪些计时继续，见 §3.4 | 参照工程冻结短路位置 |
| R9 | **暂停期间仅保留最新施法预输入**：`PlayerControlComponent.pending` 是单槽，新请求覆盖旧请求；同键 Held 保留 Pressed 的原历史序号。恢复只消费一次；松开键掩码与方向变化标记有固定上限 | 输入状态、历史与连发在 P1 更新；帧内请求逐帧排空，活动帧仍保留 lateSteps 顺序；全部待处理状态进入快照/hash |
| R10 | **动画完成延迟一帧**：AnimationSystem 写完成位，时间轴与 FSM 下一帧读取 | 旧实现同序 |
| R11 | **位移事件延迟一帧**：P5 写事件位（brake/air/floor/lie/wall），状态体与 FSM 下一帧读；位移策略的内建反应（反弹、停止、贴墙、穿越、结束片段标志）在 P5 当帧执行 | 用数据策略替代旧实现的同步回调 |
| R12 | 跟随在全部位移之后（FollowSystem 读主人最终位置） | 旧实现特效组在角色组之后 |
| R13 | **顿帧写入**：攻击者与特效的顿帧“覆盖写”（后处理的命中覆盖先处理的）；受击者顿帧经 `ScheduledActions` 延迟 `freeze_time_delay` 后写入，新命中取消旧的待生效顿帧；顿帧从下一帧 P2 开始递减 | 旧实现 `_hitReaction` |
| R14 | 状态请求优先级：Death > Revive > 受击（含追击）> 挣脱 > Attack > Jostled > 移动 > Idle | 参照工程 ROLE 树分支顺序 |
| R15 | **RNG**：唯一的 `RngState`，只经 `rng::draw(world, DrawKind)` 访问。每次命中抽样顺序固定为：属性闪避 → （触发 op 中的概率抽样）→ 暴击 → 浮动。Buff 准入概率在准入时抽样；AI 在 P3 抽样。golden 运行用 `DrawPolicy` 固定各类抽样（附录 A） | 参照工程“闪避 → 暴击 → 浮动” |
| R16 | **触发重入**：同步触发链最大深度 8；同一（实例，触发点）在一条链内只执行一次；超深度记 `MG_LOG_E` 并截断 | 防止 AddBuff ↔ 触发循环 |
| R17 | **表现事件序号**：PresentationSystem 按事实入队顺序翻译，赋帧内 `ordinal`（每帧从 0）；回滚去重沿用（帧，实体，ordinal，载荷） | 旧实现去重规则 |
| R18 | **特效顿帧统一**：特效与角色同规则（P2 递减、当帧判定）。偏差：旧实现特效晚一帧进入冻结，在 ±1 帧容差内 | 简化 |

### 3.4 顿帧 / 定身期间的计时

“暂停”指 `PauseComponent.paused`（顿帧 `freeze` 或定身 `static` 任一大于 0）。

| 计时或行为 | 暂停期间 | 说明 |
|---|---|---|
| 技能 CD、次数恢复、SkillAi load/check | 继续 | 参照工程在冻结检查之前更新 |
| Buff interval / times / 持续、Buff 添加 CD、特殊能力 CD 与周期 | 继续 | 同上 |
| MP 回复、狂暴 EP 消耗、怒气冻结、狂暴计时、受击保护计时、连击超时 | 继续 | 同上 |
| 召唤物寿命 | 继续 | 同上 |
| 顿帧、定身倒计时本身 | 继续 | |
| 输入请求消费 | **暂停**，仅保留最新 `pending` 施法请求和有界松开/方向状态（R9） | P1 仍更新输入状态、连发相位和历史；按下请求携带原历史序号 |
| AI 决策 | **暂停**（新规则；旧实现照常决策，但意图要等解冻才生效，无可观察差异） | AI 不在比对范围 |
| 时间轴片段时间、cue、取消窗口 | 暂停 | |
| FSM 转移（写 `state`） | **仍发生** | 先设顿帧再同帧进受击/死亡态（对齐参考语义：`_hitReaction` 先冻结后受击） |
| 受击硬直/倒地计时、enter 动作（动画/位移） | 暂停 | 状态已转移但 enter 被推迟：`HitStateComponent::enterPending` 标记，解冻后补做 |
| 位移积分、跟随 | 暂停 | |
| 动画时间、受击框采样 | 暂停；受击框保留上一次采样，**仍参与碰撞** | 旧实现同 |
| 特效命中间隔 `hit_interval` | 特效暂停时暂停 | |
| 全局慢放 | 所有计时都使用缩放后的 dt | `WorldClock.dtMs` |

本轮已实测完整 `kSchedule` 下的 25 组受控 probe，覆盖 P2 前注入、freeze/static 边界与组合、Combat P8 命中注入及目标延迟；逻辑 dt 约为 33.33332ms，clone 与快照恢复后的推进结果一致。零延迟 Combat P8 注入的位移/动画实测如下（命中帧的 P5/P6 已执行，表中计数只统计后续 tick）：

| 注入冻结时长 | 后续位移/动画停顿 tick 数 |
|---|---:|
| 16ms、33ms | 0 |
| 34ms、50ms | 1 |
| 67ms | 2 |
| 100ms | 3 |

这些结果只描述受控 probe，不外推为全部技能的实机结论。本轮未改生产暂停规则、玩法计时或调度，也不宣称顿帧问题已修复。逐击短闪的计时包络属于 render 层（§8.4），不回写 `PauseComponent` 或其他模拟状态。

---

### 3.5 输入、采样与指令（第 6–7 阶段）

每帧输入为 `PlayerInput{slot, direction, held, pressed, released, lateSteps}`：direction/held 是帧末状态，pressed/released 是本帧主体边沿；`lateSteps` 保存主体之前按来源帧排序的 `InputStep{direction, pressed, released}`，不单独保存 held，最多 `kMaxLateCarryFrames`(12) 步。`InputDirection` 为屏幕绝对 8 向加 Neutral；`InputKey` 是 flags（Attack/Jump/Skill/Dodge/Crazy/Awaken 位 0–5、Artifact1/Artifact2 位 6–7、Hotbar1..12 位 8–19、组合 HotbarAll/Any），`InputKeyMask` 是其别名。`hotbarKey`/`hotbarIndex` 统一转换栏位顺序与键，实际栏位数来自 `hotbar_slot`（打包上限 12）；`aimOf` 唯一转换方向为移动象限/角度。

缺少某槽位输入 = direction/held 不变且无新边沿/步骤；显式默认输入表示 Neutral、无键按住，也须通过前态校验。同帧点按的 pressed/released 同时置位、held 清零。`NetCodec`、authority 提交和场景读取边界拒绝非法方向、未知位以及不满足 `pressed & ~held ⊆ released` / `released & held ⊆ pressed` 的输入，不静默修正。无世界前态的编解码还拒绝越界或无法成立的步骤序列；`isValidFrameInput` 拒绝重复槽位。已知前态时，`isValidPlayerInput(input, previousHeld)` 逐步要求单边沿只按下未按住键或松开已按住键，双边沿按前态解释为按放/松按、保持电平；用 `inputHeldAfter` 回放步骤及主体后必须等于最终 held。服务端仅自行生成 lateSteps，客户端提交必须为空。

`InputSystem` 更新 `PlayerInputStateComponent`：direction、held、attackHeldFrames、容量 32 的历史环形缓冲及 head/count/nextHistorySerial。历史只记方向变化和按键按下，带逻辑帧、绝对方向或 key、当帧 facing。状态、历史与单调序号全部进入快照/hash。请求带 `KeyEdge`（Pressed/Held/Released）与按下历史序号，冻结后仍定位原来的结尾边沿。普攻按住每 `input_rule.attackRepeatFrames`（6）帧发一次请求，其余动作/装配栏键每帧发；Skill 只在 Pressed 查指令，本身无动作，Awaken 预留。`PlayerIntentSystem` 可控制且非 Attack 时每帧按当前方向生成移动（Neutral Stop，其余 Run），硬直结束后仍按方向会继续移动；Attack 中方向变化仍改写方向意图，否则只清移动模式。不能控制时丢弃其他请求但仍转交 Released，使蓄力可结束。

`InputSystem` 先逐步回放 lateSteps，再处理主体。方向变化、重复按放依次进入历史和请求队列，历史帧号统一记消费步骤的当前帧，指令步间隔可以为 0；不把边沿按位 OR 为一次点击。步骤本身不进入组件/快照，但消费后的状态和历史进入快照/hash，步骤归档在 NetCodec 与当前 replay v25。

指令配置为 `skill_leaf.command`（空串禁用）与 `commandPriority`。转换器调用其自有的 `tools::command::build`，编译为 `battle_command` / `CommandDef{id=leafId, skillId, steps, priority}`；sim 只读 token，不解析字符串。语法只含 `↑↓←→↖↗↙↘` 与 `<Attack>`/`<Jump>`/`<Skill>`，无空白、最多 8 步、必须以按键结尾；横向相对朝向。Pack 拒绝语法错误、被动/basicAction 叶子带指令、同一基础职业谱系（包括兄弟转职）相同步骤（无论优先级）。`input_rule` 恰有 id=1 一行，两个帧数均须为正；`commandStepFrames=9` 是相邻步骤的最大间隔。

`resolveKeyPress` 仅在结尾键的 Pressed 边沿从历史向前匹配。跳过 Neutral、未被要求的斜向与不相关类型的历史；被要求的斜向必须出现，其他不匹配方向中断。`↓↓` 要求中间松开产生两个独立方向条目。使用首步记录的 facing 锁定整个指令朝向。`SkillBookComponent.commands` 在建书时按优先级降序 > 步数降序 > 技能 id 升序预排；候选为已学主动指令叶子，不必装配。取第一个匹配且可施放的候选，全不可施放则回到键本义；命中推进 `commandHistoryFloor` 到结尾按下之后，防止历史复用。栏外指令条目由 `SkillEntryKey{Command, leafId}` 标识，已装配的指令条目复用其 `Hotbar` 条目。叶子 11012 已加入树 11，使用 `←↓→<Skill>`。

`SkillCastComponent.castKey`/`nextCastKey`/`nextKeyReleased` 保存当前/缓存下一招的发起键与提前松开状态。HoldRelease 在对应键 Released 时切到 `SkillDef.releaseSequences`；缓存招开始前松开则开始后立即切换，Held 重复不重启蓄力，Press/Release 同帧也保留顺序。`skill_leaf.pvpForbidden` 在 `queryCastAvailability` / `prepareCast` 共用的条目检查中同时约束装配栏与指令。

客户端 `InputSampler` 共用于本地、联网与城镇，只采样状态和边沿，同轴对向键后按者优先；`hasChange` 检查变化。`ui/input/KeyBindings` 默认：方向键移动；X Attack、C Jump（当前 Sprint）、空格 Skill、Z Dodge、V Crazy、B Awaken；A/S/D/F/G/H 对应 Hotbar1..6，Q/W/E/R/T/Y 对应 Hotbar7..12。HUD/虚拟摇杆回调按下/松开。`KeyBindings::save/load/resetToDefault` 在 Axmol `UserDefault` 的 `input.keyBindings` 存整套 `KEY_NAME=InputName` 文本，GameScreen / TownScreen 启动时加载；空数据、重复物理键、未知物理键/逻辑输入整套拒绝，输出英文错误并保存默认值，不部分合并。无引擎依赖的 `KeyBindingsData` 承担默认值、序列化与校验，`KeyBindingsTest` 覆盖；改键界面留待设置界面。

手机 HUD 固定右下普攻/跳跃/闪避，外圈动态发现 `skill0`…`skillN` 模板节点（当前 12 个，与 `kHotbarPageNodeCount` 一致），另有翻页（仅多页时显示）、爆气（Crazy）与默认隐藏的觉醒占位。`HotbarPager` 根据 `HudView::hotbarRows` 中的配置 `hotbar_slot.page` 分组，用全局栏位下标绑定 `hotbarKey(index)`；不足一页隐藏多余节点。默认表把 12 个栏位都放在第 1 页。翻页只改界面页，不进 sim；先发送仍按住栏位键的松开，再绑定新页。冷却从 `HudView` 读取。`HudPagingTest` 覆盖配置分组、同页 12 栏、循环翻页与松键；翻页截图尚未视觉验收。

---

## 4. 数据：组件、单例、事件

### 4.1 `core/ecs` 增补

| 文件 | 内容 |
|---|---|
| `EventQueue.h` | `template <class T> struct EventQueue { std::vector<T> items; push/clear/size/empty; MG_REFLECT(EventQueue, items) }`。作为单例登记，进入快照。若 `MG_REFLECT` 在类模板内不可用，改为每种事件一个具名队列结构体 |
| `Schedule.h` | `template <class W> struct SystemEntry { const char* name; uint8_t phase; void (*run)(W&); }` 与 `runSchedule(W&, std::span<const SystemEntry<W>>)`；可选的逐系统观察钩子（函数指针，默认空，用于耗时统计/追踪） |
| 不变 | 组件上限 64（签名是 `std::bitset<64>`），新 sim 计划约 37 个组件 |
| `System.h` | 新 sim 不用（虚接口与“无虚函数”约定冲突）；随旧实现一起删除（目前只有一个旧测试 include） |

### 4.2 组件

| # | 组件 | 字段要点 | 写入方（所有者） | 主要读取方 |
|---|---|---|---|---|
| 1 | `IdentityComponent` | `kind`(Role/Effect/Obstacle/Goods/Portal)、`configId`、`camp`、`hostileMask`、`roleType`、`roleTags`(种族/体型标记，取自 `RoleDef`)、`level`、`aiDifficulty`(玩家/无 AI 默认 1；召唤物原样继承主人含 0)、`playerSlot`(可选)、`owner`、`rootOwner`、`born{frame, stage}`、`ordinal`（同配置第几个，用于语义键） | EntityFactory（只在生成时写） | 全部 |
| 2 | `InactiveComponent` | 标签：变身后休眠、跨房缓冲、房间挂起 | TransformSystem / Room 系统 | 全部（跳过） |
| 3 | `DespawningComponent` | 标签：本帧待回收（R4） | `life::rules::despawn` | 全部（跳过） |
| 4 | `Puppet` | `playerId` | InputSystem | Locomotion、view |
| 5a | `PlayerControlComponent` | `slot`、`requests[]{direction, key, edge, historySerial}`（仅本帧，保序）、单槽 `pending`（key=None 为空）、`pendingReleases`、`pendingDirection` | Input / PlayerIntent | — |
| 5b | `PlayerInputStateComponent` | `direction`、`held`、`attackHeldFrames`、32 条 `history[]{frame, direction, key, facing}`、`historyHead/historyCount/nextHistorySerial`，全部入快照/hash | InputSystem | PlayerIntent、指令匹配、RollbackSession |
| 6 | `IntentComponent` | `move{mode: None/Stop/Walk/Run/MoveTo, quadrant, angle, targetPos}`、`buttons[]{key, edge, historySerial}`、`castSource`、`target`、`presetSkillIndex`、`aiCastCandidates[32]`（首项为准备成功的下标）、`aiCastCandidateCount`（0 或 1）；AI 准备在选择阶段，不模拟按键 | PlayerIntent / Ai（每帧重写），SkillRequest 消费直发/候选 | SkillRequest、RoleFsm、Locomotion |
| 7 | `AiBrainComponent`（S4 已实现） | 警戒、上次动作、分支冷却[32]、技能间隔[]、仇恨计时、目标、当前移动分支的优先级 | AiSystem | AiSystem |
| 8 | `TransformComponent` | `position`、`towardX`、`vectorX`、`vectorZ`、`scale` | DisplacementSystem、FollowSystem；FSM/时间轴（瞬移、转向）；Combat（受击转向） | 全部 |
| 9 | `DisplacementComponent` | 曲线 id、各轴已用时/速度/加速度、重力、反弹、策略{wall, floor, endOnBrake}、事件位{brake, air, floor, lie, wall}、追踪目标、控制速度、`noFloorBounce`(浮空耗尽落地不反弹) | DisplacementSystem（积分）；FSM/时间轴/Locomotion（启动、设置控制速度） | 状态体、FSM |
| 10 | `FollowComponent` | `target`、`mode`(0/1/2)、`offset` | EntityFactory | FollowSystem |
| 11 | `MotionStateComponent` | 动作文件、名称、entry、`timeMs`、`rate`、`loop`、`completedLoops`、`completedThisFrame` | Animation（推进）；FSM/时间轴（播放新动作） | 时间轴、FSM、Hitbox、view |
| 12 | `HitboxesComponent` | 攻击框[]、受击框[]、`radius`、`depth`（3D 受击/攻击深度全长；0 用动作框深度）、`sampledFrame` | HitboxSystem | Collision |
| 13 | `ContactMemoryComponent` | `Entity[]`（`MaxHitTargets = 16`） | Collision | Collision |
| 14 | `StatsComponent` | `base[StatId]`、`mods[]{stat, value, source}`、`final[]`（缓存）、`dirty` | `stats::rules`（Buff op 登记修正）、EntityFactory（基础值） | Combat、Movement、Skill、Vitals |
| 15 | `HealthComponent` | `hp`、`mp`、`ep`、`maxMp`、`maxEp`、`shield{amount, layers}`、`dead`、`beHitEnabled`、采样 `prevHp`/`prevEp` | `health::rules`（Combat、Buff、Vitals、Room 调用） | 多数 |
| 16 | `StatusFlagsComponent` | 引用计数：SuperArmor、Invincible、Stun、Durance、Palsy、Frozen、Silence、Stealth、NoHeal、NoCrystalCost；派生 `canMove()`、`canControl()` | `buff::rules` | 多数 |
| 17 | `PauseComponent` | `freezeMs`、`staticMs`、`paused`、`staticResetAtMs` | Combat/时间轴写入，PauseTick 递减 | 推进类系统 |
| 18 | `HitStateComponent` | 浮空值/重量/疲劳/受击计数、硬直 ms、待处理受击请求 `{hitDefId, towardX, kind}`、受击保护、最近攻击者与伤害记录（供 AI 仇恨）、接触点、`hitType`(0 击退/1 击倒/2 击飞/−1 无受击)、`enterPending`(顿帧推迟 enter) | Combat（请求与记录）、HitReaction（计时）、FSM（消费请求） | FSM、AI、条件 |
| 19 | `ComboMeterComponent` | `{count, maxCount, grade, maxGrade, exp, timerMs, killedTargets}`。`VitalsTickSystem` 负责连击超时清零与评价经验衰减；`CombatSystem` 在命中时按 `EffectDef.comboExp` 与 `BuffStat::ComboExpScale` 累加连击数/评价经验并维护本局最高 `maxCount` / `maxGrade` | Combat（命中）、Death（击杀目标）、Vitals（超时衰减） | Buff 条件、view |
| 20 | `TauntTableComponent` | `{applicator, weight}[]`（首次出现顺序） | `buff::rules` | AI |
| 22 | `SummonComponent` | `owner`（直接主人）、`root`（最终主人，主人也是召唤时取其根）、`remainingMs`（正值寿命；零到期后为负哨兵，普通死亡不改写） | EntityFactory、Vitals、`health::rules::expireSummon` | 伤害（标准伤害取根）、Death、FSM |
| 23 | `TransformLinkComponent` | `members[]`（全部形态实体）、`index` | TransformSystem | Death、Despawn |
| 24 | `RoleStateComponent` | `state`(RoleStateId)、`prev`、`stateMs`、`data`（小型 variant）、`deathRequested`、`reviveRequested` | RoleFsm（唯一转移者）；Death/Room 只写请求位 | 多数 |
| 25 | `SkillBookComponent` | 技能运行数据（含来源 `leafId`）、`entries: vector<SkillEntryKey>`、`hotbar`（栏位到条目下标）、全局修正登记（含类型化目标）、预排 `commands[]{leafId, slot}`、`commandHistoryFloor` | SkillRequest、Cooldown、`skill::rules`；`buff::rules`（技能修正） | Skill、AI、view |
| 26 | `SkillCastComponent` | 当前/缓存技能下标、允许打断/至尊打断、`switched`、`nextRun`、`interrupted`、`crazy`、`castKey/nextCastKey/nextKeyReleased`（HoldRelease） | `skill::rules`（SkillRequest、FSM、时间轴、Combat 强制打断） | 时间轴、FSM、条件 |
| 27 | `ActionTimelineComponent` | 片段 id 列表、当前下标、片段时间 ms、尾延时 ms、下一个 cue 下标、片段 Buff 实例序号[]、召唤/定身/变身已触发位、定身复位时间 | TimelineSystem | FSM（完成位） |
| 28 | `EffectInfoComponent` | `configId`、`owner`、来源上下文{skillId, baseSkillId, slot, artifactId, artifactIndex}、`capabilityTrigger` | EntityFactory | Combat、Despawn |
| 29 | `HitTrackerComponent` | 本帧命中数、命中间隔剩余、已命中目标[] | Combat | Combat |
| 30 | `LifetimeComponent` | autoRelease 策略、是否随主人销毁、是否允许后继 | EntityFactory、Combat | Despawn |
| 31 | `BuffListComponent` | 实例[]{serial, id, initialId, lifecycle, context, latched, 规则小状态}、免疫登记、添加 CD、`nextSerial` | `buff::rules`、BuffTick | Combat（条件）、view |
| 32 | `AbilityListComponent` | 能力实例[]（CD、周期、结束倒计时、上下文） | `buff::rules`、BuffTick | — |
| 33 | `ObstacleStateComponent`（S4 已实现） | 剩余受击次数、动作计时 | ObstacleSystem | view |
| 34 | `GoodsStateComponent`（S4 已实现） | 拾取状态、抛射 | InteractSystem | view |
| 35 | `PortalStateComponent`（S4 已实现） | Close/Active/Transfer 三阶段；类型化 `limit`/`limitValue`，与 PortalPhase/传送目标类型分列 | Room、Interact | view |
| 36 | `DropTableComponent`（S4 已实现） | 死亡掉落配置；可选药品掉率由通用装配在构造后挂上，缺省保持旧装配 | EntityFactory | Death |
| 37 | `MoveClock` | 连续移动/站立秒数（条件 171/172 使用） | Vitals | 条件 |
| 38 | `RoomPlacementComponent` | 配置放置身份 `{roomId, kind, configIndex}`；运行时掉落无此组件 | EntityFactory | RoomRules |

### 4.3 单例

| 单例 | 内容 | 所有者 |
|---|---|---|
| `WorldClock` | `frame`、`elapsedMs`、`dtMs`、`dtSec` | Clock |
| `RngState` | 唯一的 `Random` | 只经 `rng::draw` |
| `SlowMotion` | 外部定长慢放 + KO 曲线 | Clock、Room |
| `PlayerSlots` | 槽位 → 实体 | Spawn、Room |
| `MapRegion` | 地图可行走区域 | Room（换房时重载） |
| `RoomState` | 房间流程与瞬时换房请求（含 `transferKeyCost`）；不含副本全局计数 | Room |
| `CopyRunState` | 副本全局 `elapsedSeconds`、`usedRevives`、`visitedRooms`、`portalKeys`、`releasedPlacements`；仅 `room::rules` 写入 | RoomRules |
| `ScheduledActions` | 有序列表 `{dueMs, seq, owner, action}`；`action` 为 variant（延迟顿帧、波次到时等）；取代旧 `LogicTimers` | 各系统登记，ScheduledActionSystem 执行 |
| `SpawnRegistry` | 下一个生成序号、各配置的 ordinal 计数（语义键） | SpawnFlushSystem |
| 事件队列（§4.4） | 每种事件一个 `EventQueue<T>` | 见 §4.4 |
| `PresentationEvents` | `events`、`nextSeq` | Present |

`World::clone()` 复制世界配置、初始化标记、实体分配状态、组件和单例。副本从遍历深度零开始，原世界的嵌套遍历仍受回收保护。测试抽样策略 `DrawPolicy`、外部追踪输出和本帧借用的输入都留在原世界。调用方需要在副本上继续抽样或追踪时，须重新挂接。

### 4.4 事件类型

| 事件 | 类别 | 字段 | 生产者 | 消费者 |
|---|---|---|---|---|
| `SpawnRequest` | 请求 | kind、configId、owner、来源上下文、生成时已解析的位置/朝向/向量、寿命 ms、继承掩码 | 时间轴、Combat、Death、Despawn、Room、op `Apply`(不生成实体) 之外的生成点 | SpawnFlushSystem |
| `DespawnRequest` | 请求 | entity、reason（片段结束/命中次数/主人消失/打断/死亡动作结束） | 多处（同时立即打 `DespawningComponent`） | DespawnSystem |
| `TransformRequest` | 请求 | entity、目标角色 id、type、actionId | 时间轴 | TransformSystem |
| `DeathRequest` | 请求 | entity、killer、effect | `health::rules` | DeathSystem |
| `RoomRequest` | 请求 | kind（复活/回城/传送）、参数 | Input、Interact | RoomDirector |
| `SpawnEvent` | 事实 | entity、kind、configId、owner、语义键 | SpawnFlushSystem、TransformSystem | Present、Debug |
| `ContactEvent` | 事实 | a、b、phase(Began/Continue/End)、point | Collision | Combat、Obstacle、Interact |
| `HitEvent` | 事实 | attacker、effect、target、hitDefId、result(Hit/Evade/Miss/NoDamage)、damage、critical、killed、contact | Combat | Present、Debug |
| `HpEvent` | 事实 | entity、delta、cause(Hit/Dot/Heal/Cost/Shield)、source | `health::rules` | Present（DOT 飘字）、Debug |
| `DeathEvent` | 事实 | entity、killer | DeathSystem | Room、Present、Debug |
| `CastEvent` | 事实 | entity、skillId、slot（`SkillEntryKey`）、phase(Prepared/Began/Ended/Cancelled/ColdStart/ColdEnd/EpZero/AfterCrazy) | Skill、Cooldown、Vitals | Present、Debug |
| `ActionEvent` | 事实 | entity、actionId、phase(Begin/End) | 时间轴 | Debug |
| `StateEvent` | 事实 | entity、from、to | RoleFsm | Present（受击亮度等）、Debug |
| `BuffEvent` | 事实 | entity、buffId、serial、phase(Added/Stacked/Removed) | `buff::rules` | Present（BuffSpine、图标）、Debug |
| `CueEvent` | 事实 | entity、kind（音效/震屏/残影/提示/对白/全屏演出/白框/隐身视图/霸体描边/玩家技能拒绝…）、ids | 时间轴、`buff::rules`、Combat、技能请求 | Present |
| `RoomEvent` | 事实 | kind（状态变化/胜利/失败/警告/PVP 结束）、载荷 | Room | Present |
| `DespawnEvent` | 事实 | entity、reason | DespawnSystem | Present、Debug |
| `DisplacementEvent` | 事实 | entity、phase(Began/Ended/Replaced)、curveId | `displacement::rules`、DisplacementSystem | Present、Debug（终点坐标由 DebugSinkSystem 在 P11 读 `TransformComponent`） |
| `HitStopEvent` | 事实 | entity、freezeMs | `combat::rules`（命中微管线）、ScheduledAction（延迟顿帧到时） | Present、Debug（毫秒→帧数在 DebugSinkSystem 换算） |

事件只能是**玩法事实**或**请求**：凡是登记为单例队列的事件，都必须是表现层或玩法也可用的事实，不得为 golden 摘要专门造事件。摘要需要的派生信息（帧数换算、终点坐标、动作名差分）一律在 DebugSinkSystem / 导出器里从事实与组件推出，不写回任何玩法组件或 `World` 的序列化状态。

### 4.5 队列语义

| 方面 | 规则 |
|---|---|
| 顺序 | 入队顺序就是处理顺序。生产系统按 §3.2 顺序运行、按创建顺序遍历，所以队列内容完全确定 |
| 生命周期 | 请求与事实只在本帧有效，12.2 清空。`PresentationEvents` 例外：保留到下一帧 0.1 才清空，供表现层取走。跨帧需要一律用组件状态或 `ScheduledActions`（二者都进快照） |
| 读写 | 事实可多读、只读；请求由唯一所有者系统排空 |
| 句柄 | 事件只存值与 `Entity`；消费时检查 `alive()` 且不是 `DespawningComponent` |
| 快照与回滚 | 请求/事实队列是单例，进入快照/hash，帧边界上为空（Debug 断言）。`PresentationEvents` 是例外：保留刚完成帧的事件及 `nextSeq`，进入快照/hash；表现层只能复制读取，不得为交付而排空世界队列 |
| 重入 | 系统不消费自己本遍产生的同类事件。唯一的环（Despawn → SpawnRequest → SpawnFlushSystem）被同步点顺序打断 |

### 4.6 通信原则与同步规则链（P-1）

1. 系统之间不互相调用；系统可以调用规则库。
2. 规则库只写本领域组件，其余影响一律追加事件（生成、销毁请求、表现）。
3. **同步规则链**是唯一允许的即时连锁，只出现在下列点上：命中微管线（§6.6）、施法开始/结束、动作片段进入/退出、Buff 计时与触发 op 执行。在这些点上可直接调用 `buff::rules::fire / admit / remove`、`health::rules::applyDelta`、`skill::rules::forceInterrupt`。
4. 同步链的约束：不创建或回收实体（只发请求、只打 `DespawningComponent`），不推进时间，深度不超过 8（R16）。

未采用的备选：“命中批处理”——先为全部接触触发 BeforeHit，再统一算伤害，再统一触发 AfterHit。它更“纯”，但同帧多段命中、命中叠层、目标在第一段已死这些情况下伤害结果与旧实现不同，违反 D0-3。如果用户更看重纯队列，可接受“同帧多命中场景伤害不再逐一相等”，届时只需把 CombatSystem 拆成三个系统（§11 Q1）。

---

## 5. Buff：可组合 op 模型

### 5.1 运行时模型

转换器把 `buff.lua` + `buff_rule.lua` 的每一行降级为一个 `conf::battle::BuffDef`：

```text
BuffDef
├─ 准入 admission     stackKey(规则族, subType)、priority、maxStacks、removeAllStacks、resetType(0..7)、
│                     cd/cdPvp、probability/probabilityRepeat、immunityClass(buffType)、areaMask、
│                     target 选择器、binding、inherit 掩码、addType、destroyType
├─ 生命周期 lifecycle executeType(1/2/3)、times、intervalSec、innerCdSec（语义原样移植旧实现 BuffLifecycle）
├─ 激活 activation    beginOn / endOn(TriggerPoint)、事件目标过滤、oneShot、conditions(Predicate[])、
│                     latchOn 掩码(E/T/B)、releaseOn 掩码(X/N)
├─ 常驻 persistent    Op[]：激活时应用，失活时按来源（实例 serial）整体撤销
├─ 瞬时 instant       onEnter / onTick / onBegin / onEnd / onExit：Op[]
├─ 监视 watch         Watch / StateTimer（可选）
└─ 表现 presentation  spine / audio / icon / tips 原样透传给表现层
```

运行时只有一个解释器 `buff::rules`，没有“每条规则一个类/函数”。钩子沿用旧实现的五个：E=Enter、X=Exit、T=Update（周期）、B=Begin（began 事件）、N=End（ended 事件）。

- 常驻 op 的“激活/失活”由 `latchOn/releaseOn` 决定。例：霸体 `[E/X]`（只认 Enter/Exit），减速 `[EB/XN]`（Enter 或 Begin 激活，Exit 或 End 撤销），血量越少伤害越高 `[B/N]`（只认事件窗口）。实例上有一个 `latched` 门闩，重复激活不重复叠加——这正是旧实现与参照工程里随处可见的 `bTrigger` 模式。S4d 中，重复被接受的 Begin 会重新准入 persistent Kids，不重新激活其余全部常驻状态。
- 撤销不再“减回去一个数”，而是删除该实例登记的全部修正（§5.7），所以不存在“加了 0.3 减了 0.2”的漂移。

### 5.2 生命周期与准入（原样移植）

准入顺序（`buff::rules::admit`）：

1. 接收者 `InactiveComponent` / `DespawningComponent` → 拒绝。
2. 被免疫（规则 id 或全免）、该 Buff id 仍在添加 CD、带减益免疫且 `buffType ∈ {3,4}`、区域过滤不通过 → 拒绝。
3. 概率：`p = probability`（`probabilityRepeat=1` 时 ×已有层数），`rng::draw(BuffProbability) < p` 才继续。
4. 按 `(规则族, subType)` 找已有实例（`subType = -1` 不查重）：没有 → 新实例并按 executeType 处理（1 立即激活并执行 Enter；2 激活等周期；3 不激活等事件）；已有且 `old.priority ≤ new.priority` → 按 resetType 刷新或叠层。
5. 记录添加 CD；同步触发 AddBuff（R7：新实例不接收正在进行的分派）。

接收者选择（`target` 字段）：1 自身、2 事件目标、3 事件队友、4 队伍成员、5 敌方阵营、6 Boss、7 怪物与精英、8 事件目标为自身、9 全阵营、10 敌方阵营除自身。

周期（每帧 P2，秒制）：

| times | interval | 行为 |
|---|---|---|
| −1 | >0 | 每 interval 执行一次 T；有 innerCd 时再节流 |
| −1 | 0 | 每帧执行 T |
| 0 | >0 | 纯持续：到期移除一层 |
| >0 | >0 | 每 interval 执行一次 E，满 times 后移除一层 |
| >0 | 0 | 每帧执行 E，满 times 后移除一层 |
| <−1 或 interval<0 | — | 不计时 |

S4d 的 Watch/StateTimer 只在无限次数（`times=-1`）的 `ONCE_UPDATE` 中运行：先通过 dead/active/interval/innerCD 门控，监视器自身不受通用 activation conditions 短路。基础生命周期推进后，S4c 已取得且未退休的待绑定实例仍重试绑定。

重复添加（resetType）：0 不变；1 重置次数与间隔；2 重置次数；3 重置间隔；4 叠层；5 叠层 + 重置间隔；6 叠层 + 重置次数；7 叠层 + 全部重置。DOT 类（规则 `buffType=1`）重置时只在剩余次数更少时采用新值。新旧 id 不同时先对旧数据执行 Exit 再对新数据执行 Enter。

移除：每去掉一层执行一次 X；`removeRepeatAll` 一次去掉全部；层数为 0 时实例退出。**逻辑上立即失效，消失动画只在表现层播放**（旧实现在动画期间仍保留实例，属于表现驱动逻辑，不再沿用）。

### 5.3 触发点与激活方式

`began/ended` 的数值与旧 `BFEvent` 相同，新代码用 `TriggerPoint` 枚举。触发点在哪里被“同步触发”（P-1）：

| 值 | 触发点 | 发生处 | began / ended 行数 |
|---|---|---|---|
| 1 | BeforePrepareSkill | SkillRequestSystem：预约成功前（搓招在可施放检查之前） | 144 / 0 |
| 2 | BeforeCastSkill | FSM 进入 Attack：`beginCast` 完成 CD 与扣费之后 | 285 / 55 |
| 3 / 4 | BeforeHit / AfterHit | 命中微管线，攻击方 | 1556 / 0、613 / 1485 |
| 5 / 6 | BeforeToBeHit / AfterToBeHit | 命中微管线，受击方 | 116 / 0、46 / 107 |
| 7 | AfterCastSkill | `endCast` | 99 / 291 |
| 8 | AfterPrepareSkill | 已废弃，不触发（转换器告警） | 2 / 1 |
| 9 / 10 | BeforeNextSkill / AfterNextSkill | 新一招首段 `beginCast` / 末段 `endCast` | 29 / 3、0 / 35 |
| 11 / 12 | BeforeCrazy / AfterCrazy | 进入/退出狂暴 | 22 / 0、1 / 24 |
| 13 | EvadeSuccess | 命中微管线：闪避技能躲开 | 17 / 0 |
| 14 | BeforeDeath | `health::rules`：hp≤0 | 16 / 0 |
| 15 | EpZero | VitalsTick：狂暴 EP 归零 | 0 / 2 |
| 16 / 22 | UseTp / UseEp | `beginCast` 扣费 | 5 / 0、1 / 0 |
| 17 | ShieldClean | `health::rules`：护盾破裂 | 0 / 31 |
| 18 | AttackMiss | 命中微管线：属性闪避 | 5 / 0 |
| 19 / 20 | SkillColdStart / SkillColdEnd | `beginCast` 开始 CD / CooldownSystem CD 结束 | 1 / 36、0 / 0 |
| 21 | HpChange | `health::rules`：变化后仍存活 | 29 / 0 |
| 23 / 24 | BeforeArtifactSkill / AfterArtifactSkill | 神器施放（本地 PvE 两槽施放已实现，见 §11 Q6） | 252 / 0、17 / 7 |
| 25 / 26 | AddBuff / RemoveBuff | `buff::rules::admit / remove` | 8 / 6、0 / 6 |
| 27 / 28 | BeforeRoleSkillAction / AfterRoleSkillAction | 时间轴片段进入/退出 | 1 / 0、0 / 1 |
| 50 / 51 | BehaviorStateStart / End | 公开类型化状态转移：typed End → 既有通用 End 回调 → 状态赋值 → typed Start → 通用 Start；只分派给 StateTimer，同状态转移不触发，迟到准入不补 Start | — |

数据中的四种激活方式（9335 行）：

| 方式 | 行数 | 主要形态 |
|---|---|---|
| 常驻（无 began/ended） | 5965 | 出生/命中/拾取挂上即生效，到期或被移除失效 |
| 窗口（began 与 ended 都有） | 1983 | BeforeHit→AfterHit 1437（只影响这一次命中）、BeforeCastSkill→AfterCastSkill 244、BeforeToBeHit→AfterToBeHit 97、BeforePrepareSkill→BeforeCastSkill 54、其余 151 |
| 脉冲（只有 began） | 1282 | AfterHit 609、BeforeArtifactSkill 245、BeforeHit 116、AfterCastSkill 96、AfterToBeHit 44、其余 172 |
| 只有 ended | 107 | 常驻激活，事件到来时结束（AfterHit 48、ShieldClean 29 等） |

事件过滤：`eventParam[1]` 为 0 不过滤，8 表示事件目标就是自己，其余按事件目标阵营位匹配（1975 行用 2）；`eventParam[2] = 1` 表示触发一次后退出（148 行）；`binding = 1` 要求事件技能等于绑定技能。条件 `conditions` 在触发时求值（§5.6）。

### 5.4 Op 集

常驻 op（激活时应用，失活时按来源撤销）：

| Op | 参数 | 作用 |
|---|---|---|
| `Stat` | stat、value(ValueExpr)、live | 向 `StatsComponent.mods` 登记 `{stat, value, source}`；live 时每次 T 重算并替换 |
| `Flag` | flag | `StatusFlagsComponent` 引用计数 +1。Stun、Frozen 同时在激活瞬间执行 `Interrupt` |
| `SkillMod` | field(CdScale/MpCostScale/EpPlus/DisableSlot/DisableArtifact)、scope(All/Bound/Demand/Slots/Global)、targets（`SkillEntryKey[]`）、value、random | 登记技能级修正；Slots 作用域按类型化目标匹配，random 时用仿真 RNG 只选一个目标，结果按实例保存在 mods 中 |
| `Immune` | selector(Rules[]/BuffTypes[]/All) | 登记准入免疫 |
| `HpLock` | value | 登记锁血下限（多个锁相加） |
| `Shield` | amount、layers | 设置护盾值与层数；撤销时清零 |
| `Taunt` | weight | 在接收者的 `TauntTableComponent` 中为施加者加权 |
| `Kids` | ids[] | 激活及重复被接受的 Begin 准入子 Buff，失活时按子 Buff 的单层/removeAll 规则移除；重复 Begin 不重新激活其余常驻状态 |
| `Visual` | kind | 发出表现开/关（白框、隐身视图、霸体描边、墨汁屏） |

瞬时 op（在指定钩子执行，不撤销）：

| Op | 参数 | 作用 |
|---|---|---|
| `Dot` | coeff | `floor(标准伤害(施加者根) × coeff × (1+addition)) × 层数`，不计防御、暴击、浮动；经 `health::rules` |
| `Resource` | res(Hp/Mp/Ep/Anger)、amount、floor | 资源增减；治疗受 `NoHeal`、`HealingScale` 影响；扣血可选无视护盾 |
| `Apply` | ids[]、to(Self/Applicator/EventTarget/Area{sel, rx, rz})、n(ValueExpr)、pick(All/Weighted[]) | 准入 Buff。未显式给 `to` 时按子 Buff 自己的 target 字段分派（旧实现语义） |
| `Remove` | by(Id/Rule/Type)、keys[]、mode(All/Listed/Expr)、stacks(All/N[]) | All 在持有者池移除全层，每层执行真正 Exit，每个匹配实例最终一条表现事实、一次直接 RemoveBuff 行为脉冲；强制 Listed 的次数≤0 不处理，正次数忽略 removeAll 且无直接行为脉冲；非强制 Expr 按子目标分派、遵守 removeAll 且无直接脉冲。嵌套普通清理脉冲保留；结果计数写入 r0（X1） |
| `Cooldown` | target(Slots/All/Bound/Demand/ArtifactSlots/BaseSkills)、targets（`SkillEntryKey[]`）、mode(Reset{resetCount, resetThresholdSeconds, random}/SetRatio{base}/Add{sec}/Reduce{sec}/PerSlot/AddBaseRatio=6) | 技能目标在转换期解码；S4d 的 ModifyCDSkill 使用独立 AddBaseRatio（见5030），普通 SetRatio、Reset、Add、Reduce、PerSlot 不变。BaseSkills Reset 按槽筛选总充能时间的向上取整秒数，随机无放回选取指定数量，同槽全部变体清 CD 并补满次数 |
| `Extend` | rule、extraTimes | 该规则首个实例的次数上限 += n |
| `Ability` | id | 授予/触发特殊能力（`AbilityListComponent`） |
| `SpawnEffect` | effectId、mode | 生成特效（特殊能力用），标记 capabilityTrigger |
| `EnterCrazy` | — | 未在狂暴时进入狂暴 |
| `Interrupt` | — | `skill::rules::forceInterrupt` |
| `SetCost` | res(Crystal)、value | 设定技能晶体消耗 |
| `Sound` | audioId | 表现音效 |
| `ExitSelf` | — | 结束本实例（移除类规则执行完即退出） |

监视器：

| Op | 参数 | 作用 |
|---|---|---|
| `Watch` | predicates、kids、mode(Latched/Edge) | 在符合 §5.2 门控的更新中求值并缓存：true 挂子 Buff、false 移除。Latched 只在结果变化时动作；Edge 每次符合条件的更新都按结果动作 |
| `StateTimer` | kind(GetUp/HitRepel/HitFly)、threshold(op.value)、kids | 事件驱动既有 Valid/未完成秒数，反射顺序不变；达到阈值时先重置有效位/秒数并置粘性清理归属，再准入子 Buff、发出全新中性上下文的 Ability-only 类别脉冲；停留同状态不重触发，不按 op.i1 过滤能力键（X2） |

所有 op 还可带一个前置谓词（例：BuffSeparate 的 `Dot` 只在“正在移动”时执行）。

### 5.5 取值表达式 ValueExpr

| 表达式 | 值 |
|---|---|
| `Const(p)` | p |
| `PerStack(p)` | p × 层数 |
| `MaxRatio(p, res)` | 比例时 p × 上限，否则 p。阈值按旧实现：Hp 为 0≤p<1；Ep、Mp 为 p≤1 |
| `HpAmount(p, floor)` | BuffHP 专用：上一行规则，且 p<0、floor>0 时结果不低于 `floor − hp` |
| `BaseMaxHp(p)` | 不含 Buff 加成的生命上限 × p |
| `Lost(p, res)` | p × (上限 − 当前) / 上限 |
| `Cur(p, res)` | p × 当前 / 上限 |
| `SpeedBonus(a, b, cap)` | clamp((MoveScaleX − 1) / a × b, 0, cap) |
| `TypeCount(pool, types[], per, cap)` | min(池中 buffType 属于 types 的实例数 × per, cap)；pool = 自身或事件目标 |
| `CoolingSlots(per, cap)` | min(来源叶子标记 baseSkill 的冷却技能数 × per, cap) |
| `CoolingSlotTable(t[])` | t[来源叶子标记 baseSkill 的冷却技能数] |
| `ComboTable(t[])` | t[当前评价等级] |
| `LastDamage(p)` | 触发上下文中本次伤害 × p |
| `Reg(p)` | 寄存器 r0（上一个 `Remove`/`Count` 的计数）× p（X1） |

默认在激活时求值并快照；`live` 的 `Stat` 每次 T 重算。

### 5.6 条件谓词

`buff.lua` 实际用到 93 种条件编号，转换器把它们降为下面 13 种谓词；逐条语义以旧实现 `BuffCondition.cpp` 为准（逐条移植并配单测）。

| 谓词 | 覆盖的条件编号（举例） |
|---|---|
| `HasRule{subject, rule}` | 108–262 中全部 “Target/EntityBFxxx”，256/257 |
| `HasBuff{subject, id, minStacks}` | 198、258 |
| `HasBuffType{subject, type}` | 10、161、162 |
| `HasFlag{subject, flag}` | 100–107、116/117、246/247、259/260 |
| `Motion{subject, kind}` | 112–115（加/减速）、122/123（Air 仅 HitUp/HitDown）、241/242（NotAir 排除 GetUp/HitUp/HitDown/HitFloor）；均不读3D高度 |
| `Ratio{subject, res, min, max}` | 124–127、144/145、239/240 |
| `Delta{subject, res, lost/recovered}` | 154、163–169 |
| `RoleType{subject, IsBoss/NotBoss/TypeEq/Sign}` | 3（首领）、4（普通或精英怪物，英雄等不算）、173（roleType 等于参数）、174（目标 `roleTags` 与参数标记任一相交） |
| `Skill{kind, …}` | 5（搓招）、9、11–15（连段首/末/同槽）、175、243（技能判定表）、238（技能 id）、248（动作 id）、249（在 CD）；Opening 使用接受的 EVENT 身份，nil 才退到 active link>1；chain 先 bound 后 event，所选槽别名存在式匹配并共用跨 mode 最大 link；S4b SameSlotNext/DifferentSlot 与 S4d CD 语义保留 |
| `Artifact{check, ids}` | 232、233（已降为 Active：`Id` 比事件 `artifactId`，`Index` 比槽位，0 永不匹配） |
| `Event{kind}` | 1（目标死亡）、2（暴击）、150/151（暗/光受击特效）、155（UseTp：已存 spent≥作者阈值，含相等）；非 crazy cast 在 MP/EP 均扣除后只发一次，零消耗也发 |
| `Timer{moved/standing ≥ s}` | 171、172 |
| `Misc{…}` | 6（MP 足够）、7（晶体足够）、8（连击评价）、263（无运行时判定，恒不成立） |

#### 5.6.1 技能目标编码边界（第 8c 阶段）

原始整数有三个独立命名空间，全部在转换器解释：`skill_slot_code.lua` 保存 ModifyCDSkillNew / DisableSlots / SealSkill 技能部分及条件249 OnCooldown 使用的 OPERATION 操作码 1–19；`skill_judge_slot_code.lua` 保存条件 175 SkillList 的编码 1–28；条件 243 JudgeTable 使用独立的 1/2/3 与 −1。两张表均为 `{id, slot}`，只登记在 `MG_SOURCE_TABLES`，不进入运行时归档。`lower/SkillSlotCodeLower.cpp` 共享唯一源槽位名规则，将技能目标写入 `BuffOp::targets` / `Predicate::targets`（`SkillEntryKey[]`）；sim 不解析字母、原始编码或字符串前缀。

编号指令槽、指令组及 JudgeTable 均降为 `SkillEntryKey{Command, 0}`，表示任意栏外指令条目；其他键精确匹配。未知码、未知名、怒气 P（操作码 20 / 条件码 29）均为转换错误；神器 no-op 的 id 保留为独立神器编号。操作参数与条件参数不得混用编码表。

S4d 的 OnCooldown249 只查询类型化目标：任一匹配条目 `cd>0` 即真，不要求 timing 或正在施法；空目标为假，不回退原始技能 id。Judge175/243 保持原语义。

基础技能集合由来源叶子 `skill_leaf.baseSkill` 定义，ResetSkillCD 与冷却条件/表达式都使用它，连段/狂暴变体保留来源叶子。该集合与固定动作、装配位置无关；当前九个标记叶子见 §6.1。

### 5.7 Stat 修正栈

`StatsComponent.final[s] = base[s] + Σ mods(stat = s).value`。定点加法与顺序无关，所以修正的登记顺序不影响结果；`mods` 仍按登记顺序保存（快照稳定）。读取统一走 `stats::rules::get(world, e, StatId)`，脏标记时重算。

| StatId | 来源 | 读取方 |
|---|---|---|
| 16 个基础属性（力量…基础伤害）、PvpAtk、PvpDef | 属性表 × attribute_rate；属性表分段由角色 `attributeProfileId` 指定，英雄取「分段 + 等级」整行（缺行在入场边界拒绝），其余角色按等级在分段内插值 | 伤害公式 |
| AddHurt / AvoidHurt | 扩展属性 100 / 101 | 伤害（攻/受） |
| AddCrit / AvoidCrit | 102 / 103 | 暴击率 |
| AddMaxHp | 106 | 生命上限 |
| AddDodge / AddHit | 109 / 111 | 属性闪避 |
| AddCritHurt / AddCritHurtDef | 112 / 113 | 暴伤倍率 |
| AddArtifactHit | 114 | 神器或能力来源伤害 |
| AddFloorTime | 115 | 硬直/倒地时间 |
| MoveScaleX / MoveScaleZ | 移速倍率（基础 1） | 位移；`!canMove()` 时有效值为 0（派生，不再命令式清零/恢复） |
| ActionScale | 动作速率（基础 1） | 时间轴、动画 |
| MpRecoveryScale / EpRecoveryScale | 回复倍率 | Vitals、命中回 EP |
| MpCostScale / EpCostScale / CpCostScale | 全局消耗倍率 | 施法扣费、狂暴消耗 |
| HealingScale | 治疗效率（基础 0，治疗 × (1+Σ)） | `health::rules` |
| ComboExpScale | 连击经验倍率（基础 1） | Combo |
| ArtifactCdRate | 神器 CD 倍率 | 神器系统 |
| HpLock | 锁血下限之和 | `health::rules` |

技能级修正（CD 倍率、TP 消耗倍率、额外 EP、禁用计数）登记在 `SkillBookComponent`，同样按来源撤销。

### 5.8 143 条在用规则 → op

统计：`buff.lua` 共 9337 行，2 行 ruleId 非法；其余 9335 行使用 143 个规则类。旧实现分派表覆盖 79 类，其中 18 类是空标记（只供条件按规则查询），`AddByState` 的三个钩子是空函数；64 类未移植（404 行）。

图例：
- 旧：✓ 已移植；○ 空标记（已移植）；△ 旧实现为空或与参照实现有偏差；✗ 未移植（新 sim 按参照工程实现，无 golden）。
- 映射：● 核心 op 可表达；◐ 需要 §5.9 的扩展；✖ 不可表达或死规则，需要决策。
- `[EB/XN]` 表示常驻 op 的激活/撤销钩子；`E:` `T:` `B:` 前缀表示瞬时 op 在哪些钩子执行；p1、p2… 是 `paramValue` 下标（从 1 起），pv2 是 `paramValue2`。

**汇总**：● 128 类（9234 行）；◐ 12 类（97 行）；✖ 3 类（4 行）。

#### 5.8.1 状态、控制与标记（rule 1–63）

| id | 类名 | 行 | 旧 | 映射 | 备注 |
|---|---|---|---|---|---|
| 1 | BuffSuperArmor | 62 | ✓ | ● `[E/X] Flag(SuperArmor)`；E: `Sound`；`spine_step[1]=1` 时 `[E/X] Visual(霸体描边)` | 描边只是表现 |
| 2 | BuffCrazy | 1 | ✓ | ● E: `EnterCrazy`，仅实际 false→true 时手动取得 `latched`，End/Exit 释放一次 | 降级要求 maxStacks=1、persistent op 为空；仅取得门闩的实例拥有 Crazy Ghost |
| 3 | BuffInvincible | 50 | ✓ | ● `[E/X] Flag(Invincible)`；E: `Sound` | |
| 4 | BuffBurn | 122 | ✓ | ● E: `Dot(p1)` | 周期由 times/interval 驱动 E |
| 5 | BuffPoison | 33 | ✓ | ● E: `Dot(p1)` | |
| 6 | BuffSneer | 2 | ✓ | ● `[E/X] Taunt(p1)` | 权重记在施加者名下 |
| 7 | BuffStun | 6 | ✓ | ● `[E/X] Flag(Stun)`；E: `Interrupt`、`Sound` | 移动锁由 `canMove()` 派生 |
| 8 | BuffHPLock | 26 | ✓ | ● `[E/X] HpLock(MaxRatio(p1,Hp))` | |
| 9 | BuffSpeed | 165 | ✓ | ● `[EB/XN] Stat(MoveScaleX,p1) Stat(MoveScaleZ,p2)` | |
| 10 | BuffBleeding | 72 | ✓ | ● E: `Dot(p1)` | |
| 11 | BuffDurance | 54 | ✓ | ● `[EB/XN] Flag(Durance)` | 不打断施法 |
| 12 | BuffDark | 4 | ○ | ● 标记（无 op） | 供 `HasRule` |
| 13 | BuffThunder1 | 5 | ○ | ● 标记 | |
| 14 | BuffThunder2 | 3 | ○ | ● 标记 | |
| 15 | BuffThunder3 | 1 | ✗ | ● 标记 | 参照类为空 |
| 16 | BuffPlague1 | 1 | ✗ | ● E: `Dot(p1)` | |
| 17 | BuffPlague2 | 1 | ✗ | ● E: `Dot(p1)` | |
| 18 | BuffPlague3 | 1 | ✗ | ● E: `Dot(p1)` | |
| 19 | BuffBreakArmor | 3 | ✓ | ● `[EB/XN] Stat(AvoidHurt,p1)` | |
| 20 | BuffMagicUp | 1 | ✗ | ● `[EB/XN] Stat(AddHurt,p1) Stat(MpCostScale,p2)` | |
| 21 | BuffDark2 | 1 | ✗ | ● 标记 | |
| 22 | BuffSeparate | 12 | ✓ | ● E: `Dot(p1)`，前置谓词 `Timer(moved>0)` | |
| 23 | BuffCold | 42 | ✓ | ● E: `Dot(p1)` | |
| 24 | BuffPawMark | 6 | ✗ | ● 标记 | |
| 25 | BuffDeathMark | 12 | ○ | ● 标记 | |
| 26 | BuffPurplePoison | 12 | ✓ | ● E,B: `Resource(Ep, MaxRatio(p1,Ep))` | |
| 27 | BuffPassivation | 1 | ✗ | ● `[EB/XN] Stat(AvoidCrit,p1)` | |
| 29 | BuffRepent | 8 | ✓ | ● E: `Dot(p1)` | |
| 30 | BuffFall | 12 | ✓ | ● `[EB/XN] Stat(MoveScaleX,p1) Stat(MoveScaleZ,p2) Stat(AddHurt,p3)` | 第三参按旧实现加到 AddHurt |
| 31 | BuffPalsy | 10 | ✓ | ● `[EB/XN] Flag(Palsy)` | |
| 32 | BuffBurn2 | 2 | ✗ | ● E: `Dot(p1)` | |
| 33 | BuffChill | 9 | ✓ | ● E: `Dot(p1)`；`[E/X] Flag(NoHeal)` | 禁疗是参照语义，旧实现未做（已知偏差） |
| 34 | BuffFlaw | 3 | ✗ | ● `[EB/XN] Stat(AvoidHurt,p1)` | |
| 35 | BuffStarShield | 15 | ✓ | ● `[EB/XN] Stat(AvoidHurt,p1)` | |
| 36 | BuffGhostWalk | 15 | ✓ | ● `[EB/XN] Stat(MoveScaleX,p1) Stat(MoveScaleZ,p2) Stat(AddDodge,p3)` | |
| 37 | BuffGuard | 1 | ✗ | ● 标记 | |
| 38 | BuffBloodBeast | 6 | ✗ | ● `[EB/XN] Stat(AvoidHurt,p1) Stat(AddHurt,p2)` | |
| 40 | BuffRedPython | 5 | ✗ | ● 标记 | |
| 41 | BuffMeltingArmor | 2 | ✗ | ● E: `Dot(p1)` | |
| 43 | BuffCutSakura | 10 | ○ | ● 标记 | |
| 44 | BuffSilence | 1 | ✓ | ● `[E/X] Flag(Silence)` | |
| 45 | BuffLightMark | 5 | ○ | ● 标记 | |
| 46 | BuffStoneSkin | 6 | ○ | ● 标记 | |
| 47 | BuffAdjudication | 5 | ○ | ● 标记 | |
| 48 | BuffReverse | 5 | ○ | ● 标记 | |
| 49 | BuffElectricEye | 1 | ○ | ● 标记 | |
| 50 | BuffLightWing | 1 | ✗ | ● 标记 | |
| 51 | BuffSpeedStep | 1 | ✓ | ● `[EB/XN] Stat(MoveScaleX,p1) Stat(MoveScaleZ,p2)` | 参照实现在不可移动时不加；按旧实现无条件登记 |
| 53 | BuffUnstable | 2 | ○ | ● 标记 | |
| 54 | BuffDarkMark | 1 | ○ | ● 标记 | |
| 55 | BuffSuperBlind | 3 | ✓ | ● `[EB/XN] Stat(AddHit,p1)`；`Visual(墨汁屏)` | |
| 56 | BuffMight | 2 | ○ | ● 标记 | |
| 57 | BuffElectron | 1 | ✓ | ● E: `Dot(p1)` | |
| 58 | BuffElectron2 | 1 | ○ | ● 标记 | |
| 59 | BuffStealth | 10 | ✓ | ● `[E/X] Flag(Stealth)`；`Visual(隐身视图)` | 敌我可见度由表现层按阵营决定 |
| 60 | BuffFrozen | 3 | ✓ | ● `[E/X] Flag(Frozen)`；E: `Interrupt` | |
| 63 | BuffDarkMark2 | 1 | ○ | ● 标记 | |

#### 5.8.2 施加、移除与监视（rule 100–751）

| id | 类名 | 行 | 旧 | 映射 | 备注 |
|---|---|---|---|---|---|
| 100 | BuffAddByApplicator | 3397 | ✓ | ● `[ETB/N] Kids(p[])` | Exit 不撤销子 Buff；T 有门闩按旧实现（参照实现每次 T 都添加，已知偏差）；S4d 重复被接受的 B 重新准入 Kids |
| 102 | BuffAddByApplicator3 | 94 | ✓ | ● `[ETB/XN] Kids(p[])` | S4d 重复被接受的 B 重新准入 Kids，不重新激活其余常驻状态 |
| 103 | BuffAddByApplicator4 | 4 | ✓ | ● B: `Apply(p[], to=Applicator)` | 挂给事件中的攻击者 |
| 104 | BuffAddBySelect | 1 | ✗ | ● E,T,B: `Apply(p[], pick=Weighted(pv2[1]))` | RNG 类别 Choice |
| 300 | BuffAddByDetector | 38 | ✓ | ● E,T,B: `Apply(p[4..], to=Area{sel=p1, rx=p2, rz=p3})` | 选择器 4 友 / 5 敌 / 6 Boss / 7 怪与精英 / 9 全体 |
| 400 | BuffRemoveByType | 20 | ✓ | ● E: `Remove(Type, p[])`、`ExitSelf` | |
| 401 | BuffRemoveByTypeAddExtra | 3 | ✗ | ◐ `[EB/XN]` 激活：`Remove(Type,p1)→r0`（上限 p2）、常驻 `Stat(AddHurt, Reg(p3))`、瞬时 `Resource(Mp, 上限×r0×p4)` | X1 |
| 500 | BuffAddByState | 9 | △ | ◐ `StateTimer(kind=p1, threshold=op.value=p2, kids=p[3..])`；X: 按粘性归属撤销子 Buff | 旧实现三个钩子都是空函数；S4d 事件门控与阈值复位见 X2 |
| 600 | BuffAddByComboEvaluate | 3 | ✗ | ● T: `Watch(Latched, conditions, kids=p[])` | |
| 700 | BuffRemoveByRule | 6 | ✓ | ● E: `Remove(Rule, p[])`、`ExitSelf` | |
| 750 | BuffRemoveById | 52 | ✓ | ● E: `Remove(Id, p[])`、`ExitSelf` | |
| 751 | BuffRemoveById2 | 2 | ✓ | ● E: `Remove(Id, p[], Listed=pv2[i][1])`、`ExitSelf` | 强制正次数忽略 removeAll，≤0 不处理；无直接行为脉冲，嵌套普通清理脉冲保留 |

#### 5.8.3 伤害、暴击与防御修正（rule 800–1230）

| id | 类名 | 行 | 旧 | 映射 | 备注 |
|---|---|---|---|---|---|
| 800 | BuffAttributeCombo | 7 | ✗ | ● `[EB/XN]` 按 p1：1 `Stat(AddHurt)`、2 `SkillMod(CdScale, Demand/All)`、3 `Stat(MpCostScale)`、4 `Stat(AddCrit)`、5 `Stat(AddCritHurt)`；值 `ComboTable(p[2..])` | 转换器按 p1 展开成单个 op |
| 900 | BuffAttributeSlotCD | 11 | ✗ | ● `[EB/XN]` 按 p1：1 AddHurt、2 AddCrit、3 AddCritHurt；值 `CoolingSlotTable(p[2..])` | |
| 1000 | BuffDamageHurt | 865 | ✓ | ● `[EB/XN] Stat(AddHurt, PerStack(p1))` | |
| 1001 | BuffDamageHurt2 | 597 | ✓ | ● `[EB/XN] Stat(AddHurt, p1)` | |
| 1002 | BuffDamageHurt3 | 79 | ✗ | ● `[EB/XN] Stat(AddArtifactHit, p1)` | 只作用于神器/能力来源伤害 |
| 1010 | BuffDamageCrit | 250 | ✓ | ● `[EB/XN] Stat(AddCritHurt, p1)` | |
| 1011 | BuffDamageCritDef | 2 | ✗ | ● `[EB/XN] Stat(AddCritHurtDef, p1)` | |
| 1040 | BuffDamageReduction | 487 | ✓ | ● `[EB/XN] Stat(AvoidHurt, p1)` | |
| 1050 | BuffDamageHPLoss | 27 | ✓ | ● `[B/N] Stat(AddHurt, Lost(p1,Hp))` | |
| 1051 | BuffDamageCritHPLoss | 6 | ✗ | ● `[B/XN] Stat(AddCritHurt, Lost(p1,Hp))` | |
| 1070 | BuffDamageTPLoss | 11 | ✗ | ● `[B/XN] Stat(AddHurt, Lost(p1,Mp))` | |
| 1071 | BuffCurtTPLoss | 2 | ✗ | ● `[EB/XN] Stat(AddCritHurt, Lost(p1,Mp))` | |
| 1080 | BuffDamageTPResidue | 4 | ✗ | ● `[B/XN] Stat(AddHurt, Cur(p1,Mp))` | |
| 1091 | BuffHurtEPPercent | 6 | ✗ | ● `[EB/XN] Stat(AddHurt, Cur(p1,Ep))` | |
| 1100 | BuffDamageTypeGradation | 11 | △ | ● `[B/N] Stat(AddHurt, TypeCount(pool=p1, types=p[4..], per=p2, cap=p3))` | 数据 p1=2（数目标身上的 Buff）；旧实现只数自身池（已知偏差，§11 Q4） |
| 1101 | BuffHPTypeGradation | 2 | ✗ | ● E,B: `Resource(Hp, 上限 × TypeCount(...))` | |
| 1102 | BuffCritTypeGradation | 5 | ✗ | ● `[EB/XN] Stat(AddCrit, TypeCount(...))` | |
| 1103 | BuffCritDamageTypeGradation | 10 | ✗ | ● `[EB/XN] Stat(AddCritHurt, TypeCount(...))` | |
| 1200 | BuffDefendHPLoss | 5 | ✗ | ● `[B/XN] Stat(AvoidHurt, Lost(p1,Hp))` | |
| 1210 | BuffDamageBySpeed | 7 | ✗ | ● `[EB/XN] Stat(AddHurt, SpeedBonus(p1,p2,p3))` | 只增不减 |
| 1220 | BuffDamageCritByHPLost | 2 | ✗ | ● `[EB/XN] Stat(AddCritHurt, p1)` | 名不副实：参照实现是常量 |
| 1230 | BuffFloorTm | 1 | ✗ | ● `[EB/XN] Stat(AddFloorTime, p1)` | |

#### 5.8.4 生命、能量与 TP（rule 2000–4032）

| id | 类名 | 行 | 旧 | 映射 | 备注 |
|---|---|---|---|---|---|
| 2000 | BuffHP | 304 | ✓ | ● E,T,B: `Resource(Hp, HpAmount(p1, floor=p2))` | 扣血带 floor 时无视护盾 |
| 2002 | BuffModifyHPBasedByLostHp | 1 | ✗ | ✖ 参照工程没有这个类（加载即失败） | 判为死规则或按名实现 `Resource(Hp, Lost(p1,Hp))`（§11 Q4） |
| 2010 | BuffHPMAX | 33 | ✗ | ● `[EB/X] Stat(AddMaxHp, BaseMaxHp(p1))`；激活瞬时 `Resource(Hp, hp×p1)`；X 瞬时 `Resource(Hp, hp/(1+p1) − hp)` | N 不撤销，按参照实现 |
| 2020 | BuffHealingChange | 10 | ✗ | ● `[E/X] Stat(HealingScale, p1)` | 参照为空类，由扣血入口按存在性读取 |
| 3000 | BuffEP | 227 | ✓ | ● E,B: `Resource(Ep, MaxRatio(p1,Ep))` | p1≤1（含负数）为比例 |
| 3010 | BuffEPConsumeScale | 6 | ✓ | ● `[EB/XN] Stat(EpCostScale, p1)` | |
| 3020 | BuffEPRecoveryScale | 51 | ✓ | ● `[EB/XN] Stat(EpRecoveryScale, p1)` | |
| 3030 | BuffCPConsumeScale | 11 | ✗ | ● `[EB/XN] Stat(CpCostScale, p1)` | |
| 3040 | BuffEPPlus | 3 | ✗ | ● `[EB/XN] SkillMod(EpPlus, Demand/Global, p1)` | |
| 4000 | BuffTP | 87 | ✓ | ● E,B: `Resource(Mp, MaxRatio(p1,Mp))` | |
| 4001 | BuffTpAddNewBuff | 2 | ✗ | ● E,B: `Apply(p[], to=Self)` | 由 UseTp 触发 |
| 4010 | BuffTPConsumeScale | 206 | ✓ | ● `[EB/XN] SkillMod(MpCostScale, Bound/All, p1)` | 无绑定时同时登记全局 |
| 4030 | BuffTPRecoveryScale | 169 | ✓ | ● `[EB/XN] Stat(MpRecoveryScale, p1)` | |
| 4031 | BuffTPRecoveryScaleBySpeed | 6 | ✗ | ● `[EB/XN] Stat(MpRecoveryScale, SpeedBonus(p1,p2,p3))` | |
| 4032 | BuffTPRecoveryScaleBySlotCD | 6 | ✗ | ● `[ETB/XN] Stat(MpRecoveryScale, CoolingSlots(p1, cap=p2), live)` | |

#### 5.8.5 技能、冷却、免疫与其他（rule 5000–21004）

| id | 类名 | 行 | 旧 | 映射 | 备注 |
|---|---|---|---|---|---|
| 5000 | BuffCDSkill | 193 | ✓ | ● `[EB/XN] SkillMod(CdScale, Bound/All, p1)` | |
| 5001 | BuffUpdateArtifactCD | 5 | ✗ | ◐ E,T,B: `Cooldown(ArtifactSlots p[], Reduce(pv2[i][1] 秒))`，遇到不在 CD 的槽即停止 | 依赖神器系统，X5 |
| 5020 | BuffHemophagia | 6 | ✗ | ◐ B: `Resource(Hp, p1>1 ? p1 : LastDamage(p1))` | 参照实现由飞行血球到达时回血（表现驱动），需定时机（§11 Q5） |
| 5030 | BuffModifyCDSkill | 3 | ✗ | ● E,B: `Cooldown(CdTarget::Demand, CdMode::AddBaseRatio=6, Lit(p1))` | 有符号比例：remaining += 原始常态/PvP SkillDef 基础 CD × p1；正绑定身份优先，否则接受的事件身份，否则全部，匹配全部配置别名；应用时不钳制、不改 timing/次数/上限，普通 SetRatio 等操作不变 |
| 5040 | BuffConsumeCrystal | 7 | ✗ | ● E,B: `SetCost(Crystal, p1)` | |
| 5050 | BuffCrit | 276 | ✓ | ● `[EB/XN] Stat(AddCrit, p1)` | |
| 5060 | BuffCritHPLoss | 3 | ✗ | ● `[B/XN] Stat(AddCrit, Lost(p1,Hp))` | |
| 5070 | BuffSign | 17 | ○ | ● 标记 | |
| 5080 | BuffDeductEpReplaceHp | 2 | ✗ | ✖ 拟 `Redirect(Ep, p1, p2)` | 参照工程按另一个名字查询，从未生效（§11 Q4） |
| 5090 | BuffDeductTpReplaceHp | 1 | ✗ | ✖ 拟 `Redirect(Mp, p1)` | 同上 |
| 5100 | BuffImmune | 6 | ✗ | ● `[EB/XN] Immune(Rules p[])` | 参照实现 End 时误调“移除 Buff”；新实现对称撤销 |
| 5110 | BuffComboExp | 5 | ✓ | ● `[EB/XN] Stat(ComboExpScale, ComboTable(p[]) − 1)` | 旧实现直接赋值倍率，单实例时等价 |
| 5120 | BuffExtendDebuff | 2 | ✗ | ● E,B: `Extend(rule=p1, extraTimes=p2)` | |
| 5130 | BuffNotConsumeCrystal | 2 | ✗ | ● `[E/X] Flag(NoCrystalCost)` | |
| 5150 | BuffShield | 35 | ✓ | ● `[ETB/XN] Shield(MaxRatio(p1,Hp), layers=p4) Kids(p2)`；X,N 瞬时 `Apply(p3)` | 无门闩：每次 E/T/B 重设护盾值；ended 多为 ShieldClean |
| 5160 | BuffAvoidCrit | 62 | ✓ | ● `[EB/XN] Stat(AvoidCrit, p1)` | |
| 6000 | BuffImmuneDebuff | 13 | ○ | ● `[E/X] Immune(BuffTypes{3,4})` | 旧实现在准入时按存在性检查，等价 |
| 7000 | BuffLoopCheck | 163 | ✓ | ● T: `Watch(Latched, conditions, kids=p[])` | 缓存条件 true 挂子 Buff、false 移除，只在变化时动作；仅在 §5.2 的无限次数 ONCE_UPDATE 门控后执行 |
| 7001 | BuffWithTypeAddBuff | 3 | ✗ | ◐ E,B: `Count(by=p1∈{Type,Id,Rule}, key=p2, stacks≥p3)→r0`、`Apply(p4, n=p5×r0)`；X,N: 独立重算 `Count(stacks<p3)→r0`、`Remove(p4, Expr=p5×r0)` | X1；r0 数匹配实例，不累计层数；p4 是子 Buff，p5 仅缺省时为1，显式0/负数均零次调用；Exit/End 不复用进入计数 |
| 7002 | BuffLoopCheck2 | 187 | ✓ | ● T: `Watch(Edge, conditions, kids=p[])` | true 挂子 Buff、false 移除，每次符合 §5.2 门控的更新都动作 |
| 7003 | BuffWithTypeAddBuff2 | 24 | ✗ | ◐ 同 7001，匹配实例的层数比较改为 `=p3`，Exit/End 独立重算 `≠p3` | X1；沿用 p4 子 Buff、p5 仅缺省1及显式非正数零次调用 |
| 7004 | BuffSpecialAbilityApplicator | 127 | ✓ | ● E: `Ability(bindSpecialAbilityId)` | |
| 8000 | BuffDodge | 54 | ✓ | ● `[EB/XN] Stat(AddDodge, p1)` | |
| 8001 | BuffHit | 58 | ✓ | ● `[EB/XN] Stat(AddHit, p1)` | |
| 9000 | BuffResetSkillCD | 8 | ✗ | ● E,T,B: `Cooldown(来源叶子 baseSkill, Reset{resetCount=p1, resetThresholdSeconds=p2, random})` | 已实现数量上限、仿真 RNG 无放回抽槽、同槽全部变体与次数恢复；按总充能秒数向上取整，正阈值严格大于，负阈值严格小于绝对值，零阈值或零冷却不选 |
| 9001 | BuffResetArtifactCD | 3 | ✗ | ◐ E,T,B: `Cooldown(ArtifactSlots{1,2}, Reset{count=p1, threshold=p2, random})` | X5 |
| 9002 | BuffModifyCDSkillNew | 9 | ✗ | ● E,B: `Cooldown(slots=pv2[3], pick=pv2[1]（1 随机/2 顺序）, n=pv2[2], 每槽{threshold=pv2[4][i], base=pv2[5][i]（1 配置/2 剩余）, amount=pv2[6][i]（绝对值≤1 为比例，否则秒）})` | |
| 10003 | BuffCDArtifact | 28 | ✗ | ◐ `[EB/XN] Stat(ArtifactCdRate, p1)`；PVP 中宠物/时装来源即时重算神器 CD | X5 |
| 11000 | BuffAngerAdd | 13 | ✓ | ● E,B: `Resource(Anger, p1)`（变身中改加冻结时间） | |
| 20000 | BuffWhiteFrame | 2 | ✓ | ● `[E/X] Visual(WhiteFrame)` | |
| 20001 | BuffSkyProtect | 4 | ○ | ● 标记 | |
| 20002 | BuffDisableArt | 4 | ✗ | ◐ `[E/X] SkillMod(DisableArtifact, Slots p[])` | X5 |
| 20003 | BuffDisableSlots | 3 | ✗ | ● `[E/X] SkillMod(DisableSlot, Slots targets[])` | 操作码经 skill_slot_code 降为 SkillEntryKey（§5.6.1） |
| 21001 | BuffChangeRoleAcitonScaleTime | 1 | ✗ | ● `[EB/XN] Stat(ActionScale, p1)` | 由动作片段进入/退出触发 |
| 21002 | BuffSealSkill | 7 | ✗ | ◐ `[E/X] Choice(均匀三选一){DisableArtifact(随机 1..2) / DisableSlot(随机取 p[] 之一) / DisableSlot{8,9}}` | X3 技能分支已实现：用仿真 RNG 选分支与单个目标，分支存在实例、目标存在按实例撤销的 mods 中；神器分支仍为空操作（X5） |
| 21003 | BuffSummonDummy | 3 | ✗ | ◐ `[E/X] Stat(AvoidHurt,p1) HpLock(上限×p2) Ability(bindSpecialAbilityId)` + `SummonLink` | 被链接的召唤物死亡时提前撤销并广播；X4 |
| 21004 | BuffDummyDeathRattle | 2 | ✗ | ◐ `[E/X] OnSummonDeath(ability=p1) → Apply(p2)` | X4 |
| −1 | （非法 ruleId） | 2 | — | ✖ 转换器报错（buff id 22120、22130） | 修表或删行 |

### 5.9 需要扩展或决策的项

| 编号 | 扩展 | 涉及规则 | 提案 |
|---|---|---|---|
| X1 | 计数寄存器 | 401、7001、7003 | 解释器为每次 op 列表执行提供寄存器 r0；`Remove` 与新增的 `Count{by, key, stackCmp}` 写入 r0；ValueExpr `Reg(p)` 读取。只在同一 op 列表内有效，不入快照 |
| X2 | 状态计时监视器 | 500 | S4d 使用既有三类 Valid/未完成秒数，反射顺序不变；匹配 Start 开启并保留秒数，匹配 End 关闭并保留，无关 Start 关闭并清零。GetUp 对应 GetUp，Hit/HitSwitch 对应 Repel，HitUp/HitDown 对应 Fly；类型化转移顺序见 §5.3，同状态不触发，迟到准入不补 Start。仅在 §5.2 门控内累积；达到 op.value 后先清有效位/秒数并置粘性清理归属，再挂子 Buff、用全新中性上下文发 Ability-only 类别脉冲，不按 op.i1 过滤能力键，停留原状态不重触发；X 按归属撤销 |
| X3 | 随机分支 | 21002（104 的加权选择已包含在 `Apply.pick`） | `Choice{weights[], branches[Op[]]}`，激活时用 `rng::draw(Choice)` 选定并把分支下标存进实例，撤销时只撤销该分支 |
| X4 | 召唤物链接 | 21003、21004 | `SummonComponent` 记录来源能力 id；DeathSystem 处理召唤物死亡时对主人同步触发 `SummonDied{abilityId}`；`SummonLink` 收到时提前失活；`OnSummonDeath` 是以它为触发点的脉冲 |
| X5 | 神器（武装技能）系统 | 5001、9001、10003、20002、21002 第一分支；另有 BeforeArtifactSkill 脉冲 252 行、ArtifactJudge 条件 282 行、DamageHurt3 79 行 | 本地 PvE 两槽施放已实现：ArtifactSystem 消费 Artifact1/2，先 Before 再 After，上下文带元数据标识与槽位；条件 232/233 已降为 Active 按事件匹配。5001/9001/10003/20002/21002 第一分支与 DamageHurt3 仍为空作用；ArtifactButton 表现层与 PVP 仍在范围外（§11 Q6） |
| — | 伤害转移 `Redirect` | 5080、5090 | 若实现：作为扣血入口在护盾之前的一个阶段（按参照类里的公式扣 EP/TP 代替 HP）。参照工程从未生效，建议先不实现、转换报告标出 |
| — | 吸血时机 | 5020 | 建议命中当帧立即回血（不依赖表现），或固定延迟 N 帧（`ScheduledActions`） |

### 5.10 特殊能力并入

`special_ability`（854 行）复用触发点与 op 解释器（P-6），条件只接受独立命名空间 −1/1/2/3。转换器把每行降级为 `AbilityDef`：触发点（event）+ 谓词（condition/condition_value）+ 概率 + CD（含 PVP）+ 周期 + 结束方式（0 不结束 / 1 倒计时）+ op（`SpawnEffect(effect_id, effect_id_type)`、`Apply(bind_buff_id)`）。实例存放在 `AbilityListComponent`。v27 前置阶段惰性引入的反射表示现承载以下 S4e 限定行为，版本、字段及配置归档均未再变：

- 准入先处理 PvP 禁用/一次替换，再查 id；只有新实例执行 INIT，且先于所传绑定，nil 刷新保留绑定及历史。事件先查 membership 再留存 target，然后恰抽一次 AbilityProb（0/100也抽），再过 CD、Ability 条件、含技能信息时的绑定检查与同规则 active 优先级；高者 stop 低者，低者中止，相等共存。周期须含 TIME，每更新只减一个 interval；死亡门控明确用 canonical `Health.dead`，不复刻渲染耦合的前次死亡缓存。
- Type1 根放在 holder；type2 不创建；type3-other 以保留目标的 transform 放置、战斗 owner 仍为 holder。type3-self 不创建且 CD 清零；缺失/失效世代目标不创建且保留完整 CD。死亡但尚存的 transform 可用，复用槽的新实体不能替代旧目标。
- `rootEffects` 是唯一有序实体化根归属/历史，保留失效世代；排队 `AbilityRef{holder,serial}` 只负责登记投递。Spawn flush 每次先从实际有序队列取走一个值，再实体化；根在首个可重入出生回调前登记，回调后复查归属，已停止的根不继续出生工作。无 activation epoch、第二份 live 索引或历史剪枝。
- Stop 在回调前提交 inactive 并取消匹配待生工作，捕获根/载荷/调用目标后清理，只销毁捕获根并禁止其后继，按 stop 调用目标移除配置 Buff；保留根历史，回调中新建工作不被旧清理抹掉。Disposal 取消待生工作、销毁捕获根但保留普通后继策略及配置 Buff；自然 spine 超时只失活/复位独立时钟。恢复仅限 active、剩余 CD≤0、所选配置 CD==-1 且 interval==-1；任一已记根缺失便先放弃整个旧历史及其待生登记，再按保留目标重建，尚存旧根独立存在，只有 pending 不算已实体化根丢失。
- 直接能力根标为 Capability；后继及新建/复用命中特效只继承类别，不继承原根归属。只有实际攻击方 hit-ended 分派设置并恢复 holder `hitCritical`，覆盖 Buff AfterHit 与同步嵌套 INIT；Capability 只抑制 Ability AfterHit。BeforeHit、受击方事件、手工 critical 上下文与延迟出生不伪造此作用域。能力 Apply 仅走实体路由1/4/5/6/7/9，每个接收者使用全新中性准入，保留既有默认施加者归一；普通 Buff Apply/暴击规则独立。
- 未支持的 Ability 条件码及带条件的正周期在转换器报错，不回退通用 Buff 条件。当前854行的 spineId/spineInterval 均为−1、58条正周期均无条件；正 spine 超时仍属合成配置验证。合成授予、RoleGroup/ECS 遍历与挂起顺序、Command 通配和触发范围限制仍在，不宣称自然可达或原 Lua 查询/出生时序等价；S5 死亡/HP/命中特效顺序与物理房间/视图后续处理。S4e 初次实施 Oracle1/3 已 CLOSED APPROVE WITH LIMITS，交接后停在 S5a 前。

实现注记（S2 降级，与上文不一致的地方）：

- `BuffDef` / `AbilityDef` 的查找键是 `id`（`KeyById`）。Op、ValueExpr、Predicate 是带 kind 的扁平结构；`Choice` 的分支放在 `BuffDef::choicePool`，不递归嵌套 op。
- 取值补了四式，都只服务既有规则：`CurMul`（2010 激活时 `hp×p`）、`HpMaxAdjust`（2010 退出时 `hp/(1+p)−hp`）、`RegOfMax`（401 的 `上限×r0×p`）、`MaxTimes`（1101 的 `上限×TypeCount`）。`ComboTable` 另有偏置，5110 为 −1。
- 特殊能力的事件编号与 Buff 触发点不是同一套。降级时映射为 `TriggerPoint`：1–8 对应施法/命中/受击/狂暴，9–14 为 `AbilityTime`、`InitAbility`、`GetUp`、`HitRepel`、`HitFly`、`ArtifactButton`（60 起）。能力条件 1/2/3 分别是暴击、连击评价、狂暴，不复用同号的 Buff 条件。
- 神器、晶体、可控特效（`effect.control=1`）的 op 保留原 kind，`OpEffect` 标成空作用，整行记为 noop 并写入 `lower_report.txt`。规则 2002、5080、5090 与非法 ruleId（22120、22130）记为 unsupported，不写有效 op，不因此让打包失败。

---

## 6. 技能时间轴、角色状态机、命中、位移、特效与召唤

### 6.1 技能与施法

`SkillDef`（由 `skill.lua` 降级）：

| 字段 | 来源 | 说明 |
|---|---|---|
| `sequences[dir][]` | `actionIds[toward][i]` | 每个方向列是一串动作片段 id（2082 行 1 列、111 行 2 列、59 行 5 列） |
| `next` | `nextSkill` | 连段下一步 |
| `cdMs` / `pvpCdMs` / `charges` | `cd` / `pvpCd` / `cdCount` | 次数制只有 5 行用 2 |
| `cost{mp, ep, crystal, rage}` | 同名字段 | |
| `sorder` / `sorderControl` | `sorder` / `sorderControlType` | 打断优先级与无视优先级的位掩码 |
| `aiGate` | `skillAiId` | SkillAi 闸门配置 |
| `releaseSequences` / `pressTimeMs` | `upActionIds` / `pressTime` | 保留松开动作与时间数据；是否 HoldRelease 由 `skill_leaf.castMode` 决定，运行时按发起键松开切段 |

条目键与技能簿：职业角色由 `skill::rules::buildSkillBook(World&, Entity, const PlayerSetup&)` 构建（装配先经 `loadout::validate`）。`loadoutEntries` 依次给出职业链已学固定动作、按 `hotbar_slot` 顺序的装配条目、不在栏上的已学指令条目。`SkillBookComponent::entries` 保存 `conf/SkillEntryKey.h` 定义的 `SkillEntryKey{kind, value}`；运行时下标单独由 `SkillRuntime::slot` 保存，取消规则仍比较条目下标与 sorder。被动条目不进技能簿，出生接入 `passiveBuffIds`。指令候选和匹配规则见 §3.5。

| `SkillEntryKind` | `value` 的含义 | 摘要 / 调试名 |
|---|---|---|
| `BasicAction` | `EnumBasicAction`：Attack / Sprint / Dodge / Crazy | `basic:attack` / `basic:sprint` / `basic:dodge` / `basic:crazy` |
| `Hotbar` | `HotbarSlotId` | `hotbar:N` |
| `Command` | 栏外已学指令的 leaf id | `command:<leafId>` |
| `Monster` | 怪物普通技能的配置零基下标 | `monster:N` |
| `MonsterSpecial` | `EnumMonsterSpecialSkill`：Wake / Backup / Idle | `monster:wake` / `monster:backup` / `monster:idle` |

`SkillRuntime` 保留来源 `leafId`（next 链和狂暴变体继承）、link（同条目链序号，从 1 起）和 mode（同链模式号）。`skill_leaf.baseSkill` 为 bool，当前九个 true 叶子是 10050/10060/10070、20050/20060/20070、40050/40060/40070；基础技能冷却归属随来源叶子，不随装配位置。`skill_leaf.castWhileHit` 为 bool，当前所有叶子均 false；施法可用性与受击 FSM 共用 `canCastWhileHit` 许可，装配第 9 栏不自动破招。

施法入口分为 `queryCastAvailability(const World&, entity, skillIndex, CastSource) -> CastAvailability`、`prepareCast(...) -> optional<PreparedCast>`、`commitCast(..., const PreparedCast&)`。查询只读世界，不触发 Buff、不抽 RNG、不扣减次数、不设置检查冷却；准备先排除无效/狂暴重复/PVP 禁止条目，再触发 `BeforePrepareSkill` 并重查全部条件，仅 AI 准备阶段设置 SkillAi 检查冷却、抽概率并扣减可用次数；提交负责开始或缓存/切招。`CastSource{PlayerKey, AiDirect, Command}` 区分释放来源，只有 `AiDirect` 检查 SkillAi。AI 在选择阶段逐项准备，全部失败时同帧继续移动；`SkillRequestSystem` 仅提交首个已准备请求，见 §7。

`SkillRequestSystem`（4.1）每个玩家按键意图的处理顺序：

1. `resolveKeyPress`：Released 只处理 HoldRelease；Pressed 先试指令，成功即结束本次解释；Held 不匹配指令。未命中或全部候选不可施放时走键本义（Skill 无动作）。
2. `inputEntryKey` 统一把 Attack/Jump/Dodge/Crazy 映射为 BasicAction Attack/Sprint/Dodge/Crazy，把 Hotbar1..12 映射为 Hotbar 条目；跑动或冲刺连段中 Attack 转 BasicAction Sprint。`resolveCastSkill` 纯解析条目内的连段；`queryCastAvailability` / `prepareCast` 共用条目检查，拒绝重复狂暴与来源叶子的 PVP 禁用。
3. 不在 Attack 时清理残留施法。
4. `resolveCastSkill`：同条目保留当前 link/mode/step；单次技能或次数用尽时推进 step，链末则 `++link`、step=1、mode=1；不同条目从 link/mode/step=1 开始查找。
5. `prepareCast` 触发 BeforePrepareSkill 后调用纯 `queryCastAvailability`：玩家技能在受击族（含起身，`isTobeHit`）须有来源叶子的 `castWhileHit` 许可，带许可条目还须处于 `isCanBreak` 状态；沉默/不可控（`!canControl()`）不可；条目被禁用（`SkillMod::DisableSlot` 的类型化目标匹配）不可；冷却中（`releaseCount==0` 且 `cd>0`）不可；MP/EP 不足不可；BasicAction Crazy 在狂暴中无效。晶体消耗首批不拦、不扣（no-op）。PlayerKey/Command 不走 SkillAi；AiDirect 的 load_cd → 次数 → check_cd → 组合条件由纯查询检查，概率与状态消耗留在准备阶段。
6. `commitCast`：没有当前施法 → 立即 `beginCast`；`allowInterrupt` 且 `isPriority` → 置 `nextSkill` 并 `switched = true`；否则缓存为 `nextSkill`（同条目 BasicAction Dodge 直接拒绝，其他条目切闪避走缓存）。

施法的开始与结束是 Attack 状态的进入/退出动作（4.2），由 `skill::rules` 完成：

| 动作 | 内容 |
|---|---|
| `beginCast` | 新一招首段（step=1）触发 BeforeNextSkill；开始 CD（`cdMs = pvp ? pvpCdMs : cdMs` × 修正）；次数 −1；step=1 时同槽同链异模式同步次数与 CD；link/step>1 时给该槽 link=1 的技能追加 CD；扣费（MP×消耗倍率、EP，狂暴中不扣 MP/EP；晶体不扣）；触发 UseTp/UseEp/SkillColdStart；按摇杆选方向列（首批取第 0 列，方向列有意未做）；处理技能组/技能变化（有意未做）；触发 BeforeCastSkill；启动 `ActionTimelineComponent` |
| `endCast` | 触发 AfterCastSkill（末段再触发 AfterNextSkill）；若当前施法仍是本技能，切换到缓存的下一招 |
| `forceInterrupt` | 清空当前与缓存施法，本技能 `autoRelease=0` 的特效立即 `DespawningComponent`（R5）；片段退出动作（移除片段 Buff、AfterRoleSkillAction）在下一次未暂停的帧执行 |

### 6.2 时间轴格式

`ClipDef` 由 `action`（角色片段，5855 行）与 `action_effect`（特效片段，14307 行）降级而来，两者共用一种格式：

```text
ClipDef
  id、motion（动作名/索引）、rate（aciton_scale_time）、loops（1、N、小数、−1=无限）、tailDelayMs（action_delay_time）
  displacementId
  displacementPolicy { wall: Pass | StopAtWall | EndClip, floor: Default | EndClip, endOnBrake }
  control { mode: None | SteerAtEnter(1) | FreeMove(0, velocity) | TurnOnly(2) | MoveNoTurn(3) }
  placement { posType, relativePos, orientation }   进入时瞬移（8 行）
  cancel { normalFrame, extraFrame }                 −1 表示没有窗口
  clipBuffs[]                                        进入时准入，退出时移除（3813 个动作配置了）
  cues[]                                             按 frame 升序，同帧 SpawnEffect 按 effectId 升序（其余保持声明顺序）
```

| Cue | 参数 | 来源字段 |
|---|---|---|
| `SpawnEffect` | effectId、用自定义方向 | `effect_ids` / `effect_frames`、`extend_role_vec` / `custom_vec` |
| `CameraShake` | cameraId | `camera_id` / `camera_frame` |
| `Sound` | ids | `sound_id`（第 0 帧） |
| `Ghost` / `Tips` / `Dialog` / `NameShow` | 开关或 id | `ghost`、`tips_show`、`dialog_show`、`name_show` |
| `DisplaySpine` | 分组、帧数 | `display_spine_ids` / `display_spine_frame`（3 行） |
| `TimeStop` | 目标(0 敌方 / 1 自己+敌方 / 2 同 1 且时长取演出帧数)、时长、复位时间 | `static_*`（112 行，全部为 2）→ 写 `PauseComponent.staticMs`（只作用于角色，敌方必中，含自己时自己也中） |
| `Transform` | 目标角色 id、type | `transform_*`（44 行，§6.9）→ `TransformRequest` |
| `Summon` | 角色 id、寿命 ms | 特效片段的 `summon_*`（220 行）→ `SpawnRequest(Role)` + `SummonComponent` |
| `HitSound` | 按受击者 `sound_type` 选音效 | 特效片段的 `sound_id2`（命中时由 Combat 读取） |

时间：片段时间 `clipMs += dtMs × rate × ActionScale`（暂停时不推进；特效使用释放者的 ActionScale）；cue 在 `clipMs ≥ frame × kLogicDtMs` 时触发，每次片段运行只触发一次（`ActionTimelineComponent.nextCue` 游标），同帧多个 SpawnEffect 按 effectId 升序发出。这与参照工程“`fTime ≥ fInterval × N`”等价。

Ghost 是片段生命周期例外：角色和特效的类型化当前片段含 Ghost cue 即在 `enterClip` 立即开始，零值 cue 同样有效，不等待首帧推进；`exitClip` 停止。开始/停止事件继续供诊断使用，渲染开关从当前视图事实协调（§8.4），不由事件历史锁存。

片段进入/退出：`enterClip` 把片段的落地/撞墙/刹停策略写进 `DisplacementComponent.m_{floorPolicy, wallPolicy, endOnBrake}`，SteerAtEnter 先按摇杆转向再设位移，随后准入片段 Buff、触发 BeforeRoleSkillAction；`exitClip` 清策略与片段 Buff，并回收主人 `autoRelease = 0` 的特效（对齐旧实现动作结束清特效），空中退出只清速度、开默认重力等落地。

片段结束：读到 `MotionStateComponent.completedLoops ≥ loops`（上一帧写入，R10）后开始尾延时，结束后进入下一个片段或结束施法；`loops = −1` 由位移刹停（`endOnBrake`）或落地策略结束；`obstruct = 1` 撞墙结束并记录阻挡。落地/刹停/撞墙的 EndClip 由 `DisplacementComponent` 事件位在 P5 当帧写入、时间轴下一帧消费（R11）。

特效最后一个片段因撞墙 EndClip 结束时，先保留结束原因，再执行退出清理；该原因禁止生成后继特效。非末片段与其他结束策略仍按各自生命周期推进。变身 cue 的源为实际旧实体，目标参数为本次新实体句柄；表现层读取该事实，不按角色配置重建替换关系。

### 6.3 取消窗口（数据化）

| 窗口 | 条件 | 结果 |
|---|---|---|
| 普通窗口 `normalFrame` | 片段时间到达该帧（−1 永不开启；数据中 5002 个动作为 −1） | 由 TimelineSystem 置 `allowInterrupt = true`；有缓存下一招且 `canCancel(next, cur, false)`（同槽，或异槽且 `isPriority`）→ 置 `SkillCastComponent.switch`，下一帧 FSM 在 Attack 内 `endCast(deferNext = true)` 结束旧施法、开始新施法；否则若 `nextRun` → 结束施法交给 FSM 转入跑动 |
| 至尊窗口 `extraFrame` | 片段时间到达该帧 | `allowExtraInterrupt = true`；异槽下一招满足 `isSuperPriority`（`sorderControl` 含 1 且普通窗已开，或含 2 且至尊窗已开），或同槽下一招含控制 2 → 置 `switch` 切招，无视 sorder（挣脱、闪避靠这条） |

`isPriority(next, cur)`：任一方 `sorder = −1`，或 `next.sorder ≥ cur.sorder`。判定函数在 `skill::rules::canCancel`（普通窗）与 `isSuperPriority`（至尊窗，同槽还需 `next != cur` 且 `sorderControl` 含 2），窗口数值只来自配置。

### 6.4 角色状态机（P-3）

`RoleStateComponent.state` 取值：`Idle, Walk, Run, Patrol, Chase, Alert, Finding, Jostled, Attack, Hit, HitSwitch, HitUp, HitDown, HitFloor, GetUp, Wake, Death, Revive, Puppet`。旧位掩码由 `role::statusBits(state)` 派生（例：Run → `Run|Idle`，Hit → `Idle|Hit`），供 SkillAi 的 `opp_status/self_status` 与 Buff 条件使用，取值与旧实现逐一一致。

`RoleFsmSystem` 是唯一的转移者。每帧对未暂停、未休眠的角色按优先级（R14）取第一条成立的转移：

| 优先级 | 来源 | 转移 |
|---|---|---|
| 1 | `HealthComponent.dead` 或死亡请求 | 非受击族 → Death；受击族在自然出口转入（§6.5） |
| 2 | 复活请求（导演置 `reviveRequested`） | Death → Revive → Idle |
| 3 | `HitStateComponent` 待处理受击请求 | 非受击族 → Hit（已在 Combat 打断施法）；受击族 → 追击规则（§6.5） |
| 4 | 受击族自然推进 | §6.5 |
| 5 | 挣脱：可挣脱状态下开始了来源叶子 `castWhileHit=true` 的施法 | → Attack（清位移与硬直） |
| 6 | `SkillCastComponent` 有当前施法 | Idle/移动 → Attack；Attack 内切招 → 退出旧施法、进入新施法 |
| 7 | 施法结束（TimelineSystem 同帧经 `role::rules::exitAttack`，见 `sim/role/RoleFsmRules.*`） | Attack → Idle（有移动意图且 `nextRun` → Run） |
| 8 | 传送门推开 | → Jostled |
| 9 | 移动意图（仅从 Idle/移动状态） | → Run / Walk / Patrol / Chase / Alert / Finding；停止意图 → Idle |

进入/退出动作：

| 状态 | 进入 | 退出 |
|---|---|---|
| Attack | `skill::rules::beginCast` | `skill::rules::endCast` |
| Hit 族 | 播放动作；启动受击位移；触发 BehaviorStateStart | 触发 BehaviorStateEnd |
| GetUp | 英雄：`buff::rules::grantHitProtect(GetUp)` 挂起身保护标记与白框（Buff 由 `BuffDef::hitProtectRole` 指定） | — |
| Wake | 英雄：挂 Buff 201（无敌）；恢复浮空值；重置受击保护 | — |
| Death | 死亡位移、清技能、通知变身组；死亡动作结束后 Despawn。位移按进入路径决定：HitSwitch/HitFloor 进死亡不套 `deathDisplacementId` | — |
| Idle / 移动 | 播放 stand / walk / run | — |

实现约定（S1 后补充）：
- 所有转移经 FSM 内唯一的 `transition()`：写 `state/prev/stateMs` 并发 `StateEvent`。每个状态一组 `enterXxx/updateXxx` 函数，不写成内联 if 链。其他系统只写请求位（`HitStateComponent` 待处理受击、`deathRequested`、`puppetRequested` 等），EntityFactory 只做初始化。
- 进入/退出动作本身是同步规则链（§4.6），受同样约束。
- Combat 在 P8 写受击请求，FSM 在下一帧 P4 才转移，比旧实现晚一帧；在 ±1 帧容差内，接受为设计差异，不列入 `known_deviations`。动画完成位同理：FSM 读上一帧 P6 的完成位（R10），HitSwitch 等“动画结束即转移”的状态因此也可能晚一帧。

S4 补充（以代码为准）：

- 受击族 `Hit/HitSwitch/HitUp/HitDown/HitFloor/GetUp/Wake` 已实现（转移表见 §6.5）。
- 英雄死亡不销毁实体：英雄停在 `Death`，交 RoomDirectorSystem 判复活（`reviveRequested` → Death→Revive→Idle）或失败；只有召唤物/怪物死亡动作结束后才 Despawn。
- 施法结束回 Idle/Run 由 TimelineSystem 在同帧检测片段放完并调用 `role::rules::exitAttack`（`sim/role/RoleFsmRules.*`），不是 FSM 自己读完成位。
- `hitType == −1`（无受击）：只计命中、播受击特效，不结算伤害/受击/顿帧/怒气（§6.6 第 6 步门控）。

### 6.5 受击状态机

输入均为上一帧的结果：动画完成位、位移事件位（brake/air/lie/floor）、硬直计时、浮空值是否耗尽、新的受击请求、死亡标志。`hitType`：0 击退、1 击倒、2 击飞、−1 无受击（只计命中/播受击特效，不结算伤害/受击/顿帧/怒气）。

| 当前 | 条件 | 下一状态 / 动作 |
|---|---|---|
| Hit | 追击：地面、type 0 | 重播 Hit |
| Hit | 追击：空中、type 0 | 使用 `air_displacement_id` |
| Hit | 追击：type 1/2 | HitUp |
| Hit | 位移 air（y>0 且下落）且动画未完 | HitDown |
| Hit | type∈{1,2}、动画完、角色 `hit_displacement_id = −1` | HitUp |
| Hit | 动画完、位移 brake、计时 ≥ 硬直 | HitSwitch |
| HitSwitch | 动画完 | Idle（已死 → Death） |
| HitSwitch | 新命中 | Hit |
| HitUp | 位移 air/lie 且动画完 | HitDown |
| HitUp | 追击：type 0 → air 位移；type 1 → HitDown；type≠1 → 扣浮空值 | — |
| HitDown | 位移 lie 且动画完 | HitFloor |
| HitDown | 追击：type 0/2 且浮空值未耗尽 | HitUp |
| HitFloor | 动画完且位移 brake/lie 后开始计时，计时 ≥ 硬直 | GetUp（已死 → Death） |
| HitFloor | 追击：type 1 → HitDown；type 0/2 且浮空值未耗尽 → HitUp（都重设硬直） | — |
| GetUp | 动画完 | Wake（已死 → Death） |
| Wake | 立即 | Idle |
| 任一受击态或 Attack | 英雄受击保护已触发 | HitDown |

数值规则（移植自旧实现 `HitStates`）：硬直 = `stiff_time × (1 + AddFloorTime)`，角色 `hit_stiff_time ≠ −1` 时覆盖；浮空值耗尽后每次读取硬直递减 `fatigue × 受击计数`；扣浮空值后每次受击 `vy −= weight × 受击计数`。浮空值耗尽时落地策略改为“停止不反弹”：HitReactionSystem 在 P4 写 `DisplacementComponent::noFloorBounce`，DisplacementSystem 在 P5 当帧读取生效。

### 6.6 命中微管线

CombatSystem 对每个 `ContactEvent`（Began/Continue，特效 → 角色）依次执行；任一步“结束”则处理下一个接触：

| 步 | 内容 | 随机 / 同步触发 |
|---|---|---|
| 1 | 门控：特效与目标未 `DespawningComponent`、主人存在、目标可受击（未死或允许鞭尸、`beHitEnabled`）；`hit_target` 与阵营（敌 / 友 / 双方 / 友方也命中）；命中间隔与次数；`hit_interval = −1` 时按目标去重并限制目标数；`hit_condition`（不打倒地 / 不打浮空）；GetUp、Wake 无敌窗口 | — |
| 2 | 更新 `HitTrackerComponent`（次数 +1、记录目标） | — |
| 3 | 目标无敌且非必中且 `hit_extra_control[1] = 0` → 若在闪避技能中则 Evade；结束 | 触发 EvadeSuccess |
| 4 | 目标正在放 BasicAction Dodge（独立于无敌门）→ Evade；结束 | 触发 EvadeSuccess |
| 5 | 属性闪避（非必中）：`rate = clamp((dodge + AddDodge − hit − AddHit)/100, 0, 0.5)` | 抽样 Dodge；成功触发 AttackMiss，结束 |
| 6 | 受击方 BeforeToBeHit；`hit_type = −1` → 不进入伤害阶段（仍生成受击特效） | 触发 BeforeToBeHit |
| 7 | 攻击方 BeforeHit 与命中类能力 | 触发 BeforeHit |
| 8 | 伤害公式（移植旧实现 `Damage.h`）：攻防类型 → PVP 攻防缩放 → `standHurt × atk/(atk+def) × hurt_rate × (1+addition)` → 暴击 → `(1+AddHurt)(1−AvoidHurt)` → 神器/能力来源 ×`(1+AddArtifactHit)` → 浮动 → 下限 0、取整 | 抽样 Crit、Float |
| 9 | 扣血（`health::rules`）：伤害许可 `hit_restrain` → 护盾（消耗倍率、层数，破裂触发 ShieldClean）→ 锁血 → 写 hp；hp≤0 → BeforeDeath → 仍死亡则 `dead` 与 `DeathRequest`（R6） | 触发 ShieldClean / BeforeDeath / HpChange |
| 10 | 受击反应：霸体 → 只做受击保护（落地且已死 → 死亡请求）；否则写顿帧（攻击者、特效覆盖写；受击者经延迟写入，R13）、受击者朝向攻击来源、硬直；已在受击族 → 写追击请求（浮空值耗尽时受击计数 +1）；已死 → 死亡请求；否则 `forceInterrupt` + 受击请求 | — |
| 11 | 受击命中数（autoRelease 2/3）回收不在本步，改在 P4 特效遍末尾统一执行 | — |
| 12 | 受击方 AfterToBeHit（伤害数字、受击回 EP、能力）；攻击方 AfterHit（命中回 EP，Boss ×1.5；连击经验 `combo_exp × ComboExpScale`） | 触发 AfterToBeHit / AfterHit |
| 13 | 特效 `debuff_id` 给目标（目标不在闪避时），同步准入 | — |
| 14 | 受击特效 `hit_effect_ids` → `SpawnRequest`（同目标身上已有同 id 则复用） | — |
| 15 | 发出 `HitEvent`、`CueEvent`（按受击者 `sound_type` 选音效） | — |

友方接触（`hit_target` 为友方类）：`buff_id`（打到自己）/ `buff_all_id`（打到队友）同步准入，并对友方触发 BeforeHit/AfterHit 与 `specialability_id`/`specialability_all_id`。障碍物与水晶各走 ObstacleSystem / 水晶一次性命中逻辑。

### 6.7 位移

`DisplacementDef` 直接沿用 `displacement.lua`（已是干净的表）。`DisplacementSystem` 逐字移植旧实现 `DisplacementComponent.cpp` 的积分（x/z 梯形积分、加速段、`velocity_time = −1` 持续、y 轴重力、z 乘 ZRATE 0.55、反弹阈值、撞墙按位移大的轴先检测、追踪位移），差别只有两点：

1. 回调改数据：片段进入时 `enterClip` 把 `DisplacementComponent.m_{floorPolicy, wallPolicy, endOnBrake}` 写成片段的位移策略，系统按策略当帧处理（R11）：

| 事件 | 默认处理 | 策略选项 |
|---|---|---|
| brake（三轴速度归零） | — | `endOnBrake`：结束片段（loops = −1 的动作） |
| air（y>0 且开始下落） | — | 只置事件位 |
| floor（落地且下落速度大于阈值、可反弹） | 反弹 `vy = −vy × bounces` | `floorPolicy ≠ Default`（EndClip/Stop）：清速度不反弹 |
| lie（落地静止） | 清速度、y 置 0 | `EndClip` |
| wall（左/右/上/下边界） | 贴墙 | `Pass`（obstruct 0：跳过地图边界钳制且不置 `wall`，弹道可飞出可行走区域）、`StopAtWall`（−1）、`EndClip`（1，并记录阻挡） |

   落地/刹停/撞墙的 EndClip 由事件位当帧写入、时间轴下一帧消费（R11）。片段退出（`exitClip`）清策略；空中退出只清速度、开默认重力，保留活动曲线等落地再发 `disp-`（避免 y>0 时提前结束）。

2. 移速倍率由 `StatsComponent(MoveScaleX/Z)` 与 `canMove()` 派生；不能移动时只影响 x/z，y 照常下落。

位移控制（片段 `control`，由 TimelineSystem 在片段进行时写控制速度/朝向）：FreeMove 用 `control_velocity` 按摇杆写控制速度（此时片段不应配置位移）；TurnOnly 只改朝向；MoveNoTurn 可移动不改朝向；SteerAtEnter 在片段进入时按摇杆设方向与朝向（先于设位移，使曲线按新朝向积分）。Locomotion 在 Idle 态只清水平速度、保留 y 交给重力，避免每帧抹掉落地速度。

### 6.8 特效实体

`EffectDef`（由 `effect.lua` 降级，14495 行）：

| 字段组 | 内容 |
|---|---|
| 片段 | `clips[]`（`action_ids`，几乎都是 1 个） |
| 放置 | `position_type`、`relative_position`、`effect_oriebtation_X/Z`、生成时的自定义方向 |
| 跟随 | `follow`：0 不跟随、1 跟随主人、2 跟随目标（`FollowComponent` 组件） |
| 寿命 `LifetimeComponent` | `auto_release`：0 = 动作片段退出时销毁；1 = 自身片段放完销毁，主人销毁时一并销毁；2/3 = 命中目标数达到 `hit_counts` 后销毁（在特效遍末尾回收，命中写进 `hitTargets` 的下一帧；2 关闭后继、3 保留后继） |
| 命中 | `hit_id` → `HitDef`（由 `skill_hit.lua` 降级）、`hit_target`、`hit_extra_control`、`energy`、`combo_exp` |
| 命中附带 | `buff_id` / `buff_all_id` / `debuff_id`、`specialability_id` / `_all_id`、`hit_effect_ids` |
| 后继 | `next_effect_id`（4893 行使用） |
| 体积 | `radius`（行走/贴墙，不参与命中）、`depth`（3D 命中深度全长，降级 `2 * radius`） |
| 其他 | `control = 1` 可控特效（62 行，玩家输入改由特效接收）——首批范围外，按需实现 |

`HitDef`：反应（type、三种位移、硬直、浮空值）、顿帧（时长、作用于攻击者/特效、受击者延迟）、门控（间隔、次数、必中、命中条件）、伤害（攻防类型、PVE/PVP 倍率）。

特效生命周期：`SpawnRequest`（带生成时已解析的位置/朝向/向量）→ SpawnFlushSystem → 角色时间轴出生的特效本帧即跑特效遍/位移/动画（不再 deferAdvance；后继/受击/生命周期特效在特效遍之后才实体化，首次推进自然落在下一帧，见 R3）→ 片段放完 / 命中数达标 / 主人消失 → 打 `DespawningComponent` + `DespawnRequest`；后继特效不改在片段结束生成，由 DespawnSystem（P9）按 `next` 且非撞墙 EndClip 时派生 → 帧尾回收。

### 6.9 召唤与攻击变身

**召唤**：特效片段的 `Summon` cue → `SpawnRequest(kind = Role)`，新角色带 `SummonComponent{owner, root, remainingMs}`，阵营/等级与主人相同，`aiDifficulty` 原样继承主人（含 0），出生前按 `attribute_rate` 继承主人属性、继承 `inherit` 含 1 的 Buff，开启 AI。正寿命到期由 VitalsTick 调用 `health::rules::expireSummon`：写入负 `remainingMs` 哨兵、绕过减伤/锁血/BeforeDeath 并提请死亡；普通 Cost/死亡、Boss 门控与顿帧语义保持。标准伤害递归取最终主人（`root`）。

**攻击变身**（旧实现未实现，按参照工程实现；数据 44 行，41 行 type 0；列为最小实现）：

| 步骤 | 内容 |
|---|---|
| 触发 | 片段时间到达 `transform_frame`、角色未死、本次片段未触发过 → `TransformRequest{entity, transform_id, type}` |
| 生成 | TransformSystem 建 `transform_id` 对应角色（同阵营、同等级、同 AI、继承掉落与房间血量系数），出生阶段 Lifecycle（下一帧行动） |
| 继承 | 位置、起点、朝向、向量；type 0 时生命上限与当前生命继承；`inherit` 含 2 的 Buff 继承（`life::rules::inheritBuffs`） |
| 旧形态 | 加 `InactiveComponent`（不参与任何系统、不可被选为目标），从 `PlayerSlots`/AI 目标中替换为新形态 |
| 链接 | 所有形态共享 `TransformLinkComponent`；活跃形态死亡 → 其余形态同时死亡（死亡同步）；任一形态被销毁 → 其余形态同时销毁（DespawnSystem 对组内成员级联） |
| 表现 | `SpawnEvent` + `CueEvent(TransformSwap)` 通知切换。表现层按当前活动实体选择目标骨架与 `motionFile`，从目标形态的 `stand` 起播。变回原角色时从变身组首个实体取回时装，快照恢复无需重放变身事件 |

参照工程在动作进入时预创建变身实体（性能优化），新 sim 在触发时创建，语义相同。最小实现有意不覆盖：技能组/变化、摇杆方向列（见 §10 S3）。

---

## 7. AI（怪物行为树 → IntentComponent）

先按出生难度从 `role.aiId` 选出 `AiDef`，再用 `AiDef.treeId` 通过 `Config::getById<AiTreeDef>` 查找 `battle_ai_tree` 中的树。多个 AI 可引用同一棵树。每个引用都必须有效，不回退到树 1。当前所有 AI 显式选择树 1，行为不变。

所有树共用遍历、条件和动作逻辑。`BehaviorTree` 借用所选只读图，每次从 `nodes[0]` 开始，无跨帧游标、逐帧堆分配或 `World` 依赖。`AgentDecision` 实现 `BehaviorContext`，负责分支准入、条件判断、进入警戒和执行动作。动作写 `IntentComponent`，不模拟玩家按键。施法由 `SkillRequestSystem` 通过唯一 `commitCast` 入口提交，移动仍走 `RoleFsmSystem` / `LocomotionSystem`。

打包时将根的直接子节点 `SubTree` 替换为目标树根的有序分支，每次展开独立分配节点 ID 和冷却槽。运行时根 `Selector` 依次尝试 1 到 32 个 `Sequence` 分支。每支依次执行条件、可选的 `EnterAlert` 和一个末尾动作。嵌套的 `Selector` / `Sequence` 仅对纯条件做短路或、与运算，沿用根分支号。`ChancePercent` 只能是分支直接子节点中的最后一个条件。引擎在 `evaluateCondition` 返回后应用一次 `negate`。`Failure` 允许同帧尝试下一支，`Success` 或 `Running` 结束本次遍历。

分支优先级取根的子节点位置。`movingRule` 和冷却槽沿用这一位置，追击更新依据 `lastAction == Chase`。计时和移动状态仍由组件保存并参与快照和哈希。每次尝试分支前重新调用 `canTry`，因为警觉技能失败仍保留警戒、刷新目标事实并解除旧移动限制。动作可能触发同步副作用，返回后须重新获取可能失效的组件引用。

| 部分 | 设计 |
|---|---|
| 组件 | `AiBrain`：警戒、上次动作、分支冷却[32]、各槽施放间隔（初值 `skill_priority_level_cd`）、仇恨计时、目标、当前移动分支的优先级。伤害记录（按首次命中排序）放在 Combat 拥有的 `HitStateComponent`，AI 只读 |
| 选目标 | 嘲讽优先（`TauntTableComponent` 最高权重，同权取最早）；未警戒取索敌范围内目标；警戒后目标失效从候选中随机重选（RNG） |
| 事实 | `gather()` 生成只读 `AiFacts`（警戒、被激怒、有目标、目标在视野、目标在追击范围外、技能就绪、上次动作、生命百分比、移动分支、是否攻击中） |
| 分支准入 | 攻击中跳过树，仍允许同条目续接。移动中仅更高优先级分支可抢占。冷却中的分支跳过，尝试末尾动作即开始该分支冷却，失败也计时 |
| 动作 → IntentComponent | `CastWakeSkill` / `CastIdleSkill` 按 `EnumMonsterSpecialSkill::Wake` / `Idle` 各写一个候选；`CastBestSkill` 将间隔已到的 Monster 条目按 `skill_priority_level` 降序、原配置索引升序排列，经 `resolveCastSkill` / 纯 `queryCastAvailability` 筛选后依次 `prepareCast`，首个成功下标写 `aiCastCandidates[0]` / count 1，全部失败 count 0 并尝试后续分支，`castSource=AiDirect`。`Chase` / `Patrol` / `Wander` 写移动意图（巡逻/游走先抽同一对 X、Z 再抽延迟，该对同时用于半径判定与目标；追击只抽延迟）；`Idle` → `Stop` |
| 施法尝试 | AI 选择阶段按候选顺序调用 `prepareCast`，失败继续下一项，首个成功者经 `completeCastSelection` 重置同优先级条目间隔。`SkillRequestSystem` 仅 `commitCast`，不得二次准备。待处理受击阻止提交时仍保留该帧已消耗的 RNG、检查冷却与次数；请求同帧消费，不能延到下一帧。Wake/Idle 无 SkillAi 配置时闸门直接通过。已有技能时按同条目续接连段：走既有 query/prepare，不调用 `completeCastSelection` |
| 开关 | `WorldSetup.aiEnabled = false` 时跳过 AiSystem |
| 验收 | 不比较决策；要求开 AI 跑完关卡无断言、无“卡住超过 N 秒”、各槽技能都有施放、怪物会追击与巡逻 |

当前不支持按角色切树、任意动作序列或脚本节点。PVP 机器人、自动战斗、走向传送门不在范围内。编辑格式与未来 ImGui 编辑器约定见[怪物 AI 配置指南](../../../AxmolFighter-Config/AI.md)。

实现偏差（S4，以代码为准）：

- **施法间隔初始化**：`ensureBrain` 在首次决策时就用 `skill_priority_level_cd`（缺省 `skill_interval`）初始化各槽施放间隔并逐帧递减；旧实现 `skillIntervalMs` 为空时从空表找不到就绪槽，`skill_priority_level_cd > 0` 时实际永不施法。
- **AI 跳过玩家实体**：AiSystem 遍历时跳过带 `playerSlot` 的角色（与旧实现 `isAi=false` 一致），玩家由输入驱动，不参与怪物 AI。
- **掉落概率用原始随机流**：房间死亡掉落概率与抛射速度直接读 `RngState.random`（`randomF`），不经过 `rng::draw`，因此不参与 `DrawPolicy`（对齐旧实现 `RoomDirector::drop`）。

---

## 8. 回滚、快照、哈希、多实例、表现接口与服务器

### 8.1 快照与哈希

`WorldSetup` 的场景身份只保留初始 `roomId` 与所选 `copyId`；`mapKey` 在 `World::init` 根据 RoomConfig/TownConfig 解析。`room::rules::enter(World&, const conf::RoomConfig&)` 不接收 copyId，也不写入 `RoomState.stageId`；关卡由纯查询 `room::rules::selectedStage(world)` 从不可变 `WorldSetup.copyId` 正向读取，HUD `BattleRoomView.stageId` 是只读别名。`copyId=0` 表示直接房间，不从 roomId 反查副本。真实副本选择通过 `DungeonSelectScreen` → `LocalBattleParams` → `LocalBattleMode` 保留 copyId；room/PVP 网络建房保持 copyId=0。本地选中角色 PvE 经 `makeSessionPlayerSetup` 使用存档正等级；显式角色、职业预热与纯网络默认仍为 1，非正等级拒绝。`validateWorldSetup` 统一校验选择的 Copy/Stage/初始 Room 引用，由世界初始化、NetCodec、Replay 与快照恢复调用；非法引用直接失败。此处记录 WorldSetup 移除 `mapKey`/`stageId` 时的历史版本：快照升至 19、`.mgrp` 升至 v13。历史阶段快照为 28、回放为 v21（v28 追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`；S4e Ability 表示最初惰性引入，现承载 §5.10 的限定运行规则；此前26/19 为既有 BuffList 的两个 S4c 回调归属槽及限定实现，v25/v18 为 F2a 历史；setup 封套保持 2，不是完成的 P3），版本沿革见下表；NetCodec 的 setup bytes 使用魔数 + 版本 2 + WorldSetup 的封套，protobuf 仅追加 `BattlePlayerSpec.click_run_mode=12`。

| 项 | 规则 |
|---|---|
| 快照内容 | `World::serialize`：版本号（`kWorldSnapshotVersion`）+ `WorldSetup` + 初始化标志 + `ECSManager::serialize()`（实体、按登记顺序的组件池、单例） |
| 不入快照 | `DrawPolicy`、外部追踪输出、进程级只读缓存（Config、avatar 资源）、规则库的临时寄存器；客户端事件交付批次与短闪计时包络不属于 sim |
| 队列 | 进入快照/hash；请求/事实队列在帧边界为空（§4.5），`PresentationEvents` 保留刚完成帧的事件及 `nextSeq`，直到下一帧 P0 |
| 哈希 | xxh64（快照字节），客户端与战斗服每 30 帧对账（沿用） |
| 克隆 | `World` 可拷贝；`RollbackSession` 环形保存每帧快照（沿用旧接口） |
| 版本 | 当前 `kWorldSnapshotVersion` 为 **30**。反射字段 `AiBrainComponent.ruleCooldownMs` 扩至 32 槽。v29 加入双槽神器布局，v28 追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`；v27 的 S4e 前置阶段在既有反射前缀后追加 AbilityInstance 的 active/boundSkill/target/spineElapsed/rootEffects、AbilityList 的 hitCritical、排队 AbilityRef 与 SourceContext/EffectInfo 的 Ordinary/Capability 分类，当时仅作惰性表示；现按 §5.10 保存实际相位、绑定/目标、独立时钟、唯一有序根归属历史、同步暴击作用域与排队登记，分类独立于归属，无新索引/登记表或本轮表示变化。此前 S4c/S4d 的 v26 中，既有 `BuffListComponent` 在召唤实体上保存远端 `summonDeathHook{holder, serial}`，在持有者上保存本地 `dummyRattleSerial`。S4c 一次绑定首个符合条件的真实 Entity，保留含世代的身份且不重绑；死亡实体的逻辑通知只读取当前已安装的钩子赢家。once-bye 仅撤销该实例序号来源的 AvoidHurt/HpLock，保留 Buff 与 bound；只分派当前能力键匹配的单个 rattle。SummonDummy 的 guarded Exit 仅在令牌匹配时清远端槽，rattle 的 guarded Exit 无条件清本地槽，均不恢复旧回调；对已宣告死亡但实体仍在的安装同步补通知。接受的 Enter/Exit/FIRSTBegin 域内，已取得且未退休指 latched 且未 fired，真正 Exit 退休；基础推进后仍重试符合该条件的待绑定实例。v25 是 F2a 基础布局（惰性反射字段、DeathCompleted 队列、类型化表现载荷与 RoomEntered/PortalDenied）；setup 封套为 2（`PlayerSetup.clickRunMode`）。v24 追加 `CopyRunState`、放置/掉落可选元数据与传送门 `limit`/`limitValue`。v20 在 PresentationPayload 末尾追加 `CastRejected`，避免旧新 variant 索引载荷错读；v21 把 `MapRegion.enteredFrame` 纳入快照/hash；v22 在 `RoomState` 中加入反射 `BossWarningState`，并从 `FrameInput::SystemCommand` 删除旧 `RoomWarningDone` 项；v23 在 `PresentationPayload` 末尾追加 `HitImpact{bool critical}`。更早记录为 v19 移除 WorldSetup 的 `mapKey`/`stageId`、v18 加入单槽暂停预输入及松开/方向状态、第 8c 阶段 v17。事件队列在帧边界仍带前帧 PresentationEvents，且进入快照/hash；variant 按索引编码，因此改变替代项也升快照版本，不能据“仅用于表现”声称 world hash 不变。此前历史为 2 → 3（召唤/变身、技能链/模式）→ 4（AI/房间实体等）→ 第 5 阶段 13（professionId/hotbarLeafIds/hotbar）→ 第 6 阶段 14（输入状态/历史/序号、指令候选/历史下界、HoldRelease 发起键）→ 第 7a 阶段 15（castSource / AI 有序候选）→ 第 8b 阶段 16（SkillEntryKey）。当前 `.mgrp` 为 **v25**，setup 封套为 **3**。历史版本 v21 随 v28 追加的 PortalDenied/RoomEvent 句柄更新完整 world/hash 契约；v20 随 v27 Ability 表示更新的契约保留为历史，均不新增回放事件流；此前 S4c/S4d 的 v19 随 v26 的两个 S4c 回调归属槽及其实现更新完整 world/hash 契约，不新增回放事件流；v18 随 v25 的 F2a 基础布局采用新的完整 world hash 契约，不新增回放事件流；v17 随 v24 的副本全局/放置/传送门布局采用当时的完整 world hash 契约；v14 随 v21 的进入帧哈希变化记录新的 `finalWorldHash` 契约；v15 随 v22 的确定性警告状态与系统命令 variant 移除而升级；v16 随 v23 的 HitImpact 表现队列变化采用当时的完整 world hash 契约。WorldSetup 现含 `clickRunMode`，setup bytes 封套为版本 2，protobuf 仅追加 `BattlePlayerSpec.click_run_mode=12` 且 `BattleStartPush.setup` 仍为 bytes 字段，当前规范打包仍沿用 S4d 配置 schemaHash `4170948001678182558`（21466237 字节，SHA256 `b22ee96f9825a1b190c20061dbef5206a5a25a0d64006b8be4f2de9456e75842`），S4e pack/verify 后整个归档与前基线逐字节一致，无新配置字段或载荷——2026-12-10 起 live 包为 schemaHash `7073513250190217224`（22133946 字节，SHA256 `2a9926dc63a2dff14043b40f3264ecb69d51de301055e26c13fb24beb53dfa62`，含 P6 未提交表与新增 `BuffOp.inkSpineId`），旧记录保留为历史。既有 AddBaseRatio 枚举成员与类型化谓词载荷在 S4d 只改内容，源表 `crazy_attack` 不进入序列化 schema。P2 历史 schemaHash 为 `897940254764509627`；客户端与战斗服必须一起重编。快照和回放读取均要求版本精确匹配并分别拒绝 v29/v24 及更旧版本；不做兼容转换。更早回放历史为 v13（WorldSetup 移除 mapKey/stageId）、v12（单槽预输入）、第 8c 阶段 v11、第 5 阶段 v7、第 6 阶段 v8、第 7b 阶段 v9（lateSteps）、第 8b 阶段 v10；lateSteps 不直接进入世界快照 |

### 8.2 确定性检查表（在 `mugen/AGENTS.md` 禁令之上）

- 唯一 RNG，只经 `rng::draw(world, DrawKind)`；`DrawKind` = Dodge、Crit、Float、BuffProbability、SkillAiProb、AbilityProb、Choice、AiTarget、AiWander。
- 事件队列、修正栈、实例表、`ScheduledActions` 都是 `std::vector`，顺序 = 写入顺序；`ScheduledActions` 按（到期 ms，登记序号）执行。
- 需要排序时显式给键（例如接触按创建序）；`std::map<Entity,…>` 只用于非序列化的调试映射。
- 所有时间与数值用 `Fixed`；配置里的帧数、毫秒在转换期转成整数或 `Fixed`。
- 系统只在同步点创建/回收实体（R2），保证创建顺序确定。
- `check_rules.ps1` 对 `sim/` 生效；新增规则：`sim/systems` 之间禁止互相 include（脚本检查 `*System.cpp` 的 include 目标）。

### 8.3 多实例

- 每场战斗的全部可变状态都在 `World` 内（组件、单例）；无静态可变量。
- `kSchedule`、op 解释器分派表、谓词表都是 `constexpr` 只读表。
- 进程级共享只允许只读数据：`Config::instance()`、avatar 资源缓存、动作时长缓存（如需要，首次访问时构建且只读）。
- 渲染验证不得回写共享 Motion；零时长 Spine 动画在渲染实例内适配。缺失动作名的抑制记录仅随 avatar 缓存实际清空/重载失效。配置重载先构建候选归档及派生索引，全部成功后发布，失败保留原借用存储。
- 战斗服同一进程内多个 `World` 互不影响；回滚会话持有自己的 `World` 与快照环。

### 8.4 表现接口（P-7）

| 接口 | 内容 | 使用者 |
|---|---|---|
| `PresentationEvent` 队列 | 载荷沿用旧版（Sound、CameraShake、DisplaySpine、HurtNumber、Ghost、Bubble、Tips、RoomStateChanged、Victory、Failure、RoleDeath、RoleIntensity、WhiteFrame、BuffSpine、RoomWarning、PvpRoundEnd），新增 EntitySpawned、EntityDespawned、TransformSwap、StealthView、SuperArmorBorder、CastRejected、HitImpact | `WorldPresenter`、`RollbackSession` 去重 |
| `view::WorldView` | 遍历可视实体：`{entity, kind, configId, position, towardX, scale, motion{file, name, entry, timeMs, rate, loop}, flags(隐身/休眠/白框), appearanceKey, ghostActive, ghostSamplingPaused}`；Ghost 字段为纯查询，不是新增反射快照字段 | `WorldPresenter` |
| `view::readProtectionOutline` | 纯查询 `ProtectionOutlineView{kind, serial, buffId, openingZoom, sourceSerials}`；只认合闩、未移除、已降级且含 Active persistent Visual 的来源；不是反射快照字段 | `AvatarPresenter` |
| `view::HudView` | 玩家 HUD：生命/MP/EP/护盾、技能槽（CD、次数、禁用、可施放）、Buff 图标（id、层数、剩余时间）、连击与评价、怒气 | `BattleHudPanel`、`SkillLocalState` |
| `view::BattleResultView` / `RoomOutcomeView` | 副本/房间结算只读摘要：`copyId, roomId, elapsedSec, hasNextRoom, victory, failure, maxCombo, maxEvaluate`。PvE `elapsedSec`/已用复活读 `CopyRunState`，PvP 秒数仍读房间时钟。由 `HudView` 或 `WorldView` 提供，供 `LocalBattleMode` / `BattleResultPanel` 在胜利（无下一房）或失败时锁存；不直读 `RoomState` 或 `ComboMeterComponent` | `LocalBattleMode`、`BattleResultPanel` |
| `view::DebugView` | 碰撞框、地图范围、状态名 | `BattleDebugPanel` |

规则：表现层只读，不写模拟状态；回滚后的位置平滑（`PoseTrack`）仍在 `render/`，不进 sim。P-7 边界闭合：结算面板只读 view 摘要。

逐击事实为 `sim::HitImpact{bool critical}`，`PresentationEvent.entity` 是受击目标。P11 仅从内部 `HitEvent.result == HitResult::Hit` 直接翻译，每次命中一条，零伤害仍产生；Miss/Evade/NoDamage 与 DOT/Heal 不触发。不从 HP 变化、状态切换或 `HurtNumber` 反推命中。Avatar 按普通/暴击两档短闪，render 层计时包络与既有 `RoleIntensity` 状态亮度叠合；包络不进入 sim。专用 `avatar_hit_flash` shader 只提高 RGB；状态亮度的原 alpha 语义保持不变，命中结束后精确恢复原材质对象，共享 `avatar_intensity` 未改。短闪参数是全局初值，实机观感与舒适度仍待验收；自动测试和 300 帧离线 smoke 不替代该验收。

离线 `LocalBattleMode` 在引导后及每次成功 tick 后立即复制 `worldEvents`；`TownScreen` 在初始化后及每次成功 tick 后同样复制到 `LocalPresentationBatch`。副本保留原帧号、实体、ordinal、seq 和载荷，按 tick 先后与帧内原序组成待交付批次，经 `WorldPresenter::presentEvents` 重试至 `Presented` 才清空。零 tick 渲染不重新收集世界队列：有未确认副本时重试，已确认清空后传空列表；多 tick 渲染保留中间 tick 的事件。联机仍由 `RollbackSession` 按（帧、实体、ordinal、载荷）去重后交付同一入口，`NetBattleMode` 仅在 `Presented` 后调用 `clearEventsToPresent()`。此处只改变客户端交付，不改变 `PresentationEvents` 保留到下一帧 P0 的 sim 生命周期或其 snapshot/hash 归属。

`WorldPresenter::present` / `presentEvents` 返回交付确认 `PresentationStatus`，`lastDelivery()` 记录上次结果；确认与已发布画面的 `presentationReady()` 分开。

| 确认 | 供给批次 | 调用方处置 |
|---|---|---|
| `Preparing` | 未消费任何事件 | 保留有序副本，后续重试 |
| `Failed` | 未消费任何事件 | 保留有序副本，走既有失败处理 |
| `Presented` | 整批按既有过滤与消费策略处置 | 清空该批次，不再重播 |

`Presented` 不承诺每条事件都播放：既有未来帧及 P12 换房入口边界过滤仍生效；世界队列入口保留序号游标，显式交付入口不再按 seq 去重。空批次仍经过入口同步与就绪检查，不能跳过候选准备。事件消费可能退役角色行，头顶生命条在消费后重新取得行集。

`PendingEntry` 持有目的地 `MapPresentationView{mapKey, roomId, enteredFrame}`、`MapPresenter::Prepared`（同图使用分离的 entity 根）与独立 `AvatarPresenter`。候选相机、普通角色和头顶生命条资源包通过就绪检查后才提交，准备或失败期间保留已发布房间；`loadMap` 也先 prepare 成功才释放旧房间。提交先重置文本入口，再按原策略消费确认批次。静态 `TownNpcPresenter` 不属于候选，而在提交后由 `reconcileTownNpcs` 重新装配；城镇远端不阻塞候选就绪。

`presentationReady()` 用于揭盖和打开 HUD，不能作为批次退休依据。`LocalBattleMode` / `NetBattleMode` 在每次 `Presented` 后克隆当前世界与本地角色身份，普通 tick 也刷新；HUD 经 `hudWorld()` / `hudLocalPlayer()` 读取。已有发布后遇到 `Preparing` / `Failed`，继续显示上一份 HUD 事实并冻结玩法控制；模拟仍读当前世界。`publishedRevision()` 不是 HUD 刷新的唯一触发器。联网对战因 KO 或超时结束时，客户端须等权威 `end_frame` 对应的世界返回 `Presented` 后再显示结算。无法取得该帧时明确报错，禁止用当前世界代替。已确认的投降或断线按原因立即结算。

Ghost 的公开事实：`ghostActive = 当前类型匹配的 ClipDef/EffectClipDef 含 Ghost OR 真正取得狂暴的 BuffInstance.latched`；后者仅认未移除、已降级且含 active EnterCrazy 的实例，不从施法 crazy 标志猜测所有权，不在查询中重算规则。`ghostSamplingPaused = PauseComponent.paused`；冻结/定身暂停新采样及 0.12s 相位，开关切换保留剩余相位，已发射画布仍用 0.5s 淡出。Boss 警告或 `actionScale=0` 本身不等于该暂停。空事件批次、快照与回滚后，`AvatarPresenter` 都按当前事实恢复 Ghost；这些查询复用已有实例门闩和时间轴，其自身不新增反射布局；v23/v16 由 `HitImpact` 升级，v24/v17 来自 CopyRun/放置/传送门，v25/v18 来自 F2a 基础布局；此前26/19 包含既有 BuffList 的两个 S4c 回调归属槽及限定的绑定/bye/rattle 实现，此前27/20 的 S4e Ability 布局最初惰性引入，现承载限定运行规则；当前28/21 在此基础上追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`。

保护描边的公开事实来自纯查询 `view::readProtectionOutline(const World&, Entity)`：只认合闩、未移除、已降级且含 Active persistent Visual 的来源，捕获只含主身体及已嫁接槽，不含独立翅膀、武器、光环。旧 `SuperArmorBorder`/`WhiteFrame` 事件仅作诊断。WhiteFrame 消费端已接入；Buff 159 仅在 fightType 7/25/8/32/35 准入，默认 0 被拒绝，不宣称普通副本一定出现。每次 present 都按准入顺序重算最先存活来源，连续游玩与冷恢复都如此。连续游玩中，更早准入但延迟激活的另一样式来源可以改样式并重开绘制时钟；同样式重叠交接保留时钟与开场。冷恢复因没有反射首次展示/纪元而重开绘制时钟。暂停中新发生且仍占用已分配隐藏画布时，可能暂时沿用旧画面直到解除暂停（源实现也如此）。不再声称保护描边无法从当前事实恢复；保护描边仍不新增反射状态。P1 当时保持快照23/回放16/setup1；v24/v17/setup1 来自 CopyRun/放置/传送门；v25/v18 来自 F2a 基础布局；此前26/19 包含既有 BuffList 的两个 S4c 回调归属槽及限定的绑定/bye/rattle 实现，此前27/20 的 S4e Ability 布局最初惰性引入，现承载限定运行规则；当前28/21 在此基础上追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`，setup2 仍来自 `PlayerSetup.clickRunMode`。

Ghost 离屏捕获只遍历主身体（含嫁接槽），不包含独立挂件；画布尺寸来自源身体包围盒，脚底原点为 `(width/2,0)`，放置使用插值 forecast `{x,y+z}` 与 z 深度，不叠加身体抖动/偏移，朝向只镜像一次。shader 输出 `(C*A,A)`，`SRC_ALPHA + ONE` 得到 `C*A²`，每个画布独占颜色 uniform。`WorldPresenter::setEntityGhostColor` 是按实体外观身份守卫的显式外部 RGB 覆盖入口，未新增伙伴玩法或伙伴状态。

### 8.5 网络、回滚与战斗服

- `PlayerInput` 使用状态+边沿（§3.5）及有序 lateSteps，系统命令与木偶更新通道保留；现有系统命令为复活和回城，Boss 警告无确认命令。`NetCodec` 归档为确定性字节，protobuf 继续用 bytes，无需改消息结构；当前 `.mgrp` v21 = MGRP + 版本 21 + schemaHash + WorldSetup（含 seed）+ 连续帧输入（含 lateSteps）+ `finalWorldHash`。`finalWorldHash` 必须由同版本重放后的完整 world hash 产生，包含 S4e Ability 相位/绑定/目标/时钟/根历史与持有者同步暴击位、排队 AbilityRef 与创建分类、两个 S4c BuffList 回调归属槽、F2a 惰性反射字段、DeathCompleted 队列、类型化表现载荷、`CopyRunState`、`MapRegion.enteredFrame`、`RoomState.warning` 和含 `HitImpact` 的表现队列及序号；不新增回放事件流。
- `LockstepAuthority::submitInput` 按槽位要求来源帧严格递增，拒绝重复/非单调提交、客户端非空 lateSteps、相对上一份已接受 held 非法的边沿或超前 >90 帧的输入。返回 true 表示接受（包括只保留电平），false 表示拒收。`needsInput` 在解码前过滤冗余与非递增帧；超出 64 帧统计窗口的递增来源帧仍接续提交 frame/held 并保留最新电平，但不参与输入质量统计。缺失输入使用 prior direction/held、清零边沿/步骤。
- 迟到 <`kMaxLateCarryFrames`(12) 帧的输入按来源帧升序写入下一 tick 的 lateSteps，再处理本帧主体；消费时从上次真正应用的 held 逐步校验，无法执行的步骤只保留最终电平，边沿计入 droppedInputs，不阻断客户端后续提交。方向不变且无边沿的步骤省略，不 OR 或修补边沿。迟到 ≥12 帧只保留最新 direction/held、丢弃边沿。InputSystem 的补发步骤只生成方向与按放边沿，按住重复和普攻连发相位每世界帧仅在主体推进一次。`releaseSlot` 清除待处理输入并把提交帧基线重置到当前已推进帧，下一帧注入 Neutral、held=0、released=上次 held。
- `RollbackSession` 在远端缺失确认、或本地未提交的帧，从当前 World 的 `PlayerInputStateComponent` 预测 unchanged direction/held、无边沿/步骤；不能复制旧边沿，也不能把缺失当成松开。`samePlayerInput` 包括有序 lateSteps，确认不同时回滚重推。`NetBattleSync` 的输入门控/延迟调度使用可选 PlayerInput，未采样时保留采样器边沿；有推进需求且未达到追帧上限时，先调用 `admitAdvance`，通过后才调用 `InputSampler::sample`。窗口阻塞的实际尝试只计数一次；`canAdvance` 保持无副作用查询。
- `NetBattleSync::resync(frame, snapshot, sampler)` 丢弃全部待发本地输入，将排程进度重置到快照帧，并以快照中本地槽位的 direction/held 重置调度状态与 `InputSampler::resetBaseline`；不改变物理键状态。服务端每次发送快照前调用 `rebaseSlot`，以当前世界 held/帧重建该槽位提交基线并清除未来输入与补发队列；对账重同步与重连使用相同契约。断线后服务端 `releaseSlot` 已全松开时，物理仍按住的键会在重连后补发按下边沿。服务端保留席位默认 60 秒；rejoin 后等待 Ready，补发 `BattleStartPush{resume=true}` 和当前快照，客户端据此复位及对齐时钟。
- 联机必须两端同一套 sim：客户端联网模式与战斗服在切片 7 同时切换；此前 `MG_NEW_SIM` 默认 `OFF`，联网对局两端都用旧实现。
- 战斗服切换 = CMake 改链接 `mugen_sim`，并把 include/命名空间从 `mugen::sim_legacy` 改回 `mugen::sim`；`BattleRoom` 逻辑不变。
- 回归：`net_duel_sync_test`、`NetBattleSyncTest`、`RollbackTest`、`LockstepLoopbackTest` 改为驱动新 sim 后全部通过；客户端/服务器哈希对账一致。

### 8.6 城镇模式

`TownScreen` / `TownSync` 也使用 `sim::World`（Town 模式：本地角色移动 + 远端木偶）。删除旧实现前必须在新 sim 中支持 Town 模式：`WorldMode::Town`、`Puppet` 组件、InputSystem 应用木偶更新、Locomotion、动画循环推进（见切片 5）。

---

## 9. 配置转换

### 9.1 新运行时表（`conf/battle/`，命名空间 `mugen::conf::battle`）

| 新表 | 源表（`AxmolFighter-Config/table`） | 降级要点 |
|---|---|---|
| `BuffDef` | `buff.lua` + `buff_rule.lua` + 两张技能编码表 | 规则类 → op 列表（§5.8）；条件编号 → 谓词（§5.6）；技能操作/条件目标 → SkillEntryKey（§5.6.1）；began/ended → `TriggerPoint`；参数下标改为具名字段 |
| `AbilityDef` | `special_ability.lua` | 事件/条件 → 触发点/谓词；`effect_id`、`bind_buff_id` → op（§5.10） |
| `SkillDef` | `skill.lua` | §6.1；保留 `releaseSequences`/`pressTimeMs`，供条目 HoldRelease 使用 |
| `CommandDef`（`battle_command`） | `skill_leaf.command` / `commandPriority` | 转换器自有的 `tools::command::build` 编译；id 为 leafId，步骤为相对方向或按键，最多 8 步，带 skillId/priority；共享派生表登记与 schemaHash |
| `BossWarningDef`（`battle_boss_warning`） | `boss_warning.lua` + `res_spine` | 固定单例绑定全屏 Boss 警告背景 Spine 动画；转换器从资源读取原始动画时长并验证为 30 Hz 整帧，产出 `durationFrames` |
| `ClipDef` | `action.lua`、`action_effect.lua` | §6.2；`effect_ids/effect_frames`、`camera_id/camera_frame` 等平行数组合并为按帧排序的 cue 列表 |
| `EffectDef` | `effect.lua` | §6.8；3D 体积字段 `depth`（`2 * radius`） |
| `HitDef` | `skill_hit.lua` | 字段原样，单位统一 |
| `RoleDef` | `role.lua`（+ `attribute.lua` 引用、`ghost_color.lua` 显式绑定） | 物理参数、受击覆盖、阵营、死亡配置、默认 Buff、AI 引用；3D 体积字段 `depth`（`2 * radius`）；`roleTags` 由 `roleTypeSign`（1..13，`{-1}` 为无标记，越界报错）降为 `RoleTag` 位集；`crazyEpDecayPerMs` 为狂暴每毫秒 EP 衰减（转换器拒绝负值）；可选 `ghostColor` 持类型化 `GhostColor{RGB8}`；怪物按等级的属性插值仍在运行时做（等级来自房间） |
| `AiDef` | `ai.lua` + `skill_ai.lua` | 必填的 `treeId`、技能组/槽、优先级、施放间隔、索敌/追击/巡逻范围、SkillAi 闸门 |
| `AiTreeDef`（`battle_ai_tree`） | `AxmolFighter-Editor/Assets/mugen/ai_trees/*.btree` | 扩展名匹配不区分大小写，新建文件使用小写 `.btree`。每个文件以 JSON v1 保存一棵树，树 ID 为全表唯一的正 `int32`。转换器将 `rootId` 对应的节点放在下标 0，按 `children` 顺序把本树节点 ID 转为零基下标。树名、注释与坐标只供编辑时使用。转换器和归档语义校验共用 `conf/validation/AiTreeValidation.cpp` 的 `validateAiTree`，展开后每树最多 256 个节点、深度上限 16、根分支 1 到 32 个 |
| `DisplacementDef`、`CameraShakeDef` | `displacement.lua`、`camera.lua` | 原样 |
| 房间、关卡、地图、外观、物品、音效等 | 不变 | 共享表，不降级 |

单位约定：cue 与取消窗口用整数逻辑帧；毫秒字段用整数；Buff 周期用 `Fixed` 秒；比例用 `Fixed`。

### 9.2 转换流水线

```text
读取（严格，沿用现有 LuaReader 与反射结构）
  → 降级 lower/（新增：BuffLower、AbilityLower、SkillLower、ClipLower、EffectLower、HitLower、RoleLower、AiLower）
  → 校验（引用存在、平行数组等长、触发点与条件编号已知、op 参数个数）
  → 输入/指令校验（input_rule 单行正帧数、hotbar_slot ≤12、command 语法/叶子种类/同谱系冲突）并生成 battle_command
  → 技能目标解码（skill_slot_code 操作码 / skill_judge_slot_code 条件码；JudgeTable 独立处理）并写入类型化 targets
  → 打包 config.bin
  → 输出 lower_report.txt
```

`lower_report.txt` 按规则类列出：行数、成功降级行数、◐/✖ 行（含 buff id）、告警（例：触发点 8 已废弃、ruleId −1）。CI 中出现“未知规则类/未知条件编号/未知触发点”即失败。降级代码位于 `AxmolFighter-Tools/config_converter/lower/`，与运行时共享 `conf/battle` 结构体。

### 9.3 共存期

- 仍是单一 `config.bin`、单一登记表 `MG_CONFIG_TABLES`：旧战斗表（供旧实现与导出工具）+ `conf::battle` 新表 + 共享表。`run_config_converter.ps1` 一次产出全部，schema hash 覆盖全部。
- 旧实现与导出工具只读旧表；新 sim 只读新表与共享表。
- 迁移期间每次改动战斗 Lua 表，都要重新导出 golden（建议 CI 在转换后自动导出，见 §11 Q9）。

### 9.4 终态

参照形状的战斗表结构位于 `AxmolFighter-Tools/config_converter/source/`：`MG_SOURCE_TABLES` 当前为 12 张战斗源表 + `skill_slot_code` / `skill_judge_slot_code` 两张编码表 + `boss_warning` / `ghost_color` / `crazy_attack`，共 17 张，只用于读取与降级/资源编译，不进 `config.bin`。源表 `crazy_attack` 只提供降级输入，不进入序列化 schema。运行时登记为 39 张共享表（含 `input_rule`）+ 13 张 `conf::battle` 派生表（含 `AiTreeDef` 和 `BossWarningDef`）。策划维护 Lua，转换器负责降级/编译。`skill_leaf` 的 command/commandPriority/pvpForbidden/baseSkill/castWhileHit 等手写字段及两张编码表不由 Import 生成；skill / skill_leaf 的 skillType 已删除。

`ghost_color.lua` 明确声明 `rgb`、`classIds`、`roleIds`，职业经 `create_role.roleId` 绑定，其他角色逐项列出，包括白色；当前 3 个启用职业 + 199 个非职业角色，共 202 项，Swordman 为 RGB(0,47,127)。禁止按编号后缀、取模或主人继承颜色。`GhostColorLower` 沿实际 AI/职业技能后继链检查片段及 clip buffs，再沿 active 类型化 Kids/Apply（含有效 Choice 分支）确定 Crazy 接收者，当前为 3 个；不支持的非 self 接收路由报错，覆盖范围不包含所有 Buff 准入根。显式 RGB 降为可选 `RoleDef.ghostColor`。Ghost 配色打包当时 schemaHash 为 `13061230570816910464`；P2 历史打包为 `897940254764509627`（当时 schema 变化仅新增 `GoodsConfig.portalKey`）。当前规范打包仍沿用 S4d 的 `4170948001678182558`（21466237 字节，SHA256 `b22ee96f9825a1b190c20061dbef5206a5a25a0d64006b8be4f2de9456e75842`），S4e pack/verify 后整个归档与 S4e 前逐字节一致，沿用 `RoleDef.vertexPos`、`SkillDef.crazyVariantSkillId`、`BuffOp.summonRoleId` 三个既有打包字段，无新配置字段或载荷——2026-12-10 起 live 包为 schemaHash `7073513250190217224`（22133946 字节，SHA256 `2a9926dc63a2dff14043b40f3264ecb69d51de301055e26c13fb24beb53dfa62`），新增第四个打包字段 `BuffOp.inkSpineId`（BuffSuperBlind 全屏墨渍资源，作者字段 `buff_rule.inkSpineId`），旧记录保留为历史。既有 AddBaseRatio 枚举成员与类型化谓词载荷在 S4d 只改内容，源表 `crazy_attack` 只提供降级输入。这套配色自身不新增世界布局；v23/v16 由 `HitImpact` 升级，v24/v17 来自 CopyRun/放置/传送门，v25/v18 来自 F2a 基础布局；此前26/19 包含既有 BuffList 的两个 S4c 回调归属槽及限定的绑定/bye/rattle 实现，此前27/20 的 S4e Ability 布局最初惰性引入，现承载限定运行规则；当前28/21 在此基础上追加反射的 `RoomEvent.portalEntity` 与 `PortalDenied.portalEntity`。

---

## 10. 迁移切片与验收标准

本节保留 S0–S8 迁移时的结构、条目名与版本记录；当前技能键和叶子标记见 §6.1，当前快照/回放版本见 §8.1。

每个切片结束都更新 README 对应章节与 `mugen/AGENTS.md`（mugen 架构变化）。

| 切片 | 内容 | 验收标准 |
|---|---|---|
| S0 脚手架 ✅ | 机械改名 `sim/` → `sim_legacy/`（目录、命名空间、include、CMake、全部使用方）；`core/ecs` 增补；新 sim 骨架（World、Schedule、Components、Singletons、Events、空系统）；附录 A 格式；导出工具（独立通道）与比对工具；场景清单 | 旧测试全绿且结果不变；空世界 1000 帧哈希稳定、快照往返一致；导出工具对至少 3 个现有场景产出摘要；比对工具自检（与自身比对通过，人为注入偏差时报错） |
| S1 垂直切片 1 ✅ | 一个 PVP 英雄（建议职业 1 / role 101）对木桩：出生、走跑、朝向、地图边界；A 普攻连段（技能 → 时间轴 → 特效 → 碰撞 → 伤害）；受击状态机（至少 Hit/HitSwitch；A 段若有击飞则含 HitUp→Wake）；顿帧；一个 Buff（建议动作片段霸体 BuffSuperArmor，或命中挂 BuffBurn） | 场景“职业 1 A 连段打木桩”在暴击 0%/100% 两种 DrawPolicy 下：cast/action/hit/stop/state 帧 ±1；每次伤害相等；Buff 加/移 ±1；位移终点在容差内。另：同输入两次运行哈希一致、快照往返一致、`check_rules` 通过 |
| S2 Buff 引擎 ✅ | 准入、生命周期、触发点、谓词、op 解释器、修正栈、特殊能力；转换器 `BuffDef`/`AbilityDef` 降级 | 9335 行全部降级或在报告中显式列出；每种 op 与谓词有单测；旧实现已移植的 79 类：每类至少一个 golden 场景比对通过；64 类新实现规则：按参照语义的单测（无 golden） |
| S3 技能与时间轴完整 ✅ | 首批英雄全部槽位（B/C/D、冲刺、闪避 F、挣脱 L、曝气、搓招、奥义）；取消窗口（普通/至尊）、sorder、次数/链/模式、消耗；特效全部寿命语义；召唤；攻击变身 | **已完成**：`class1_swordman`/`class2_ranger`/`class4_mage`/`copy_room_class1` 及全部 buff 场景 min/max 比对通过（34 场景 ×2 = 68 摘要全 PASS）；召唤/变身有专门单测（`SummonTest`/`TransformTest`，另有 `SkillCancelTest`/`SkillLineCTest`/`ClipControlTest`/`FollowTest`/`TimelineFloorEndClipTest`）。有意未做：技能组/变化、摇杆方向列；首批 no-op：晶体、神器、可控特效 |
| S4 AI 与 PVE 关卡 ✅ | AiSystem；怪物；一个 PVE 关卡完整流程（房间状态、波次、障碍、物品、传送门、死亡、掉落、KO 慢放、复活） | **已完成**：`mugen_sim_tests` 236 通过、`mugen_tests` 375 通过；`compare-scenario --all` 72 个中 70 PASS（`copy_room_class1` min/max 两项为已知设计差异，见 `known_deviations.txt`）；`mugen_sim_cli run-ai-room 2010101 --frames 3000` 判 victory；`check_rules.ps1` 退出 0。遗留：角色挂起未实现（开场/警告/等复活；RoomDirectorSystem 在 Enter 态把玩家切回 stand 的临时处理待挂起实现后移除）；障碍死亡未走 deathDisplacement；defense_wave 只验收第 1 波；死亡/复活/失败由新 sim 单测覆盖（legacy 无法导出）；2071601 开 AI 因 1 级英雄打不过高级怪判负属预期 |
| S4.5 战斗行为补漏 ✅ | 1. 怪物死亡尸体落地销毁修复：`RoleFsmSystem::enterDeath` 检查位移配置存在性，缺失时置 `displacementId = -1` 避免无限等待落地；`updateDeath` 增加贴地且竖直速度 `<= 0` 的落地兜底并推进 `stateMs`；`DeathSystem` 对非英雄角色统一等待 `animationEnd && (displacementEnd 或 displacementId <= 0) && stateMs > kRoleDeathTime` 后入队 `Despawn`，补齐 3 条回归单测。<br>2. 命中反馈补漏（`CombatRules::settleHitFeedback`）：连击计数与评价等级（`ComboMeterComponent` + `BuffStat::ComboExpScale` 累加、超时清零、评价阶段衰减、`maxCount`/`maxGrade`）、受击/命中 EP 回复、AI 仇恨 `addThreat` 全部补齐。 | **已完成**：`HitStateTest` 新增 3 条怪物死亡落地销毁单测、`ComboMeterTest` 覆盖连击累加/超时/衰减/最高值/EP/仇恨，全部通过 |
| S5 渲染接入 ✅ | `sim/present/`（`PresentationEvent.h` 全量载荷、`PresentationSystem` 消费事实事件生成表现事件）；`sim/view/`（`WorldView`、`HudView` 含 `BattleRoomView`/`offlineKitRows`（第 5 阶段改为 `hotbarRows`/`basicActionRows`）、`DebugView`）；`sim/input/ControlManagerCore`（含搓招越界防护）；`sim/replay/Replay`（`.mgrp` v5）；客户端 `CMakeLists.txt` 增加 `option(MG_NEW_SIM ... OFF)` 互斥链接 `sim/` 或 `sim_legacy/`；`mugen/render/battle/*`、`LocalBattleMode`（含结算面板 `BattleResultPanel`）、`BattleHudPanel`、`BattleDebugPanel`、`TownScreen`/`TownSync`、`SkillLocalState`、`RoleEffectHelper`、`VirtualJoystick`、`GameScreen` 全部接入 `MG_NEW_SIM` 分支并严守 P-7 依赖边界 | **已完成**：`MG_NEW_SIM=ON` 与 `MG_NEW_SIM=OFF` 客户端构建均通过；`PresentationTest` 与 `ViewAndTownTest` 覆盖表现事件、只读视图、Town 木偶同步与 `.mgrp` v5 往返；`check_rules.ps1`（含 P-7 边界与系统隔离检查）退出 0 |
| S6 网络与回滚 ✅ | `RollbackSession`、`LockstepAuthority`、`NetCodec`、`NetBattleSync` 迁入新 `sim/{rollback,net}`；同时补齐新 `sim/` 的 PVP 决斗语义（左右阵营出生位、KO 慢放与超时判胜负、PVP 血量倍率与伤害倍率、禁用奥义键、连击受击保护 `hitProtect` 与浮空保护 Buff） | **已完成**：`LockstepLoopbackTest`（含 PVP 超时判胜负）、`NetBattleSyncTest`、`RollbackTest` 在 `mugen_sim_tests`（294 用例全绿）全部通过；回滚重推结果与直跑逐帧哈希完全一致 |
| S7 战斗服切换 ✅ | 战斗服（`AxmolFighter-Server/battle`）链接 `mugen::sim`；客户端 `CMakeLists.txt` 默认开启 `MG_NEW_SIM=ON` 并将 `NetBattleMode` 同步切到 `mugen::sim`（严守 P-7 视图边界） | **已完成**：`battle_tests`（`battle_room_test` + `net_duel_sync_test` 全时延/抖动/尖峰/重连场景）全部通过且 30 帧哈希对账零不一致；客户端 `MG_NEW_SIM=ON` Release 构建通过，`check_rules.ps1` 退出 0 |
| S8 删除旧实现 ✅ | 打 tag `legacy-sim`；一次提交删除 `sim_legacy/`、旧测试、导出工具、`core/ecs/System.h`；旧战斗表结构迁入转换器 | **已完成**：在 AxmolFighter-Client 打轻量 tag legacy-sim；删除 sim_legacy/、core/bt/、core/ecs/System.h、旧测试与 legacy_cli，纯 core/conf/avatar 用例迁入 sim_tests（共 350 用例全绿），移除 MG_NEW_SIM 宏分支；12 张源战斗表迁入 AxmolFighter-Tools/config_converter/source/（MG_SOURCE_TABLES），SkillDef/RoleDef/EffectDef 补齐表现层字段，config.bin 仅含共享表与 conf::battle 派生表；客户端、战斗服、config_converter、无头测试与 check_rules.ps1 全部通过 |

---

## 11. 开放问题（请评审）

> 本节记录早期评审结论，仅作历史背景；伙伴职业与伙伴怒气/变身功能已移除，不属于当前功能范围。

> **评审结论（已定）**：Q1 接受 P-1 同步规则链；Q2 首批为 role 101–107 + 副本 101 / 房间 2010101（备选 2071501）；Q4 以参照语义为准，差异进入已知偏差清单，从未生效的两条规则不实现；Q6/Q7 神器、晶体、可控特效首批不做（op/谓词定义为空作用并在转换报告列出），曝气与伙伴怒气在首批；效果一致标准取宽松档（帧数据、Buff 时机均 ±1 帧）。其余问题（Q3、Q5、Q8–Q14）按“建议”列执行。P-1…P-9 全部采纳。

| 编号 | 问题 | 建议 |
|---|---|---|
| Q1 | 是否接受 P-1“同步规则链”例外（命中微管线与触发点同步执行），还是坚持纯队列、接受同帧多命中/叠层场景伤害与旧实现不再逐一相等？ | 接受 P-1 |
| Q2 | 首批内容：PVP 英雄是 role 101–104，还是含伙伴 105–107？PVE 关卡选哪个？ | 101–107 全部；关卡选已有回放与追踪基线的副本 101 / 房间 2010101（备选防守房 2071501） |
| Q3 | 位移容差取多少？DOT、治疗的数值是否也要求逐一相等？ | x/z/y 各 ≤ 2 逻辑单位；DOT/治疗也相等 |
| Q4 | 旧实现与参照工程不一致、或参照本身失效的规则按谁？DamageTypeGradation 数池对象（旧=自身，参照=目标）、AddByApplicator 周期门闩、Chill 禁疗、ModifyHPBasedByLostHp（参照无此类）、DeductEp/TpReplaceHp（参照从未生效） | 以参照语义为准，比对工具用“已知偏差清单”豁免；两个从未生效的规则先不实现、转换报告标出；ModifyHPBasedByLostHp 判为死规则 |
| Q5 | 吸血（Hemophagia）在参照工程由飞行血球到达时回血，新 sim 何时回血？ | 命中当帧立即回血 |
| Q6 | 神器（武装技能）是否进入首批 PVP 范围？它影响 5 类规则、252 行 BeforeArtifactSkill 脉冲、282 行 ArtifactJudge 条件、79 行 DamageHurt3 | PVP 仍不做。本地 PvE 两槽施放已入范围：条件 232/233 降为 Active 并按事件 `artifactId`/槽位匹配；ArtifactButton 表现层与 DamageHurt3 保持空作用并在报告中列出 |
| Q7 | 晶体消耗、可控特效（`effect.control=1`，62 行）、PVP 中的曝气与伙伴怒气是否在首批范围？ | 曝气、怒气在；晶体、可控特效不在 |
| Q8 | golden 导出需要在冻结的旧实现里加一个最小的 `DrawPolicy` 钩子（固定暴击/浮动/闪避/概率抽样）。是否允许这次改动？ | 允许，视为“影响 golden 输出的修复” |
| Q9 | 迁移期间战斗 Lua 表是否冻结？ | 不冻结，CI 在转换后自动重导 golden |
| Q10 | 新表放在同一个 `config.bin`，还是单独 `battle.bin`？ | 同一个（P-9） |
| Q11 | `core/bt` 新 sim 不再使用，是否随旧实现删除？ | S8 已删除 `core/bt` |
| Q12 | 渲染接入后是否需要运行时切换新旧 sim（需同一二进制链接两套命名空间）？ | 不需要，编译开关即可 |
| Q13 | Buff 消失动画期间是否仍算生效？ | 逻辑立即失效，动画只在表现层 |
| Q14 | 是否接受 R18（特效与角色统一顿帧规则，比旧实现早一帧冻结）？ | 接受 |

本次调研发现的风险：

| 风险 | 影响 | 应对 |
|---|---|---|
| 城镇也在用 `sim::World`（`TownScreen`、`TownSync`，Town 模式 + 木偶） | 删除旧实现前必须覆盖，否则城镇不可用 | 纳入 S5 |
| `ECSManager` 组件上限 64（签名 `bitset<64>`） | 组件拆得过细会触顶 | 计划约 37 个；超限前先合并 |
| 旧实现 `AddByState` 是空函数、`DamageTypeGradation` 与参照不一致等 | “已移植”不等于“正确”，golden 会把旧缺陷固化 | 已知偏差清单（附录 A）+ 新实现按参照语义 |
| 实体创建时机影响帧语义 | 不复刻“组内创建”时 `next_effect` 链每代 +1 帧，超出容差 | R3 出生门控 |
| 追踪标识 `role.<id>.<生成序号>` 依赖全局创建顺序 | 新 sim 内部多建/少建一个实体就全部错位 | 摘要改用“配置 id + 同配置序号”的语义键（附录 A） |
| 联机两端必须同一套 sim | S6 期间无法用新 sim 联机 | S6 只做回环测试，S7 两端同时切换 |
| UI 直接 include sim 内部头（`Skill.h`、`BuffPool.h`、`SkillCaster.h`） | 组件改名即破坏 UI | P-7 `sim/view` |
| 参照工程中有名字不匹配导致从未生效的规则（扣 EP/TP 代替扣血） | 按类实现会引入从未有过的行为 | Q4 |

---

## 附录 A：效果摘要（golden）格式契约

两条通道（旧实现导出、新 sim 比对）都按本格式输出，比对工具只依赖本格式。

### A.1 文件

- 位置：`TestsHeadless/data/golden_summaries/<场景>.<暴击策略>.summary`，UTF-8 文本，按帧升序。
- 头部：

```text
# mugen effect summary v1
# scenario class1_swordman room 2071501 seed 31 ai off
# draw crit=min float=mid dodge=never prob=pass choice=first
```

- 输入：`TestsHeadless/data/scenarios/*.script` 使用 `frame slot dir <Neutral|Up|UpRight|Right|DownRight|Down|DownLeft|Left|UpLeft>` 或 `frame slot press|release|tap <Key>`，Key 为 Attack/Jump/Skill/Dodge/Crazy/Awaken/Artifact1/Artifact2/Hotbar1..12；同帧同槽位合并，缺帧保持状态，tap 产生同帧按下/松开且不置 held。可另加 `frame buff` 注入行（见 A.6），不写入 `FrameInput`。

### A.2 抽样策略 DrawPolicy

| 类别 | 策略 | 返回值（0–100 抽样） |
|---|---|---|
| Crit | `min` / `max` | 101（永不暴击）/ 0（必暴击） |
| Float | `mid` | 50（浮动系数 1.00） |
| Dodge | `never` | 100（永不属性闪避，闪避率上限 50%） |
| BuffProbability、SkillAiProb、AbilityProb | `pass` | 0（总是通过） |
| Choice | `first` | 选第一个候选 |
| AI 类 | 不固定 | golden 场景关闭 AI |

### A.3 实体键

`role:<roleId>#<n>`、`fx:<effectId>#<n>`，n 为本次运行中该配置 id 的第几个生成（从 1 起）。不使用实体句柄或全局生成序号。

### A.4 行类型

| 行 | 字段 | 比对规则 |
|---|---|---|
| `cast` | 帧 施法者 技能 id 条目名（basic:attack/sprint/dodge/crazy、hotbar:N、command:leafId、monster:N/wake/backup/idle） | 帧 ±1 |
| `castend` | 帧 施法者 技能 id 原因（done/cancel/interrupt） | 帧 ±1 |
| `action` / `actionend` | 帧 施法者 动作 id | 帧 ±1 |
| `spawn` | 帧 主人 新实体键 | 帧 ±1 |
| `hit` | 帧 特效键 目标键 hit id 结果（hit/evade/miss/none） | 帧 ±1，结果相同 |
| `dmg` | 帧 攻击者 目标 特效 id 数值 暴击 | 帧 ±1，数值与暴击相同 |
| `hp` | 帧 实体 变化量 原因（dot/heal/cost/shield） | 帧 ±1，数值相同 |
| `stop` | 帧 实体 顿帧帧数 | 开始帧 ±1，帧数 ±1 |
| `state` | 帧 实体 旧状态 新状态 | 帧 ±1 |
| `buff+` / `buff-` | 帧 实体 buff id | 帧 ±1 |
| `disp+` / `disp-` | 帧 实体 位移 id [终点 x y z] | 帧 ±1，终点在容差内 |
| `death` | 帧 实体 | 帧 ±1 |
| `final` | 实体 hp x y z 状态 | hp 相同，位置在容差内 |
| `roomstate` | 帧 房间状态（状态机编号） | 帧 ±1，编号相同 |
| `victory` / `failure` | 帧 房间 id | 帧 ±1，id 相同 |
| `warning` | 帧 载荷 | 帧 ±1，载荷相同 |
| `wave` | 帧 波次序号 | 帧 ±1，序号相同 |
| `revive` | 帧 英雄实体键 | 帧 ±1，键相同 |
| `ko` | 帧 房间 id | 帧 ±1，id 相同 |
| `obstacle` | 帧 障碍键 break | 帧 ±1，键/事件相同 |
| `goods` | 帧 物品键 drop \| pickup | 帧 ±1，键/事件相同 |
| `portal` | 帧 门键 open \| transfer | 帧 ±1，键/事件相同 |

### A.5 比对算法

1. 按（行类型，主键）分组；同组内按出现顺序一一对齐。
2. 对齐后逐行检查上表规则；多出或缺失的行报错。
3. `TestsHeadless/data/golden_summaries/known_deviations.txt` 列出已知偏差（规则 id 或行类型 + 场景模式 + 原因，例如 R18、Chill 禁疗、DamageTypeGradation 数池对象），匹配的差异只告警不失败。
4. 输出：第一个差异的上下文（前后 5 行）+ 汇总计数。

### A.6 脚本 buff 注入（`frame buff`）

效果摘要脚本可以在 dir/press/release/tap 输入行之外插入 buff 注入行。空行与 `#` 注释仍忽略。本行不进 `FrameInput`，也不由回放 / `run-room` 执行（那些命令遇到本行应拒绝）。

```text
<frame> buff <target> <buffId>
```

- `frame`：逻辑帧，从 1 起，且不超过场景帧数。可与同一帧的控制行共存。
- `target`：`hero` | `dummy1` | `dummy2` | `all-dummies`。
- `buffId`：buff 表配置 id，正整数。

两条通道的语义：

1. 时机：在该帧 `tick` 之前施加。同一帧多行按脚本出现顺序依次施加，全部完成后再 `tick`。施加当下产生的追踪（`buff+`、`hp` 等）记在这一帧的摘要里。
2. 目标在施加当下按 ECS 创建顺序解析，不缓存：
   - `hero`：`playerSlot == 0` 的角色。
   - `dummy1` / `dummy2`：没有 `playerSlot`、且没有召唤者（`owner` 无效）的角色中，创建顺序的第 1 / 第 2 个。房间 2071501 即怪物 61300、61320。召唤物不占用这两个槽位。
   - `all-dummies`：上述全部角色，按创建顺序各施加一次。
   - 目标不存在：导出失败（英文错误），不静默跳过。
3. 施加：对每个目标调用 `BuffHolder::addBuff(buffId, context, world.setup().fightType)`。
   - `context.applicator` 始终是 hero（槽位 0），包括目标就是 hero 的自我施加。
   - 不设置 `target`、不绑定技能，其余上下文保持默认。与动作给自己挂 buff、以及命中把施加者记成攻击者的路径一致。
   - 准入失败（配置缺失、区域、免疫、冷却、概率）不报错，该帧没有对应 `buff+`。概率仍走 `DrawPolicy`（golden 为 `prob=pass`，抽样 0，概率大于 0 即通过）。

### A.7 场景脚本系统命令与清单 copy 列

效果摘要脚本接受系统命令行（两条通道语义一致，写入本帧 `FrameInput.systemCommands`，与 `frame buff` 互不影响）：

```text
<frame> cmd <revive|return>
```

- `frame`：逻辑帧，从 1 起且不超过场景帧数。
- `revive` → `ReviveCommand`（复活请求，由 RoomDirectorSystem 判 `reviving` 且 `usedRevives < maxRevives` 时执行）；`return` → `ReturnToTownCommand`（回城）。旧版 `warndone` 确认命令已在快照 v22 / 回放 v15 移除，Boss 警告按配置帧数自动推进，当前脚本不再接受该命令。

场景清单 `scenarios.txt` 为 `name script room class level seed frames [copy [professionId]]`。可选第 8 列 `copy` 决定复活次数上限（`CopyConfig.maxRevive`）与怪物等级加成（`CopyConfig.addLevel`），缺省为 0；第 9 列 `professionId` 覆盖默认职业树，`command_class1` 据此学会树 11 的指令叶子 11012。

---

## 附录 B：移植来源索引

| 新模块 | 旧实现参考（`sim_legacy/…`） | 参照文档章节 |
|---|---|---|
| 伤害公式 | `hit/Damage.h`、`hit/DamageCalculator.cpp` | 战斗逻辑 §9 |
| 命中微管线 | `hit/HitResolver.cpp`、`hit/HitSeams.cpp` | 战斗逻辑 §8.2–8.3、§10.1 |
| 碰撞 | `collision/Collision.cpp` | 战斗逻辑 §8.1 |
| 受击状态机 | `role/brain/states/HitStates.cpp` | 战斗逻辑 §10 |
| 施法与取消窗口 | `skill/SkillInput.cpp`、`skill/SkillCastComponent.cpp`、`attack/AttackRole.cpp`、`attack/ActionAttack.cpp` | 战斗逻辑 §5–§7 |
| 技能装配 | `skill/SkillLoadout.cpp`、`skill/SkillLoad.cpp` | 战斗逻辑 §6.1，战斗配置 §8 |
| SkillAi | `skill/SkillAi.cpp` | 战斗逻辑 §6.5 |
| 位移 | `motion/DisplacementComponent.cpp`、`motion/MapRegion.cpp` | 战斗逻辑 §12 |
| Buff 生命周期与准入 | `buff/BuffLifecycle.h`、`buff/BuffPool.cpp`、`buff/BuffInstance.cpp` | 战斗逻辑 §11 |
| Buff 条件 | `buff/BuffCondition.cpp` | 战斗配置 §3.2 |
| 已移植 Buff 规则 | `buff/BuffRules.cpp` | — |
| 特殊能力 | `ability/AbilityPool.cpp` | 战斗配置 §3.4 |
| 特效 | `effect/Effect.cpp`、`spawn/RoleSpawn.cpp` | 战斗逻辑 §7.4–§7.6、§8.4 |
| 连击与评价 | `role/RoleCombo.cpp` | — |
| AI | `ai/AiAgent.cpp`、`ai/AiRules.*` | AI 与行为树文档 §B |
| 房间与 PVP | `room/RoomDirector.cpp`、`room/RoomEntities.cpp` | 战斗逻辑 §2 |
| 输入 | 旧 `input/ControlManagerCore.cpp`；第 6 阶段替换为 `sim/input/InputSampler.*`、`InputSystem.cpp` 与 `sim/skill/SkillRules.cpp` | 战斗逻辑 §5.1；当前契约见 §3.5 |
| 网络与回滚 | `net/*`、`rollback/*` | 根 README“战斗同步模型” |
| 追踪 | `trace/TraceSink.cpp` | — |
