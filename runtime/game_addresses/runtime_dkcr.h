// Donkey Kong Country Returns HD: no addresses yet. These are Link's Awakening's names (LAS features still compile
// against them) with every value 0: DKCR has no code patches (tools/patches.py), so nothing hooks these sites.
// Remove a name once the LAS feature that uses it is removed; add DKCR's own addresses as they are found.
// An X-macro list (no include guard): included with GA_ADDR(name, value) defined (runtime/game_addresses.h).

GA_ADDR(CHAMBER_MGR,                      0x0)
GA_ADDR(CHAMBER_CTOR,                     0x0)
GA_ADDR(CHAMBER_PREPARE,                  0x0)
GA_ADDR(CHAMBER_START_LOCATOR,            0x0)
GA_ADDR(GUEST_NEW,                        0x0)
GA_ADDR(PANEL_CATALOGUE,                  0x0)
GA_ADDR(PANEL_LOOKUP,                     0x0)
GA_ADDR(PLAYER_STATUS_PTR,                0x0)
GA_ADDR(GAME_MGR,                         0x0)
GA_ADDR(SCENE_LOCK,                       0x0)
GA_ADDR(SPAWN_HOLE,                       0x0)
GA_ADDR(HOLE_LIST_INIT,                   0x0)
GA_ADDR(CREATE_ACTOR,                     0x0)
GA_ADDR(STR_POOL,                         0x0)
GA_ADDR(STR_POOL_INIT,                    0x0)
GA_ADDR(SP_RELEASE,                       0x0)
GA_ADDR(WEAK_RELEASE,                     0x0)
GA_ADDR(PLAYER_COLLISION_VT,              0x0)
GA_ADDR(FLAG_PTR,                         0x0)
GA_ADDR(FLAG_CAP,                         0x0)
GA_ADDR(LIVE_SAVE,                        0x0)
GA_ADDR(HUD_SETUP,                        0x0)
GA_ADDR(COMPANION_SPAWN,                  0x0)
GA_ADDR(COMPANION_LEAVE,                  0x0)
GA_ADDR(ACTOR_KILL,                       0x0)
GA_ADDR(ACTOR_REGISTRY,                   0x0)
GA_ADDR(TREE_BONK,                        0x0)
GA_ADDR(LINK_HIT_FILTER,                 0x0)
GA_ADDR(LINK_DAMAGE_CB,                  0x0)
GA_ADDR(BUZZBLOB_ATTACK,                 0x0)
GA_ADDR(LINK_DEFENCE,                    0x0)
GA_ADDR(ADD_ITEM,                         0x0)
GA_ADDR(BUFF_MUSIC_START,                 0x0)
GA_ADDR(BUFF_MUSIC_STOP,                  0x0)
GA_ADDR(PLAY_SYSTEM_SE,                   0x0)
GA_ADDR(SINKING_SWORD_VTABLE,             0x0)
GA_ADDR(ITEM_HEART_PIECE_VTABLE,          0x0)
GA_ADDR(AREA_EVENT_TRIGGER,               0x0)
GA_ADDR(SAVE_SCAN_BEGIN,                  0x0)
GA_ADDR(SAVE_SCAN_END,                    0x0)
GA_ADDR(MAIN_CODE_SCAN_END,               0x0)
GA_ADDR(MAIN_IMAGE_SCAN_END,              0x0)
GA_ADDR(SDK_SYSTEM_OBJECT,                0x0)
GA_ADDR(LANMOLA_START,                    0x0)
GA_ADDR(EVENT_RES_MGR,                    0x0)
GA_ADDR(EVENT_RES_LOAD,                   0x0)
GA_ADDR(EVENT_RES_WAIT,                   0x0)
GA_ADDR(EVENT_FLOW_HANDLE,                0x0)
GA_ADDR(EVENT_REQUEST_NEW,                0x0)
GA_ADDR(EVENT_REQUEST_PREPARE,            0x0)
GA_ADDR(EVENT_MGR,                        0x0)
GA_ADDR(EVENT_SUBMIT,                     0x0)
GA_ADDR(STRING_COMMON_FLOW,               0x0)
GA_ADDR(HINOX_VTABLE,                     0x0)
GA_ADDR(HINOX_CHANGE_STATE,               0x0)
GA_ADDR(SMASHER_VTABLE,                   0x0)
GA_ADDR(SMASHER_CHANGE_STATE,             0x0)
GA_ADDR(AVALAUNCH_VTABLE,                 0x0)
GA_ADDR(AVALAUNCH_CHANGE_STATE,           0x0)
GA_ADDR(ROLLING_BONES_VTABLE,             0x0)
GA_ADDR(ROLLING_BONES_CHANGE_STATE,       0x0)
GA_ADDR(GOHMA_VTABLE,                     0x0)
GA_ADDR(GOHMA_CHANGE_STATE,               0x0)
GA_ADDR(BLAINO_VTABLE,                    0x0)
GA_ADDR(BLAINO_CHANGE_STATE,              0x0)
GA_ADDR(CUE_BALL_VTABLE,                  0x0)
GA_ADDR(CUE_BALL_CHANGE_STATE,            0x0)
GA_ADDR(LANMOLA_VTABLE,                   0x0)
GA_ADDR(LANMOLA_CHANGE_STATE,             0x0)
GA_ADDR(MASTER_STALFOS_VTABLE,            0x0)
GA_ADDR(MASTER_STALFOS_CHANGE_STATE,      0x0)
GA_ADDR(SHADOW_LINK_VTABLE,              0x0)
GA_ADDR(TAILOR_PREPARE,                  0x0)
GA_ADDR(TAILOR_PLAY,                     0x0)
GA_ADDR(STRING_OTHER,                    0x0)
GA_ADDR(STRING_SIGN,                     0x0)
GA_ADDR(ENEMY_LIFE_VTABLE,               0x0)
GA_ADDR(MAIN_CODE_SIZE,                  0x0)
GA_ADDR(DELEGATE_JOB_VTABLE_LIVE,         0x0)
GA_ADDR(DELEGATE_JOB_VTABLE_BASE,         0x0)
// DKCR: the cheats (runtime/hle/cheats.c). The game's dk3ds.Globals class: the slot its code loads the class from
// (an odd tag until the game first uses it), and in the class, whether its static constructor has run and its
// static fields. In those: g_invincibility_hack, g_infinite_crash_guard and sUnlockAllForCheater (the developers'
// switches: a hit takes no hearts, a crash guard is always there, every extra is unlocked) and
// gpGameState (a GameStateProfileData). That one's mPlayerState (a CPlayerState), and in it the int arrays
// mInventoryCount, mInventorySave (the kept copy a level starts from) and mInventoryCapacity (by NPlayerState.EItemType).
GA_ADDR(GLOBALS_CLASS_SLOT,               0x700695b2c0)
GA_ADDR(CLASS_CCTOR_DONE,                 0xe4)
GA_ADDR(CLASS_STATICS,                    0xb8)
GA_ADDR(GLOBALS_INVINCIBLE,               0x825)
GA_ADDR(GLOBALS_CRASH_GUARD,              0x824)
GA_ADDR(GLOBALS_UNLOCK_EXTRAS,            0x5c0)
GA_ADDR(GLOBALS_PROFILE,                  0xa68)
GA_ADDR(PROFILE_PLAYER_STATE,             0x80)
GA_ADDR(PLAYER_INV_COUNT,                 0x10)
GA_ADDR(PLAYER_INV_KEPT,                  0x18)
GA_ADDR(PLAYER_INV_CAPACITY,              0x20)
// UnityEngine.Time get_timeScale / set_timeScale (the game speed cheat)
GA_ADDR(TIME_GET_SCALE,                   0x700504e320)
GA_ADDR(TIME_SET_SCALE,                   0x700504e380)
// dk3ds.CMapManager (the world map; the All levels cheat): the class slot, Instance in its static fields, and its Lists
// of IScriptObject mAreaNodeIds, mAreaPathIds and mIslandAreaIds, each with its script in m_handler: a CScriptAreaNode
// (a level), CScriptAreaPath or CScriptIslandArea (a world). Their state, and the functions that open them as the map
// does without its animations: CScriptIslandArea.SetAvailable, CScriptAreaNode.ISAN_SetAvailableSilently and
// SetHidden, CScriptAreaPath.Unlock
GA_ADDR(MAP_MANAGER_CLASS_SLOT,           0x70069599a8)
GA_ADDR(MAP_MANAGER_INSTANCE,             0x10)
GA_ADDR(MAP_AREA_NODES,                   0x80)
GA_ADDR(MAP_AREA_PATHS,                   0x88)
GA_ADDR(MAP_ISLAND_AREAS,                 0x90)
GA_ADDR(SCRIPT_OBJECT_HANDLER,            0xd0)
GA_ADDR(ISLAND_AREA_INITIALIZED,          0x18)
GA_ADDR(ISLAND_AREA_AVAILABLE,            0x19)
GA_ADDR(ISLAND_AREA_SET_AVAILABLE,        0x7002bad8f0)
GA_ADDR(AREA_NODE_INITIALIZED,            0x1c)
GA_ADDR(AREA_NODE_AVAILABLE,              0x1d)
GA_ADDR(AREA_NODE_SET_AVAILABLE_SILENTLY, 0x7002ba6d50)
GA_ADDR(AREA_NODE_HIDDEN,                 0x22)
GA_ADDR(AREA_NODE_SET_HIDDEN,             0x7002ba62c0)
GA_ADDR(AREA_PATH_LOCKED,                 0x30)
GA_ADDR(AREA_PATH_PADLOCKED,              0x31)
GA_ADDR(AREA_PATH_UNLOCK,                 0x7002ba84d0)
// A level's opening scene (drop_spent_unlock_scene): CMapManager mUnlockAreaNodeId (the IScriptObject of the level the
// map is opening) and mVictoryAnimationRequest (its opening plays a scene), an IScriptObject's m_data (its links),
// m_connection_target (where each link goes) and m_active, and the class slot of dk3ds.ScriptModule, whose static
// field holds every IScriptObject of the loaded level
GA_ADDR(MAP_UNLOCK_AREA_NODE,             0x30)
GA_ADDR(MAP_VICTORY_ANIMATION_REQUEST,    0xb1)
GA_ADDR(SCRIPT_OBJECT_DATA,               0x38)
GA_ADDR(SCRIPT_OBJECT_TARGETS,            0x58)
GA_ADDR(SCRIPT_OBJECT_ACTIVE,             0xa8)
GA_ADDR(SCRIPT_OBJECTS_CLASS_SLOT,        0x700695e678)
// Online play and the determinism tests (runtime/hle/det.c): Globals g_tick (the game's tick: it stops while a scene
// loads), g_random_info and seeds (its random numbers: generators and their seeds), g_all_player_list (the players'
// List<IScriptObject>, as ScriptGetPlayer reads it), and an IScriptObject's m_frame (its matrix: the position in
// floats 9-11) and m_editor_id
GA_ADDR(GLOBALS_TICK,                     0x4a0)
GA_ADDR(GLOBALS_RANDOM_INFO,              0x548)
GA_ADDR(GLOBALS_SEEDS,                    0x550)
GA_ADDR(GLOBALS_PLAYERS,                  0xd70)
GA_ADDR(SCRIPT_OBJECT_FRAME,              0x68)
GA_ADDR(SCRIPT_OBJECT_EDITOR_ID,          0x128)
// Picking a world (finish_world_switch): CMapManager mPath (the paths DK is to walk), mTokenAreaNodeId (the level
// IScriptObject DK stands on), mLastZoomedAreaId (the world shown), mIslandState and mZoomRequest, a level's
// mCompleted, and the two functions the map puts DK on a level with: SetCurrentAreaNode, SetTokenAreaNodeId
GA_ADDR(MAP_PATH,                         0x10)
GA_ADDR(MAP_TOKEN_AREA_NODE,              0x38)
GA_ADDR(MAP_LAST_ZOOMED_AREA,             0x68)
GA_ADDR(MAP_ISLAND_STATE,                 0x98)
GA_ADDR(MAP_ZOOM_REQUEST,                 0xa5)
GA_ADDR(AREA_NODE_COMPLETED,              0x1e)
GA_ADDR(MAP_SET_CURRENT_AREA_NODE,        0x7002b7c440)
GA_ADDR(MAP_SET_TOKEN_AREA_NODE,          0x7002b879a0)
// DKCR: Unity's Camera (runtime/hle/hooks.c): ResetAspect (the aspect from its target and viewport, what Unity does
// when the window changes size), the aspect, and whether the aspect is automatic (ResetAspect sets it, a script
// setting camera.aspect clears it).
GA_ADDR(CAMERA_RESET_ASPECT,              0x7000b9afc4)
GA_ADDR(CAMERA_ASPECT,                    0x4e0)
GA_ADDR(CAMERA_ASPECT_AUTO,               0x512)
// DKCR: the cloud transition's camera (dk3ds.UnityCloudTransitionAdapter, runtime/hle/hooks.c): its LateUpdate, which
// puts the camera in the current camera's stack while it's an overlay, the game's own two functions that make it a
// base camera (drawn by itself) or an overlay, m_isOverlay and m_currentActiveCamera; and Behaviour.isActiveAndEnabled
GA_ADDR(CLOUD_LATE_UPDATE,                0x7002d6e6b0)
GA_ADDR(CLOUD_SET_CAMERA_AS_BASE,         0x7002d6dd70)
GA_ADDR(CLOUD_SET_CAMERA_AS_OVERLAY,      0x7002d6e5f0)
GA_ADDR(CLOUD_IS_OVERLAY,                 0x90)
GA_ADDR(CLOUD_ACTIVE_CAMERA,              0x98)
GA_ADDR(BEHAVIOUR_IS_ACTIVE_AND_ENABLED,  0x70050335c0)
// DKCR: Controller Selection's Details page title (runtime/hle/hooks.c): LocalizationTarget's SetLocalizationKey (a text
// set from the game's texts, called through its vtable) and SetNonTranslationText (one set as it is); TMP_Text.m_text
GA_ADDR(LOC_SET_KEY,                      0x7002d98ac0)
GA_ADDR(LOC_SET_PLAIN_TEXT,               0x7002d9afa0)
// DKCR: the HUD in a level (runtime/hle/hud.c): InGameHudUnityAdapter's InGameHudUpdate, InGameHudOnPause and
// InGameHudOnUnpause (delegates the game calls each frame in play, and as it pauses and goes on) and its
// m_gameplayUIController; GameplayUIController's parts - m_offscreenIndicatorControllerGO (the bubble a player off
// screen is shown in), m_basePanelGO (the hearts, items and counters), the HealthPanelController and its own
// CanvasGroup (the CanvasGroup type comes from it), m_secretUIController (the bonus room's timer and count) - and the
// Unity functions the parts are given a CanvasGroup of ours with
GA_ADDR(HUD_UPDATE,                       0x7002e444e0)
GA_ADDR(HUD_ON_PAUSE,                     0x7002e448d0)
GA_ADDR(HUD_ON_UNPAUSE,                   0x7002e44ba0)
GA_ADDR(HUD_UI_CONTROLLER,                0x20)
GA_ADDR(UI_OFFSCREEN_PANEL,               0x28)
GA_ADDR(UI_BASE_PANEL,                    0x30)
GA_ADDR(UI_HEALTH_PANEL,                  0x70)
GA_ADDR(UI_SECRET_CONTROLLER,             0xb8)
GA_ADDR(HEALTH_PANEL_CANVAS_GROUP,        0x38)
GA_ADDR(OBJECT_GET_TYPE,                  0x7004be8340)
GA_ADDR(COMPONENT_GET_GAME_OBJECT,        0x7005034770)
GA_ADDR(GAME_OBJECT_GET_COMPONENT,        0x7005034c80)
GA_ADDR(GAME_OBJECT_ADD_COMPONENT,        0x700503c110)
GA_ADDR(CANVAS_GROUP_GET_ALPHA,           0x70054f2c20)
GA_ADDR(CANVAS_GROUP_SET_ALPHA,           0x70054f2d40)
// DKCR: Always Rambi (runtime/hle/cheats.c): Globals.g_rambi, the level's only Rambi (an IScriptObject, 0 while there's
// none); RambiCrate.DieAndDeactivate and mIsAlive; basePlayer.Teleport, IsOnGround, mScriptData, mControllerModule,
// mMountModule and mAlive; CPlayerModuleMount.MountRider and HasAnyRider
GA_ADDR(GLOBALS_RAMBI,                    0xd80)
GA_ADDR(RAMBI_CRATE_DIE,                  0x7002c5bd60)
GA_ADDR(RAMBI_CRATE_ALIVE,                0x38)
GA_ADDR(PLAYER_TELEPORT,                  0x7002981220)
GA_ADDR(PLAYER_IS_ON_GROUND,              0x7002980310)
GA_ADDR(PLAYER_CONTROLLER,                0x1b8)
GA_ADDR(PLAYER_MOUNT_MODULE,              0x1c0)
GA_ADDR(PLAYER_DATA,                      0x40)
GA_ADDR(PLAYER_ALIVE,                     0x11d)
GA_ADDR(MOUNT_RIDER,                      0x7002a20d00)
GA_ADDR(MOUNT_HAS_ANY_RIDER,              0x7002a1c640)
// DKCR: Always Rambi in every level (runtime/hle/cheats.c): IScriptObject.ISO_SetFrame (the frame by reference) and
// ProcessMessage(message, sender, originator); KONGPlayer.Player_ForceDismount and GetMaster (what DK rides);
// CPlayerController.mContext.mGrabHeld (the context is a struct, inline at +0x18)
GA_ADDR(SCRIPT_OBJECT_SET_FRAME,          0x7002bd1380)
GA_ADDR(SCRIPT_OBJECT_MESSAGE,            0x7002bd4fd0)
GA_ADDR(PLAYER_FORCE_DISMOUNT,            0x70028ca580)
GA_ADDR(PLAYER_GET_MASTER,                0x700285d0c0)
GA_ADDR(CONTROLLER_GRAB_HELD,             0x5c)
// DKCR: Super Kong look (runtime/hle/cheats.c): CSinglePlayerGameMode and CMapGameMode IGM_UseAlternatePlayerSkin
// (the levels' and the world map's answer; the Super Guide's game mode says yes)
GA_ADDR(LEVEL_ALT_SKIN,                   0x7002bb37c0)
GA_ADDR(MAP_ALT_SKIN,                     0x7002b77fa0)
// ... the HUD's Super Kong head: CSinglePlayerGameMode.IGM_GetGameType4CC, asked by
// CharacterHealthPanel.ChangeToActiveHeadDisplay and CharacterTypeSetter.SetForSecondaryCharacter .. SetForCranky
// (the partner's Super Guide icon; 1.1.0 only), each [start, end)
GA_ADDR(LEVEL_GAME_TYPE,                  0x7002bb3990)
GA_ADDR(HUD_HEAD_FN,                      0x7002c12300)
GA_ADDR(HUD_HEAD_FN_END,                  0x7002c125c0)
GA_ADDR(HUD_PARTNER_FN,                   0x7002db4410)
GA_ADDR(HUD_PARTNER_FN_END,               0x7002db4cb0)
GA_ADDR(HUD_PARTNER_DIXIE_FN,             0x7002db4880)  // (SetForDixie, after SetForDiddy)
// ... and the hint pig's bubbles: KongTextPane.Awake, KongHeadSetActive
GA_ADDR(HINT_HEAD_FN,                     0x7002da6f00)
GA_ADDR(HINT_HEAD_FN_END,                 0x7002da7160)
// a scene's load, its coroutine (runtime/hle/load_ahead.c): SceneLoader.LoadSceneWithTieWipeTransition's MoveNext
GA_ADDR(LOAD_SCENE_MOVE_NEXT,             0x700238cce0)
// the DK tie wipe's first frame (runtime/hle/hooks.c): UnityEngine.Time.get_deltaTime, Animancer
// AnimancerState.set_TimeD
GA_ADDR(TIME_DELTA,                       0x700504e0e0)
// Unity's clock while recording (runtime/hle/hooks.c clock_update): its TimeManager's update (once a frame, called
// through its vtable), in the TimeManager the unscaled time so far and the origin it's counted from (RationalTimes: int64 count, uint32
// denominator and numerator of a tick),
// and the engine's own UnityEngine.Time::set_captureDeltaTime
GA_ADDR(TIME_UPDATE,                      0x7000a30130)
GA_ADDR(TIME_UNSCALED,                    0xa8)
GA_ADDR(TIME_ORIGIN,                      0x190)
GA_ADDR(TIME_RATIONAL,                    1)
GA_ADDR(TIME_SET_CAPTURE_DELTA,           0x7001aa61e0)
GA_ADDR(ANIMANCER_SET_TIME,               0x70020eef00)
// ... its path on a wide picture: Animancer AnimancerComponent.Evaluate, UnityEngine Component.get_transform,
// Transform.get_position and set_position
GA_ADDR(ANIMANCER_EVALUATE,               0x70020dc690)
GA_ADDR(COMPONENT_GET_TRANSFORM,          0x7005034570)
GA_ADDR(TRANSFORM_GET_POSITION,           0x7005053a80)
GA_ADDR(TRANSFORM_SET_POSITION,           0x7005053bc0)
// ... and the rest that reaches the sides of a wide picture (runtime/hle/wide_picture.c): UnityEngine.UI
// Image.OnPopulateMesh (called through its vtable), Transform.get_/set_localPosition and localScale
GA_ADDR(IMAGE_POPULATE_MESH,              0x70051f2440)
GA_ADDR(RAW_IMAGE_POPULATE_MESH,          0x7005510590)
GA_ADDR(TRANSFORM_GET_LOCAL_POSITION,     0x7005053cf0)
GA_ADDR(TRANSFORM_SET_LOCAL_POSITION,     0x7005053e30)
GA_ADDR(TRANSFORM_GET_LOCAL_SCALE,        0x7005054e60)
GA_ADDR(TRANSFORM_SET_LOCAL_SCALE,        0x7005054fa0)
// ... the world map's sea: where its points are in the player's sharedassets3.assets (a place in the file)
GA_ADDR(SEA_POINTS,                       0x12a318)
GA_ADDR(GLOBALS_SPHERE_TESTER,            0xdb0)  // Globals.g_sphere_tester
GA_ADDR(CREATURE_SCREEN_DISTANCES,        0x700249d490)  // Creature.GetDespawnFrustumDistances(out, out)
GA_ADDR(MODEL_PRE_DRAW,                   0x7002b26370)  // ModelComponent.PreDraw(dt, sphere tester, camera)
GA_ADDR(ANIMATION_PRE_DRAW,               0x7002b1b3b0)  // AnimationComponent.PreDraw(the same)
GA_ADDR(DRAWABLES_PRE_DRAW,               0x7002b23850)  // DrawableSystem.ISPD_PreDraw(dt)
GA_ADDR(OBJECT_INSTANTIATE,               0x7005046200)  // Object.Instantiate(original)
GA_ADDR(TRANSFORM_SET_PARENT,             0x7005055750)  // SetParent(parent, worldPositionStays)
GA_ADDR(TRANSFORM_SET_LOCAL_ROTATION,     0x70050546d0)
GA_ADDR(TRANSFORM_GET_CHILD,              0x7005057d40)
GA_ADDR(TRANSFORM_CHILD_COUNT,            0x70050570d0)
GA_ADDR(RENDERER_GET_BOUNDS,              0x7004fed680)
GA_ADDR(RENDERER_GET_ENABLED,             0x7004fee910)
GA_ADDR(RENDERER_GET_MATERIAL,            0x7004ff0920)  // get_sharedMaterial
GA_ADDR(RENDERER_GET_MATERIALS,           0x7004ff0ba0)  // get_sharedMaterials
GA_ADDR(RENDERER_SET_MATERIALS,           0x7004ff0c50)  // set_sharedMaterials
GA_ADDR(TRANSFORM_INVERSE_POINT,          0x7005056fa0)  // InverseTransformPoint
GA_ADDR(RENDERER_IN_STATIC_BATCH,         0x7004fefcf0)  // Renderer.get_isPartOfStaticBatch
GA_ADDR(GAME_OBJECT_GET_TRANSFORM,        0x700503c2a0)
GA_ADDR(GAME_OBJECT_SET_ACTIVE,           0x700503c700)
// ... the loading screen's Kongs: Globals.spWorldTransManager -> m_UnityCWorldTransManagerAdapter (+0x10), its
// m_kongModel and the partners after it (Diddy, Dixie), mrModelObject.SetModelSkin and m_CurrentSkin
GA_ADDR(GLOBALS_WORLD_TRANS,              0xb10)
GA_ADDR(LOADING_MODELS,                   0x68)
GA_ADDR(LOADING_MODEL_COUNT,              3)
GA_ADDR(MODEL_SET_SKIN,                   0x7002cc6b10)
GA_ADDR(MODEL_CURRENT_SKIN,               0x22a)
// ... the death screen's Kongs: TikiDeathTransitionTextureManager's class slot (Instance, its first static),
// m_modelsController (+0x58) and DeathTransitionModelsController.m_kongModel and the partners after it
GA_ADDR(DEATH_SCREEN_CLASS_SLOT,          0x700695f600)
GA_ADDR(DEATH_SCREEN_MODELS,              0x48)
// DKCR: the levels' LevelMain in their scene files (runtime/hle/rambi_levels.c): where its ScriptObjectDataFile's
// layer list starts (after m_WorldID, five PPtrs, m_IsWorldMap and static_model; 1.0.0's LevelMain has four PPtrs)
GA_ADDR(LEVEL_MAIN_LAYERS,                108)
// DKCR: the same, for 1-3's Rambi (level18): where his mrModelObject's m_UseSilhoColor is (1 in 8-4's silhouette Rambi)
GA_ADDR(RAMBI_MODEL_SILHO_COLOR,          1032)
// DKCR: Unity's AudioManager in the RomFS file Data/globalgamemanagers (runtime/services/fs.c data_patch): the file's
// size and where the object starts (Unity 6000.0.28 here, 2022.3.42 in 1.0.0; the same 48-byte layout in both:
// m_DSPBufferSize at +0x14, m_RequestedDSPBufferSize at +0x2c)
GA_ADDR(GGM_FILE_SIZE,                    1731428)
GA_ADDR(GGM_AUDIO_MANAGER,                0x1120)
