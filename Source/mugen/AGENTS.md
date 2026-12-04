# mugen (shared battle core)

Compiled into the client and into the battle server. The server build defines `RUNTIME_IN_AXMOL=0`. Logic changes affect both, so keep the headless build green.

## Layers

```
Source/mugen/
  core/      namespace mugen. No engine dependency.
    math/    Fixed (Q44.20), FixedVec2/3, FixedMath, Random, DamageBox
    reflect/ MG_REFLECT, type traits, visitor protocol
    serialize/ ByteBuffer, BinaryArchive, Hash
    ecs/     ECSManager, entity handles, ComponentPool, singletons (data ECS; no System.h)
    io/ utils/ StdC.h MacroDefinition.h。io 只持有进程入口 set 的 VFS 指针（实现在 Source/3rd/vfs）；Content 挂在虚根 `/`，资源路径为 /mugen/...
  conf/      namespace mugen::conf. Reflected config tables and runtime Config.
             config.bin packs 38 shared tables (incl. profession, hotbar_slot, default_loadout, input_rule, fashion_phantom) plus 12 conf::battle derived tables
             (SkillDef, ClipDef, EffectClipDef, EffectDef, HitDef, RoleDef, BuffDef, AbilityDef, AiDef, SkillAiDef, CommandDef, BossWarningDef).
             16 converter-only tables live in AxmolFighter-Tools/config_converter/source/ (MG_SOURCE_TABLES): 12 battle tables plus skill_slot_code, skill_judge_slot_code, boss_warning and ghost_color.
  avatar/    MotionPlayer and avatar/data (.motion, .box, avatar.bin). No engine headers.
  render/    Client only. The whole tree is inside #ifdef RUNTIME_IN_AXMOL. Battle presenters live in render/battle/ (one class per .h/.cpp). Roles attach under the map entity layer.
  sim/       namespace mugen::sim. Sole ECS battle and town simulation (DESIGN.md, slices S0–S8 all completed). kWorldSnapshotVersion = 23; .mgrp replay v16.
```

Headless targets (`AxmolFighter-Client/TestsHeadless`): `mugen_sim_tests` (covering core math/reflect/ECS, config/avatar, sim systems, buffs, typed skill entries/targets, input/commands/HoldRelease, AI, rooms, combo, presentation views including BuffPresentationView/town, rollback/lockstep/net sync) and `mugen_sim_cli` (`run-summary`, `compare-summary`, `compare-scenario`, `run-ai-room`). Golden regression baselines in `TestsHeadless/data/golden_summaries/` were regenerated in phase 6 with user-accepted summary differences; phase 8b updated cast entry names. Current snapshot23/replay16 validation passed Debug headless tests and all 74 byte comparisons without golden edits; detailed build/test results and scope are recorded in the [root README](../../../README.md). Compare summaries with `mugen_sim_cli compare-scenario --all` (run from `TestsHeadless`; format in DESIGN.md appendix A).

`render/` and `Source/ui/` are the only places that may include the engine. `avatar/` must not include engine or spine headers.

## Simulation (`sim/`)

