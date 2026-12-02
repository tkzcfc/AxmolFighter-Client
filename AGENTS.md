# AxmolFighter-Client

Game client written in C++ on Axmol (custom fork). It uses CMake, FairyGUI, protobuf-lite, yasio and Spine 3.4 (`MG_SPINE_USE_3_4=ON`). It also contains the shared battle core `Source/mugen`; see `Source/mugen/AGENTS.md`.

## Commands (Windows)
- Build: `pwsh build.ps1 [-Platform win32|osx|linux] [-Config Debug|Release]` (runs `axmol build`; platform defaults to the host OS). To generate the project only: `pwsh gen_project.ps1 [-Platform ...]`.
- Android signed APK/AAB: `pwsh build_apk.ps1 [-Arch arm64] [-Config Release] [-Aab]`. Keystore lives in `proj.android/keystore/` (`.jks` + `keystore.properties` are gitignored; auto-created on first run). Output is copied to `proj.android/dist/`.
- Run: `pwsh run.ps1 [-Config Debug|Release]`. The binary is in `build*/bin/AxmolFighter-Client/<cfg>/` (`.exe` on Windows, `.app` on macOS), and the working directory is `Content`.
- Offline mode: add `--offline-room=<roomId>`, `--offline-role=<roleId|class>`, `--autotest-frames=N`, `--hud-page=<N>` to the command line (Windows/Linux/macOS; parsed by `Source/LaunchOptions`). `run.ps1` forwards extra arguments, e.g. `pwsh run.ps1 -Config Debug --offline-room=<roomId>`.
- Tests: `axmol build -p win32 -xc -D_AX_TESTS=ON` (doctest, in `Tests/`).
- Headless tests: `pwsh TestsHeadless/run_headless_tests.ps1 [-Filter <doctest-filter>] [-Config Release|Debug]` builds and runs `mugen_sim_tests` (Release: 460 / Debug: 461 cases, including typed skill entries/buff targets, input sampling/state, command matching and HoldRelease).
- Check rules: `pwsh TestsHeadless/check_rules.ps1 [-Paths core,conf,avatar,sim]`.
- Sim CLI: `mugen_sim_cli run-summary --scenario <name> --crit min|max`, `mugen_sim_cli compare-summary <golden> <actual>`, `mugen_sim_cli compare-scenario (--scenario <name> --crit min|max | --all)`, `mugen_sim_cli run-ai-room <roomId> --frames N`.
- Format: `format_code.ps1` (clang-format). It skips `Source/3rd` and the generated `*.pb.*` files.
- Sources are collected with GLOB `CONFIGURE_DEPENDS`, so **re-run configure after adding files**.