- `kSchedule` in `sim/Schedule.cpp` is the only frame order (phases P0..P12, see `Schedule.h`). Each system is `void runXxx(World&)` in `<domain>/XxxSystem.cpp`, declared in `Systems.h`.
- Every system file starts with a four-line header: `// [row] Name`, `// 读：…`, `// 写：…`, `// 消费：…`, `// 产生：…` (reads / writes / consumes / produces), matching the DESIGN §3.2 row.
- Systems never include or call each other. They communicate only through components and the `EventQueue<T>` singletons registered in `Singletons.h`. Requests (`XxxRequest`) have one draining owner system; facts (`XxxEvent`) are read-only and cleared by `FlushSystem`. All event structs live in `Events.h`.
- Stateless rule libraries live in `<domain>/XxxRules.{h,cpp}` under `mugen::sim::<domain>::rules` (e.g. `skill::rules::beginCast`, `buff::rules::admit/remove`, `displacement::rules::set`). They write only their own domain's components and may append events; they are the only sanctioned synchronous chain (DESIGN P-1).
- `MG_COMPONENT_LIST` in `sim/Components.h` and `MG_SINGLETON_LIST` in `sim/Singletons.h` are the only registries; their order fixes snapshot type ids. Components hold gameplay state only. Summary / trace bookkeeping (trace lines, pending `disp-` endpoints) lives on `World` as non-serialized, non-hashed members.
- Buff engine lives in `sim/buff/` (DESIGN §5): `BuffComponents.h` (`BuffListComponent`/`AbilityListComponent`/`ComboMeterComponent`), `RoleComponents.h` (`TimeRageComponent`), `BuffRules.h/.cpp` (`admit`/`remove`/`fire`/`tick`), `BuffEval.cpp` (`ValueExpr`/`Predicate`), `BuffOps.cpp` (op interpreter), `BuffInternal.h` (exec state), `BuffTickSystem.cpp` (P2). Buff interval/times/duration, add-CD, and special-ability CD/period continue during hit-stop (DESIGN §3.4). Clip buffs are still admitted on clip enter and removed on clip exit.
- Data flow: source tables `buff`/`buff_rule`/`special_ability` → `config_converter/lower/` (`BuffLower`/`AbilityLower`/`LowerBuffShared`) → `conf/battle::{BuffDef,AbilityDef}` → `config.bin` → runtime interpreter (op / predicate / `ValueExpr`). Lowering (`Content/mugen/config/lower_report.txt`): buff 9337 rows (9203 lowered, 128 no-op, 6 unsupported); ability 854 rows (308 lowered, 546 no-op). No-op scope is artifact, crystal, and controllable-effect ops.
- Runtime battle tables are `conf::battle::*Def` (derived tables lowered by the converter; do not edit by hand). UI/rendering reads those defs directly (SkillDef `icon`, RoleDef `headImage`/`resFashion`/`tier`/`spineRelativePosition`, EffectDef `tier`/`spineRelativePosition`, BuffDef `presentation`).
- Golden equivalence: `mugen_sim_cli compare-scenario --all` (run from `TestsHeadless`) against `data/golden_summaries/`. Never edit a golden to make a scenario pass; list differences as proposals in a report. Buff goldens are `data/scenarios/buff_*.script` with coverage map `data/golden_summaries/buff_coverage.txt`. Player rows are `frame slot dir <Direction>` or `frame slot press|release|tap <Key>`; missing frames preserve state. Scripts may inject `frame buff <target> <buffId>` (DESIGN A.6; not written into `FrameInput`) and `frame cmd <revive|return>`; Boss warning expiry is determined by snapshot state, with no warning confirmation command. Manifest accepts optional 8th `copy` and 9th `professionId` columns.
- Monster AI (`sim/ai/`): `AiComponents.h`/`AiRules.h/.cpp`/`AiSystem.cpp` — rule table → `IntentComponent`, same cast/move path as players. `mugen_sim_cli run-ai-room <roomId> --frames N [--class 1-7] [--seed N] [--level N] [--stall N]` runs a full level with monster AI on.
- Rooms (`sim/room/`): `RoomComponents.h` obstacle/goods/portal/drop-table, `RoomRules.h/.cpp`, `RoomDirectorSystem.cpp`/`ObstacleSystem.cpp`/`InteractSystem.cpp`/`RoomTransferSystem.cpp` — PvE room state machine (waves, drops, portals, revive, KO) and PvP duel director.
- Presentation & read-only views (`sim/present/PresentationEvent.h`, `sim/present/PresentationSystem.cpp`, `sim/view/{WorldView,HudView,DebugView}.{h,cpp}` including pure `readProtectionOutline`, `sim/input/InputSampler.{h,cpp}`, `sim/replay/Replay.{h,cpp}` v16): `PresentationSystem` (P11.1) converts fact queues into `PresentationEvents` without touching `RngState`. `render/` and `Source/ui/` obey DESIGN P-7 (enforced by `check_rules.ps1`): they only include `World.h`, `WorldSetup.h`, `BattleBootstrap.h`, `present/PresentationEvent.h`, `view/*`, `input/*`, `net/*`, `rollback/*`, `replay/*`, never component headers.
- `HitImpact{bool critical}` is appended to `PresentationPayload`; `PresentationEvent.entity` is the target. Emit it once per internal `HitEvent` whose result is `HitResult::Hit`, including zero damage; Miss/Evade/NoDamage and DOT/Heal do not emit it. The reflected `PresentationEvents` queue participates in snapshot/hash and survives until the next P0. The new payload requires snapshot23/replay16 and rebuilding client and battle server; `WorldSetup`, its version-1 setup envelope, protobuf fields and config schemaHash are unchanged. Replay v16 uses the new complete world hash for `finalWorldHash`; it does not add a stored event stream.
- `LocalBattleMode` copies bootstrap and per-tick events into a client batch, delivers them in tick order through `WorldPresenter::presentEvents`, then clears the batch. A zero-tick render does not replay delivered events; sim queue lifetime is unchanged. Avatar feedback uses ordinary/critical short flashes with a render-only timing envelope composed with existing state intensity. The dedicated hit-flash shader brightens RGB only; existing state-intensity alpha semantics remain, and the original material object is restored exactly. Neither the client batch nor flash timing enters sim. Flash parameters are global initial values; appearance and comfort still need real-game visual acceptance. The 25 controlled hitstop probes are recorded in DESIGN §3.4; production pause rules are unchanged.
- Ghost starts immediately on role/effect clip entry (zero-valued typed Ghost cues count) and stops on exit; events remain diagnostic. Renderer ownership comes from pure `VisualEntityView.ghostActive` = current typed clip Ghost OR an actual acquired Crazy `BuffInstance.latched`, with `ghostSamplingPaused` = `PauseComponent.paused`. Crazy manually latches only on a real false→true grant, then releases once on End/Exit; lowering validates maxStacks=1 and empty persistent ops. Empty event batches, snapshots and rollback reconcile current Ghost facts. Protection outline is a pure non-reflected `view::readProtectionOutline` body/graft silhouette (independent wings/weapons/halos excluded); old SuperArmorBorder/WhiteFrame events remain diagnostic. WhiteFrame consumes Buff 159 only in fightTypes 7/25/8/32/35 (default 0 rejected). First surviving admitted active source is recomputed every present in live play and cold restore; delayed other-style activation can switch style and restart clocks, while same-style overlapping handover preserves clocks/opening. Cold restore restarts draw clocks because first-show/epoch is not reflected; a new paused occurrence on a retained hidden canvas may reuse the old image until unpaused. These queries themselves add no reflected layout; current snapshot23/replay16 comes from `HitImpact`.
- Networking & rollback (`sim/rollback/RollbackSession.{h,cpp}`, `sim/net/{NetCodec,LockstepAuthority,NetBattleSync}.{h,cpp}`): lockstep authority, adaptive-lead rollback session, and presentation event deduplication. `WorldSetup`/`PlayerSetup` are public structs with bare `camelCase` fields (no `m_class`; the creation class is derived from `roleId`). `WorldSetup` carries the initial/direct `roomId` and selected PvE `copyId` (0 for direct-room entry), not `mapKey` or `stageId`; initialization resolves maps from room/town config and derives stage forward from Copy. The NetCodec setup envelope is versioned.
- Skill entries & loadout: `PlayerSetup` carries `professionId` + `hotbarLeafIds` (dense in `hotbar_slot` order, 0 = empty). `mugen::loadout::validate` (`sim/skill/LoadoutRules.h`) is the only validation entry, called by `BattleBootstrap` and the battle server's `BattleRoom`; invalid loadouts are rejected, never replaced by the default. Profession chain and learned entries come from `conf/ProfessionRules.h`. `skill::rules::buildSkillBook(World&, Entity, const PlayerSetup&)` builds from `loadoutEntries` (basic actions, hotbar entries, learned off-hotbar command entries). `SkillBookComponent::entries` holds `SkillEntryKey{kind, value}` from `conf/SkillEntryKey.h`: `BasicAction` uses `EnumBasicAction`, `Hotbar` uses `HotbarSlotId`, `Command` uses the off-hotbar leaf id, `Monster` uses the zero-based config index, and `MonsterSpecial` uses `EnumMonsterSpecialSkill{Wake, Backup, Idle}`. `SkillRuntime::slot` remains a separate runtime index. Cast summaries use `basic:attack|sprint|dodge|crazy`, `hotbar:N`, `command:<leafId>` and `monster:N|wake|backup|idle`. Learned passive entries admit their `passiveBuffIds` at spawn. HUD reads `HudView::hotbarRows` / `basicActionRows` with typed keys.
- Leaf permissions: `baseSkill` marks 10050/10060/10070, 20050/20060/20070 and 40050/40060/40070 independently of equipped position. `ResetSkillCD` and cooling checks/expressions use the source leaf, retained by chain/crazy variants. `castWhileHit` is false on all current leaves; both cast availability and the hit FSM consult this permission, so hotbar position 9 has no implicit hit-breaking rule.
- Client (`LocalBattleMode`, `NetBattleMode`, `TownScreen`) and battle server (`AxmolFighter-Server/battle`) all compile and link `Source/mugen/sim/`.

## Input, commands and networking (phases 6–7)

- `InputDirection` is absolute 8-way + Neutral; `InputKey` is flags (Attack/Jump/Skill/Dodge/Crazy/Awaken bits 0–5, Hotbar1..12 bits 8–19, named HotbarAll/Any). `PlayerInput{slot, direction, held, pressed, released, lateSteps}` carries final state, frame-body edges and ordered late steps (`InputStep{direction, pressed, released}`, maximum `kMaxLateCarryFrames`=12). Absent input preserves state without edges/steps; explicit default input means Neutral/no held keys and must still pass prior-state validation. Same-frame taps set both edges and clear held. `NetCodec` rejects unknown keys, invalid directions, inconsistent edges or impossible/oversized step sequences; `isValidFrameInput` also rejects duplicate slots. With known prior held keys, each single edge must press an unheld key or release a held key; double edges preserve the prior level, and replaying steps plus body must produce final held.
- `InputSystem` owns `PlayerInputStateComponent`: direction, held, attack repeat phase, 32-entry direction-change/key-press history with frame/facing, ring indices and monotonic history serial. All enter snapshot/hash. `PlayerControlComponent.requests` holds only the current frame's ordered `InputRequest{direction, key, edge, historySerial}` list and is drained every frame. During pause/hitstop, `pending` is one latest cast request (new requests overwrite old; same-key Held preserves the original Pressed serial), with a bounded release-key mask and direction-change flag. These fields enter snapshot/hash. Resume consumes the latest request once, including an early release for HoldRelease; active-frame lateSteps remain ordered. `PlayerIntentSystem` forwards releases even without control and uses held direction each controllable non-casting frame; movement resumes after stun without another press.
- `input_rule` is exactly one row, id=1: positive `attackRepeatFrames` (6) and `commandStepFrames` (9). Attack repeats in sim every 6 held frames; other action/hotbar keys repeat each frame. Skill checks commands on Pressed only; Awaken is reserved. `InputSampler` only samples state/edges, with last-pressed priority for opposing directions; engine-specific `Source/ui/input/KeyBindings` owns physical defaults (arrows, X/C/Space/Z/V/B, A/S/D/F/G/H and Q/W/E/R/T/Y).
- `skill_leaf.command`/`commandPriority` → converter `conf::command::build` (`conf/CommandRules.*`) → `battle_command`/`CommandDef{id=leafId, skillId, steps, priority}`. Only arrows and `<Attack>`/`<Jump>`/`<Skill>` are accepted; no whitespace, max 8 steps, key ending required. Pack rejects passive/basicAction commands and identical steps within one base-class lineage, including sibling professions regardless of priority. Sim reads compiled steps only.
- `resolveKeyPress` is the single key interpretation entry: Released handles HoldRelease, Pressed tries commands before the key meaning, Held only repeats the key meaning. Match backward from the ending press, skip Neutral/unrequested diagonals, require requested diagonals and separate direction entries for `↓↓`, enforce the per-step time window, and lock facing to the first step. Candidates are learned active command leaves, equipped or not, preordered priority descending > steps descending > skill id ascending. First match that can cast wins; otherwise use the key meaning. Success advances `SkillBookComponent.commandHistoryFloor` past the triggering press to prevent reuse. Leaf 11012 is in tree 11 with `←↓→<Skill>`.
- `SkillCastComponent.castKey`/`nextCastKey`/`nextKeyReleased` preserve the originating key for HoldRelease, including release before a buffered cast starts; release switches to `SkillDef.releaseSequences`. Held repeats do not restart it. Current source data has no HoldRelease leaves; tests construct them. `skill_leaf.pvpForbidden` gates both hotbar and command casts in the shared cast-entry check used by `queryCastAvailability` / `prepareCast`.
- `LockstepAuthority` requires strictly increasing accepted source frames per slot, rejects duplicate/non-monotonic submissions, nonempty client `lateSteps`, lead >90, and input invalid against the last submitted held keys. Accepted state-only input returns true; false means rejected. `needsInput` skips redundant/non-increasing frames before decoding; sources outside the 64-frame statistics window still advance submitted frame/held and retain state without quality samples. Late <12-frame input becomes ordered `lateSteps` in the next tick. Consumption validates steps from the applied authority held state; unreplayable edges become state-only and count in `droppedInputs`, without blocking later submissions. Edge-free steps with unchanged direction are omitted. `InputSystem` consumes late direction/edges before the frame body and writes history in order; held repeat and attack phase advance only once in the body. Late ≥12-frame input drops edges but retains newest direction/held; missing frames preserve state with no edges/steps. `releaseSlot` clears pending input, resets the submitted frame to the current advanced frame and injects Neutral/held=0/released=last held next frame.
- `RollbackSession` predicts unchanged direction/held from the current world, with no edges or late steps; `samePlayerInput` compares ordered `lateSteps` as well, triggering rollback on a differing confirmation. `NetBattleSync::resync(frame, snapshot, sampler)` drops all pending local inputs, resets scheduling at the snapshot frame and calls `InputSampler::resetBaseline` with the local snapshot direction/held. Every server snapshot send first calls authority `rebaseSlot` to reset that slot's submitted frame/held to the world snapshot and clear future/carry input, for both desync and reconnect. Physical keys remain unchanged, so a still-held key emits a fresh press after a released snapshot. `lateSteps` is archived in NetCodec / replay v16, not directly in components or world snapshots.
- `Source/ui/input/KeyBindings` persists named bindings via Axmol `UserDefault` (`input.keyBindings`, `KEY_NAME=InputName` lines); GameScreen/TownScreen load them. Invalid/empty/duplicate/unknown data rejects the entire saved set, logs an English error and saves defaults. `KeyBindingsData` supports Axmol-free serialization tests. Mobile `BattleHudPanel` has fixed Attack/Jump/Dodge, dynamically discovered `skill0`..`skillN` template nodes (currently 12, matching `kHotbarPageNodeCount`) bound by `HudView::hotbarRows` / `hotbar_slot.page`, a UI-only page flip that is hidden on a single page and first releases held hotbar keys, Crazy, and hidden Awaken. Default `hotbar_slot` puts all 12 slots on page 1. Paging logic is covered by `HudPagingTest`; the page-flip screenshot is not visually verified. Rebinding UI remains deferred to settings.