## Layout
| Path | Contents |
|---|---|
| `Source/AppDelegate.cpp`, `MainScene.cpp`, `AppContext.cpp` | Entry points |
| `Source/net/` | yasio networking and **generated** `.pb.*` files (don't hand-edit; regenerate with Tools/protoc) |
| `Source/ui/` | FairyGUI code, `gameui` namespace (avoids clashing with `ax::ui`) |
| `Source/mugen/` | Shared battle core (`core`, `conf`, `avatar`, `sim`, `render`); client unconditionally compiles `Source/mugen/sim/` (`mugen::sim`). See `Source/mugen/AGENTS.md` |
| `Source/resource/` | Generic async resource loader, `gameres` namespace; see the "资源加载器" section in the root README.md |
| `Source/3rd/` | protobuf、spine 3.4、vfs（vendored 运行时，编进客户端/战斗服/TestsHeadless；客户端 `VFS_WITH_AXMOL=1`）。不要改 3rd 源码 |
| `Content/` | Runtime assets. `Content/mugen/config/config.bin` is generated. 启动时把 `Content` 挂到 VFS 虚根 `/`，`VfsFileUtils` 接管引擎 FileUtils；配置与业务 IO 写 `/mugen/...`。axslc 仍走原生搜索路径。  `Content/native/` stays outside `.vfs` (e.g. video). |

## Input boundary

`Source/ui/input/KeyBindings` maps physical keys into `mugen::sim::InputSampler`, shared by local battle, net battle and town. Defaults: arrows move; X Attack, C Jump (currently Sprint), Space Skill, Z Dodge, V Crazy, B Awaken (reserved); A/S/D/F/G/H Hotbar1..6 and Q/W/E/R/T/Y Hotbar7..12. HUD/joystick callbacks supply press/release state. The sampler emits direction/held/pressed/released; authority-confirmed `PlayerInput` additionally carries ordered `lateSteps` (`InputStep{direction, pressed, released}`, maximum 12), consumed before the frame body. Missing input preserves direction/held without repeating edges or steps. Authority accepts only strictly increasing source frames per slot, rejects duplicate/non-monotonic submissions, client-injected `lateSteps`, and edges invalid against previously submitted held keys; input late by ≥12 frames keeps only direction/held. `RollbackSession` predicts unchanged state and compares `lateSteps` too. `NetBattleSync::resync(frame, snapshot, sampler)` drops pending local inputs and resets `InputSampler::resetBaseline` from the local snapshot direction/held without changing physical keys. Repeat timing and command recognition belong to sim. Snapshot version is 18 and `.mgrp` replay is v12; see `Source/mugen/AGENTS.md` / `DESIGN.md` for the shared contract.

`KeyBindings::save/load/resetToDefault` persists the whole set in Axmol `UserDefault` under `input.keyBindings` as `KEY_NAME=InputName` lines. GameScreen and TownScreen load at startup. Invalid/empty data, duplicate physical keys, unknown physical keys or unknown logical inputs reject the entire saved set, log an English error, and overwrite storage with defaults; no partial merge. `KeyBindingsData` owns the Axmol-free defaults/serialization/validation used by headless `KeyBindingsTest`. The rebinding UI is deferred to settings.

Mobile HUD: fixed bottom-right Attack/Jump/Dodge, dynamically discovered `skill0`..`skillN` template nodes (currently 12, matching `kHotbarPageNodeCount`), a page-flip button hidden when there is only one page, Crazy (`InputKey::Crazy`) and a hidden Awaken placeholder. `HotbarPager` groups `HudView::hotbarRows` by `hotbar_slot.page`, binds global `hotbarKey(index)` values and hides unused skill nodes. Default `hotbar_slot` puts all 12 slots on page 1. Paging is UI-only; it releases held hotbar keys before rebinding. Cooldowns come from `HudView`. `HudPagingTest` covers same-page mapping, paging and release logic; the page-flip screenshot has not been visually verified.

Shared casting uses pure `queryCastAvailability` → `prepareCast` (prepare Buff and AI attempt effects) → `commitCast`, with `CastSource{PlayerKey, AiDirect, Command}`. AI queries and prepares candidates in priority/config order during selection, falling through to movement in the same frame when all attempts fail. It writes one prepared request in `IntentComponent.aiCastCandidates[0]` (count 0 or 1); `SkillRequestSystem` only commits it and never repeats probability/counter effects. Player pause/hitstop buffering uses a single latest `PlayerControlComponent.pending` cast request; frame-local `requests` stay ordered, and bounded release/direction state preserves HoldRelease. All pending state enters snapshot/hash. Skill books, HUD and debug views use `SkillEntryKey{kind, value}` (`BasicAction`, `Hotbar`, `Command`, `Monster`, `MonsterSpecial`). Buff targets are lowered to these keys by the converter. `skill_leaf.baseSkill` controls base-skill cooldown membership independently of loadout position; `castWhileHit` controls both cast availability and the hit-state transition (currently false on all leaves). See the shared-core docs for SkillAi ordering and snapshot details.


## VFS mount topology

| Platform | Mount | Backend | Flags |
|---|---|---|---|
| Desktop (Win/Linux/macOS) | `/` | `mountNative` → real Content root (`getDefaultResourceRootPath()`) | ReadOnly |
| Android | `/` | `assets/content.vfs` archive if present, else `AndroidAssetBackend` (AssetManager). **Never** `mountNative("/", "assets/")` | ReadOnly |
| All | `/user` | `mountNative` → `getNativeWritableAbsolutePath()` | WriteTarget |

`VfsFileUtils::install()` sets `_defaultResRootPath = "/"`, `_writablePath = "/user/"`, and `getNativeWritableAbsolutePath()` remains the real OS writable directory for modules that bypass FileUtils (audio `realPath`, etc.). VFS resolution does **not** walk Axmol search paths: non-absolute paths are slash-normalized and prefixed with `/` before VFS lookup (e.g. `mugen/xxx.png` → `/mugen/xxx.png`), so relative keys work whether `/` is `content.vfs` or Android AssetManager. Absolute `/mugen/...` keys still work. Paths under `native/` skip VFS and use platform FileUtils; `install()` also `addSearchPath("native")` on `m_native` so game code can keep `video/xxx.mp4`. On other VFS misses (and native absolute paths), fall back to native FileUtils with the **original** path. Shared code keeps using `io::vfs()`. The deleted `res_zhcn` tree must not be re-added as a search path.
Android packaging: with `CONTENT_VFS_PACK=true` (`proj.android/gradle.properties`), most of `Content/` is packed into `assets/content.vfs`; `Content/native/` (e.g. `native/video/`) is copied loose to `assets/native` because MediaPlayer needs native `file://` paths. Audio may stay inside the `.vfs`. See `Tools/pack_content_vfs.md`.