## Prohibitions

In `core/` and `sim/`:

- Do not include engine, spine, imgui, or rapidjson headers.
- Do not use `float` or `double`. The exception is a function whose name says it converts for rendering.
- Do not call `rand()`, read the system clock, or order by pointer address.
- Do not put `std::unordered_map` or `std::unordered_set` in state that is serialized or that controls traversal order.
- Do not use `std::function`. Callbacks are function-pointer tables or `enum` plus `switch`.

Comments may be Chinese. Log, error, and assert strings are English. Comments must not name the reference product and must not contain a drive-letter path or a plan-document path.

## Binding code conventions

- C++ `class` non-public data members use the `m_` prefix; `struct` fields use bare `camelCase` names without `m_`. Restrict `struct` to public data aggregates (ECS components/singletons/events/views, config/IO records, value types, with at most lightweight helpers); types encapsulating private state, invariants, or resource lifecycles must be `class`.
- `MG_COMPONENT_LIST`, `MG_SINGLETON_LIST`, `MG_CONFIG_TABLES`, and `MG_DERIVED_TABLES` keep one entry per line inside `// clang-format off`.
- Comment every type, member variable, and function with a concise Chinese comment. Trivial accessors may omit one.
- In `core/` and `sim/`, do not use runtime exceptions for error handling. Use English `MG_ASSERT` plus `MG_LOG_E`; return `bool`, `std::optional`, or `nullptr` only when a caller must gracefully handle failure.
- Put readability first: use plain, explicit constructs; do not introduce clever templates or surprising implicit conversions.
- Mugen may run multiple instances in one server process: only process-wide read-only data may be singleton or static; per-battle mutable state must be owned by an instance.

No compatibility shim. Interfaces can change. Do not null-check a value the type system already proves. The only nullable lookups are `ECSManager::tryGet<T>()` and `Config::find<T>()`.

## ECS

- `Entity` is a generational handle. Index 20 bits, generation 12 bits, `0` is invalid. Freed slots recycle FIFO.
- Components are copyable reflected structs. No virtual functions, no owning pointers.
- `MG_COMPONENT_LIST` in `sim/Components.h` is the only component registry. `MG_SINGLETON_LIST` in `sim/Singletons.h` is the only singleton registry.
- `each<Ts...>()` walks in creation order. The upper bound is fixed when the walk starts, so entities created during the walk are not visited in the same frame.
- `destroy()` marks. `flushDestroyed()` recycles. `serialize`, `deserialize`, `clone`, and `hash` round-trip the manager.

## Monster AI

- Monster decisions are the constexpr rule table `kMonsterRules` in `sim/ai/AiRules.h`. Each row has up to three tests, one action, an optional alert flag and an optional cooldown. Add behaviour by adding a row, an `AiCondition` or an `AiAction`; do not add a tree.
- `AiSystem` selects the target, builds read-only facts, and writes `IntentComponent`. No decision is made during an attack. While a move runs, only a higher-priority row may preempt it.
- Casting is `queryCastAvailability(const World&, entity, skillIndex, CastSource)` (pure, no Buff/RNG/counter effects), `prepareCast` (validates the entry, fires `BeforePrepareSkill`, rechecks availability, then performs AI probability/check-CD/use-count effects), and `commitCast` (starts or buffers/switches the skill). `CastSource{PlayerKey, AiDirect, Command}` identifies the source; only `AiDirect` checks SkillAi. Player keys/commands share prepare/commit.
- AI does not simulate keys. During the AI phase, `castBest` sorts ready `Monster` entries by priority descending / original config index ascending, applies the pure query, and calls `prepareCast` in that order. All failures fall through to Chase/Wander in the same frame. The first success updates shared intervals with `completeCastSelection` and writes the prepared skill to `IntentComponent.aiCastCandidates[0]` / count 1; `castSpecial` prepares Wake/Idle the same way. `SkillRequestSystem` only calls `commitCast` and consumes the request even when a pending hit blocks commit. Preserve preparation order for RNG, check-CD and use counts; never prepare twice. Movement shares `RoleFsmSystem` / `LocomotionSystem` with players.
- `ChancePercent` must be the last test of its row, so failed tests never consume the random stream.
- `WorldSetup::aiEnabled` turns monster decisions off. It is archived with the setup so replay stays consistent.

## Config

- `MG_CONFIG_TABLES` in `conf/ConfigTables.h` is the runtime table registry (38 shared tables + 12 `MG_DERIVED_TABLES` in `conf/battle/`, including `BossWarningDef`). `MG_CONFIG_REFS` declares cross-table references among packed tables.
- 16 converter-only tables are registered in `AxmolFighter-Tools/config_converter/source/SourceTables.h` (`MG_SOURCE_TABLES`, plus `SourceRefs.h` and `BuffRules.h`): 12 battle tables (`skill`, `skill_hit`, `skill_ai`, `skill_change_system`, `action`, `action_effect`, `role`, `effect`, `ai`, `buff`, `buff_rule`, `special_ability`) plus `skill_slot_code`, `skill_judge_slot_code`, `boss_warning` and `ghost_color`. Pack reads them for reference checking and lowering; they are not serialized into `config.bin`.
- `ghost_color.lua` explicitly binds RGB to enabled classes through `create_role.roleId` and to listed role ids; optional `RoleDef.ghostColor` contains typed `GhostColor{RGB8}`. Current bindings are 3 classes + 199 nonclass roles = 202 (Swordman RGB(0,47,127)), with no suffix/modulo/owner inference. Crazy recipient coverage is limited to actual AI/profession skill chains -> clip buffs -> active typed Kids/Apply/Choice; current recipients: 3. Unsupported nonself routes are rejected; this is not all Buff admission roots. Current config schemaHash: `13061230570816910464`.
- Buff skill targets: `skill_slot_code` maps operation codes 1–19 for ModifyCDSkillNew/DisableSlots/the skill part of SealSkill; `skill_judge_slot_code` separately maps condition-175 codes 1–28. Both contain `{id, slot}` rows and share the converter-only rule in `lower/SkillSlotCodeLower.cpp`. Numbered command slots/groups and condition-243 JudgeTable (its own namespace, 1/2/3 or -1) lower to `SkillEntryKey{Command, 0}`, matching any off-hotbar command entry; other targets match exactly. `BuffOp::targets` / `Predicate::targets` carry typed keys. Unknown codes/names and anger P (operation 20 / condition 29) are rejected; artifact no-op ids remain artifact ids. Sim never decodes source slot names or numeric codes.
- A C++ struct is the schema. The packer matches Lua fields both ways and reports the path of every mismatch.
- `config.bin` starts with magic `MGCF`, a version, and a schema hash. A hash mismatch refuses to load. Derived `conf/battle::*Def` are packed into the same archive and participate in `schemaHash`.
- `Config::find<T>()` may return null. `Config::get<T>()` asserts and logs.

## Simulation step

- `sim::World::tick(const FrameInput&)` is the only frame step. Order is `kSchedule` (P0..P12).
- Position is `(x, y, z)`: horizontal, height, depth. Facing is `towardX` in `{-1, 1}`.
- Role state is a single `RoleStateId` plus derived status bits. Components may have non-virtual member functions over their own data; no owning pointers, no virtuals.

## Hit volumes

Combat overlap is a 3-axis world box. It is not a screen rectangle plus a separate radius test. Rules live in `sim/anim/HitboxRules.h`.

- World-box axes: X horizontal, Y depth (along transform Z), Z height (along transform Y). Height is `position.y + localZ * scale`. Do not fold `position.y + position.z` onto one vertical axis.
- Width and height come from the current `.box` rectangle, multiplied by spine scale, and mirrored on X when `towardX == -1`.
- `RoleDef.depth` / `EffectDef.depth` are derived while lowering config: `radius > 0 ? radius * 2 : 0`. There is no depth column in the lua tables. Runtime still uses this value and ignores the file depth.
- `.box` export writes a preview of that override so the editor matches the game shape. Local `size.y = round(2 * radius / spineScale)` and `pos.y = -size.y / 2`, because the editor draws the skeleton unscaled while the game scales width and height but not the overridden depth. The depth comes from a role that uses the skeleton, or from an effect when no role does. Several radii pick the most common depth, then the smallest id. A skeleton with no positive radius keeps `size.y = 10` and `pos.y = 0`.
- `depth > 0`: the depth interval is `[position.z - depth/2, position.z + depth/2)`, full length, unscaled, shared by every frame of that entity. `depth == 0`: use that frame's `.box` `size.y * scale`, origin `position.z + pos.y * scale`.
- A hit requires a positive-length overlap on all three axes (half-open: `start < end`). A zero-length interval never overlaps. Radius does not gate hits.
- Radius stays on the entity for movement, wall probes, obstacle depth push, and AI spacing.
- Contact is in Transform coordinates: x is the horizontal center of the overlap, y is the height center (box Z), z is the depth center (box Y). The hit spark is spawned at `{contact.x, contact.y, contact.z - 1}`. Hurt numbers stay on the screen: `{contact.x, contact.y + contact.z}` plus `hurtNumPos`.
- Obstacles, portals, and goods have no depth field. Their volume is a radius on X and depth, and a diameter of height starting at `position.y`.
- Debug boxes use the editor's oblique projection, sheared around the entity's own depth, and are drawn at the interpolated display offset (`PoseTrack::displayOffset`). Logic collision still uses the uninterpolated pose.
- Cross-entity references are `Entity` handles.
- The sim writes presentation events. It never calls rendering or audio. The presentation layer never writes sim state.
- One `Random` lives in the `RngState` singleton. Logic code does not construct another one.

## Tests

From the client repo:

```
pwsh TestsHeadless/run_headless_tests.ps1 [-Filter <doctest filter>] [-Config Release|Debug]
pwsh TestsHeadless/check_rules.ps1 [-Paths core,conf,avatar,sim]
```

`run_headless_tests.ps1` configures, builds, runs `mugen_sim_tests`, and returns its exit code. `check_rules.ps1` prints `file:line: rule` and returns non-zero on a violation. `mugen_sim_cli` commands: `run-summary`, `compare-summary`, `compare-scenario`, `run-ai-room`. Unit tests live in `TestsHeadless/sim_tests/` (core math/reflect/ECS, config/avatar, sim systems, buffs, typed skill entries/targets, input/commands/HoldRelease, AI, rooms, combo, presentation/views/town, rollback/lockstep/net). Snapshot23/replay16 validation passed headless Debug, all 74 scenario byte comparisons, `battle_tests` and rules; both battle targets and the macOS Release app/test target built, and selected engine suites passed. See the [root README](../../../README.md) for counts and the smoke timeout caveat, and [Client/AGENTS.md](../../AGENTS.md) for the exact engine filter command. These results do not complete real-game visual acceptance.

## VFS mount topology (client)

Headless tests and the client share keys under `/mugen/...` (absolute, or relative `mugen/...` which `VfsFileUtils` prefixes with `/` for VFS). Shared code uses `io::vfs()`.

| Mount | Role |
|---|---|
| `/` | Read-only Content (native dir on desktop; `content.vfs` archive if present on Android, else AssetManager) |
| `/user` | Writable native directory (`WriteTarget`) |

`io::setVfs` must run before `Config::load` / `AvatarAssetCache::load`. `ScenarioHarness` mounts both `/` and `/user`. Do not reference `res_zhcn`.
On Android, `content.vfs` holds most Content when packed; without it the AssetManager is still mounted at `/` so VFS paths work. `Content/native/` (videos under `native/video/`) is loose under `assets/native` (MediaPlayer needs native paths; game code keeps `video/...` via native search path). Audio can stay in the `.vfs`. Gradle: `CONTENT_VFS_PACK` in `proj.android/gradle.properties`.
