// Included after configuration/rig definitions. All UI work runs on Present;
// the game sees only a neutral pad or an explicit pause-button pulse.
#include "vr_menu_state.h"
#include "vr_defaults.inl"

static bool g_menuOpen = false, g_menuClosing = false, g_menuOwnsPause = false;
static bool g_menuPausePending = false, g_menuReady = false, g_menuRestart = false;
static bool g_menuFromTheatre = false;
static void PreGameHeightGateReopen();
static mevr::FlatPlacement g_menuPlacement;
static XrSpace g_menuPlacementSpace = XR_NULL_HANDLE;
static XrCompositionLayerQuad g_menuLastQuad{ XR_TYPE_COMPOSITION_LAYER_QUAD };
static bool g_menuLastQuadValid = false;
static bool VrMenuSuppressesPauseFlat() { return g_menuOpen || g_menuClosing || g_menuPausePending; }
static bool VrMenuOwnsTheatre() { return g_menuOpen && g_menuFromTheatre; }
static bool g_menuArm = true, g_menuGuns = true, g_menuMelee = true, g_menuParkour = true;
static bool g_menuFps = false, g_menuEx = true, g_menuLens = false;
// D3D9Ex = auto survives a save unless the player changes the option here (see g_exAuto).
static bool g_menuExAuto = true;
static bool g_showReticle=false;
static int g_menuHudOffset=-1,g_menuReticleOffset=-1;
static uint32_t g_menuReticleMask=0;
static float g_menuSize = 1.1f, g_menuDistance = 1.5f;
static std::string g_menuResolution = "auto";
static char g_menuStatus[96] = "HOLD Y FOR ONE SECOND TO OPEN";
static int g_menuPage = 0, g_menuRow = 0, g_menuGunHand = 1;
static uint64_t g_menuPulseUntil = 0, g_menuPauseDeadline = 0, g_menuYUntil = 0;
static mevr::MenuInputState g_menuInput;
static int g_menuWorldOffset = -1, g_menuPauserOffset = -1;
static int g_smoothFlagOffset = -1;
static uint32_t g_smoothFlagMask = 0;
static bool g_menuUnlimitedFailed = false;

enum MenuId {
    MHands, MArm, MGuns,
    // Gun handling rows (page 15). Kept before MFps so left/right adjusts them.
    MGunAll, MGunDefaultHand, MGunWeight, MGunRecoil, MGunRumble, MGunCycle, MGunDrops,
    MMelee, MParkour, MCrouch, MBalance, MPitch, MRoll, MYaw, MReticle,
    MFpsCap, MResolution, MLens, MFps, MRecenter, MGunPage, MSize, MDistance, MDefaults,
    MDebug, MLogging, MFast, MEx, MGunHand, MGunDown, MGunRight, MGunF, MGunR, MGunU,
    MController, MTurnMode, MTurnSpeed, MSnapAngle, MUiScale, MUiHeight, MFlatDraw,
    // STRIDE-feel rows. Kept inside the left/right-adjustable range that ends at MSeatedMode.
    MJumpMode, MSwingEffort, MStickWalkOnly, MSlideGate, MJogStride, MHaptics, MHapticStroke,
    MJumpPower, MWallJumpAssist, MOneHandMantle, MClimbSmooth,
    // Physical interactions (physical_interactions.inl), page 14.
    MDoorBarge, MBalanceInput, MBalanceGain, MHapticBalance, MLandingRoll, MReachToUse, MFreeGrip,
    MSpeedVignette, MFallVignette, MGestureHints, MMoveHeading, MSouthpaw, MBodyVisibility, MBodyForward,
    MHeightPlayMode, MHeightFloorAlign, MHeightFineTune, MHeightCrouchRatio, MViewAnchor, MSeatedMode,
    MPageControls,
    MBack, MDone, MConfirmReset, MPageHands, MPageComfort, MPageGraphics, MPageCalibration, MPageTrouble,
    MPageFeel, MPageAssists, MPageVignette, MPageHeight, MResetHints, MCalibrateHeight, MResetGun, MResetHeight,
    MPageFlat, MFlatMode, MFlatDistance, MFlatWidth, MFlatHeight, MFlatControls, MFlatCutscene, MPagePhysical,
    MPageGuns
};
struct MenuItem { MenuId id; const char* label; const char* help; };
static const MenuItem kMenuRoot[] = {
    {MPageControls,"CONTROLS AND TURNING","DOMINANT HAND, CONTROLLER, TURNING AND STICKS"},
    {MPageFeel,"MOVEMENT FEEL","ARM SWING, JOG IN PLACE, JUMP GESTURE AND HAPTICS"},
    {MPageComfort,"COMFORT AND HEIGHT","HEIGHT CALIBRATION, CROUCHING AND VIGNETTES"},
    {MPageGraphics,"DISPLAY AND BODY","BODY VISIBILITY, FRAME CAP, RESOLUTION AND FLAT SCREEN"},
    {MPageCalibration,"CALIBRATION","RECENTER VIEW, GUN ALIGNMENT, HINTS AND DEFAULTS"},
    {MDone,"DONE","CLOSE VR SETTINGS AND RETURN TO THE GAME"}
};
static const MenuItem kMenuControls[] = {
    {MGunDefaultHand,"DEFAULT GUN HAND","HAND THAT TAKES GUNS FROM Y PICKUP AND DISARMS. DEFAULT RIGHT"},
    {MController,"CONTROLLER","AUTO SWITCHES ON INPUT. GAMEPAD DISABLES MOTION GESTURES"},
    {MTurnMode,"TURNING","SMOOTH OR ONE SNAP PER STICK DEFLECTION"},
    {MTurnSpeed,"SMOOTH SPEED","PERCENT OF THE ORIGINAL GAME SPEED. DEFAULT 100"},
    {MSnapAngle,"SNAP ANGLE","DEGREES PER TURN. RELEASE STICK TO CENTER TO REPEAT"},
    {MMoveHeading,"MOVE HEADING","HEAD MOVES WHERE YOU LOOK. CONTROLLER FOLLOWS YOUR HAND"},
    {MSouthpaw,"SOUTHPAW STICKS","SWAP LEFT AND RIGHT THUMBSTICKS ON QUEST CONTROLLERS"},
    {MBack,"BACK","RETURN TO VR SETTINGS"}
};
static const MenuItem kMenuFeel[] = {
    {MStickWalkOnly,"STICK WALK ONLY","LEFT STICK WALKS; PUMP ARMS TO SPRINT. OFF ALLOWS STICK SPRINT"},
    {MSwingEffort,"SWING EFFORT","ARM SPEED NEEDED TO RUN. LOWER NEEDS LESS EFFORT. DEFAULT 100"},
    {MJogStride,"JOG IN PLACE","JOGGING IN PLACE DRIVES SPRINT WITH RELAXED ARMS. DEFAULT ON"},
    {MJumpMode,"JUMP GESTURE","THRUST: BOTH ARMS UP FAST. OVERHEAD: RAISE BOTH HANDS. BUTTON: STICK ONLY"},
    {MHaptics,"HAPTICS","GRAB, WALL RUN, LANDING AND ZIPLINE VIBRATION. DEFAULT 100"},
    {MHapticStroke,"SWING TICKS","A LIGHT TICK ON EACH ARM SWING. DEFAULT OFF"},
    {MBack,"BACK","RETURN TO VR SETTINGS"}
};
static const MenuItem kMenuComfort[] = {
    {MCalibrateHeight,"CALIBRATE STANDING HEIGHT","STAND STRAIGHT, LOOK LEVEL, HOLD BOTH GRIPS OR A FOR 1.0 S"},
    {MHeightFineTune,"HEIGHT FINE TUNE","1 CM STEPS TO NUDGE STANDING EYE HEIGHT"},
    {MHeightFloorAlign,"FLOOR HEIGHT ALIGNMENT","MATCHES REAL FLOOR HEIGHT IN STANDING MODE (BOUNDED FOR VENTS)"},
    {MCrouch,"PHYSICAL CROUCHING","SQUAT TO CROUCH OR SLIDE. TRIGGER STILL CROUCHES"},
    {MHeightCrouchRatio,"CROUCH DROP","FRACTION OF STANDING HEIGHT TO CROUCH OR SLIDE. DEFAULT 20 PERCENT"},
    {MSlideGate,"QUICK SQUAT TO SLIDE","CROUCH ONLY ON A FAST HEAD DROP, NOT A SLOW LOOK DOWN"},
    {MSpeedVignette,"SPEED VIGNETTE","DARKEN EDGES AT HIGH GROUND SPEED. DEFAULT OFF"},
    {MFallVignette,"FALL VIGNETTE","DARKEN EDGES WHILE FALLING FAST. DEFAULT OFF"},
    {MBack,"BACK","RETURN TO VR SETTINGS"}
};
static const MenuItem kMenuGraphics[] = {
    {MBodyVisibility,"BODY VISIBILITY","SHOW HANDS ONLY, HANDS AND FOREARMS, OR FAITH'S FULL BODY"},
    {MBodyForward,"BODY FORWARD","SHIFT FULL BODY FORWARD OR BACK FROM YOUR EYES. DEFAULT -18 CM"},
    {MFpsCap,"FRAME CAP","UNLIMITED REMOVES ENGINE CAP; XR STILL PACES FRAMES"},
    {MResolution,"RESOLUTION","RESTART REQUIRED. AUTO USES YOUR HEADSET"},
    {MFlatCutscene,"CUTSCENES","FLAT: ON THEATRE SCREEN, B SKIPS. STEREO: FULL 3D"},
    {MPageFlat,"FLAT SCREEN","MENUS, LOADING AND VIDEOS: PLACEMENT, SIZE AND CONTROLS"},
    {MUiScale,"GAME UI SIZE","TRAINING POP-UPS AND NATIVE MENUS. DEFAULT 65 PERCENT"},
    {MUiHeight,"GAME UI HEIGHT","MOVE NATIVE GAME UI UP OR DOWN. DEFAULT CENTERED"},
    {MFps,"FPS DISPLAY","SMALL HEADSET READOUT WITHOUT THE DEBUG OVERLAY"},
    {MBack,"BACK","RETURN TO VR SETTINGS"}
};
static const MenuItem kMenuCalibration[] = {
    {MRecenter,"RECENTER VIEW","RECENTERS HORIZONTAL VIEW; KEEPS SAVED STANDING HEIGHT"},
    {MGunPage,"GUN ALIGNMENT","INDEPENDENT LEFT AND RIGHT GUN OFFSETS"},
    {MGestureHints,"GESTURE HINTS","ONE-TIME CONTEXTUAL HINTS THAT RETIRE ON FIRST SUCCESS"},
    {MResetHints,"RESET GESTURE HINTS","SHOW ALL ONE-TIME GESTURE HINTS AGAIN"},
    {MResetHeight,"RESET HEIGHT CALIBRATION","CLEAR SAVED HEIGHT AND RECALIBRATE NOW"},
    {MDefaults,"RESTORE SHIPPED DEFAULTS","REQUIRES CONFIRMATION. RESETS YOUR MEVR SETTINGS"},
    {MBack,"BACK","RETURN TO VR SETTINGS"}
};
static const MenuItem kMenuGun[] = {
    {MGunHand,"CALIBRATE HAND","CHOOSE LEFT OR RIGHT"},
    {MGunDown,"WRIST DOWN","DEGREES; ADJUST IN FIVE DEGREE STEPS"},
    {MGunRight,"WRIST RIGHT","DEGREES; ADJUST IN FIVE DEGREE STEPS"},
    {MGunF,"FORWARD OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MGunR,"RIGHT OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MGunU,"UP OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MResetGun,"RESET GUN ALIGNMENT","RESTORE DEFAULT LEFT AND RIGHT GUN OFFSETS ONLY"},
    {MBack,"BACK","RETURN TO CALIBRATION"}
};
static const MenuItem kMenuFlat[] = {
    {MFlatMode,"SCREEN","WORLD STAYS IN PLACE. HEAD FOLLOWS YOUR VIEW"},
    {MFlatDistance,"DISTANCE","METRES FROM YOUR EYES; DEFAULT 2.00"},
    {MFlatWidth,"WIDTH","METRES; DEFAULT 2.00. HEIGHT FOLLOWS THE PICTURE"},
    {MFlatHeight,"HEIGHT","METRES ABOVE OR BELOW EYE LEVEL; DEFAULT -0.10"},
    {MFlatControls,"MENU CONTROLS","EITHER STICK MOVES, A OR TRIGGER SELECTS, GRIPS PAGE"},
    {MBack,"BACK","RETURN TO DISPLAY AND BODY. RECENTER ALSO MOVES THE SCREEN"}
};
static const MenuItem kMenuReset[] = {
    {MBack,"CANCEL","KEEP YOUR CURRENT SETTINGS"},
    {MConfirmReset,"RESTORE DEFAULTS","REPLACE MEVR.INI WITH THE SHIPPED SETTINGS"}
};
static const MenuItem* MenuItems(int* count) {
#define MENU_PAGE(n, a) case n: *count = (int)(sizeof(a)/sizeof(a[0])); return a
    switch(g_menuPage) {
        MENU_PAGE(2,kMenuComfort); MENU_PAGE(3,kMenuGraphics);
        MENU_PAGE(4,kMenuCalibration); MENU_PAGE(6,kMenuGun);
        MENU_PAGE(7,kMenuReset); MENU_PAGE(8,kMenuControls); MENU_PAGE(9,kMenuFeel);
        MENU_PAGE(13,kMenuFlat);
        default: *count=(int)(sizeof(kMenuRoot)/sizeof(kMenuRoot[0])); return kMenuRoot;
    }
#undef MENU_PAGE
}
static int MenuParentPage() {
    if(g_menuPage==6||g_menuPage==7)return 4;
    if(g_menuPage==13)return 3;
    return 0;
}
static void MenuMessage(const char* message) { strcpy_s(g_menuStatus,message); }
static bool MenuBlockedItem(MenuId id) {
    if(id==MArm || id==MGuns || id==MMelee || id==MParkour || id==MBodyVisibility) return !g_motionHands||g_standardControllerActive;
    if(id==MBodyForward) return !g_motionHands||g_standardControllerActive||g_bodyVisibility!=mevr::BodyMode::Full||!g_bodyFollowHead;
    if(id==MGunAll || id==MGunDefaultHand || id==MGunWeight || id==MGunRecoil || id==MGunRumble || id==MGunCycle) return !g_motionHands||g_standardControllerActive||!g_menuGuns;
    if(id==MCrouch) return !g_motionHands || !g_menuArm||g_standardControllerActive;
    if(id==MJumpMode || id==MSwingEffort || id==MStickWalkOnly || id==MHapticStroke || id==MJumpPower) return !g_motionHands || !g_menuArm||g_standardControllerActive;
    if(id==MSlideGate) return !g_motionHands || !g_menuArm || !g_armSwingCrouch||g_standardControllerActive;
    if(id==MOneHandMantle || id==MClimbSmooth) return !g_motionHands || !g_menuParkour||g_standardControllerActive;
    if(id==MHaptics || id==MWallJumpAssist || id==MGestureHints || id==MMoveHeading) return !g_motionHands||g_standardControllerActive;
    if(id==MSouthpaw) return g_standardControllerActive;
    if(id==MBalanceInput || id==MBalanceGain || id==MHapticBalance) return !g_balanceRoll;
    if(id==MLandingRoll || id==MReachToUse || id==MFreeGrip) return !g_motionHands||g_standardControllerActive;
    if(id==MHeightFloorAlign) return g_seatedMode || !g_stageSupported;
    if(id==MHeightCrouchRatio) return g_seatedMode;
    if(id==MFast) return !g_devIsEx || !g_menuEx;
    if(id==MTurnSpeed)return g_snapTurning;
    if(id==MSnapAngle)return !g_snapTurning;
    return false;
}
static bool& MenuAnimPreference(int axis) {
    if(g_pkAnimSaved)return g_pkAnimPrev[axis];
    if(axis==0)return g_animFollow;
    if(axis==1)return g_animRollFollow;
    return g_animYawFollow;
}
static void MenuApplyFeatures() {
    const bool motion=g_motionHands&&!g_standardControllerActive;
    g_armSwing=motion && g_menuArm;
    g_armSwingJump=g_armSwing;
    g_pistolHands=motion && g_menuGuns;
    g_motionPunch=motion && g_menuMelee;
    g_parkour=motion && g_menuParkour;
    g_gripToGrip=motion;
    g_stickJumpTurn=motion;
}
static bool MenuParseNumber(const char* val,float lo,float hi,float* out) {
    char* end=nullptr; const float v=strtof(val,&end);
    if(end==val || *end || !std::isfinite(v) || v<lo || v>hi)return false;
    *out=v;return true;
}
static bool VrMenuLoadSetting(const char* key,const char* val) {
    bool b=false; float v=0;
    if(FlatScreenLoadSetting(key,val))return true;
    if(!_stricmp(key,"ShowReticle")){if(!SettingBool(val,&b))return false;g_showReticle=b;return true;}
    if(!_stricmp(key,"FlatDrawDistance")){if(!SettingBool(val,&b))return false;g_flatDrawDistance=b;return true;}
    if(!_stricmp(key,"ControllerMode")) {
        const char* names[]={"auto","quest","gamepad"};for(int i=0;i<3;++i)if(!_stricmp(val,names[i])){g_controllerMode=i;return true;}return false;
    }
    if(!_stricmp(key,"TurnMode")) {if(!_stricmp(val,"smooth")){g_snapTurning=false;return true;}if(!_stricmp(val,"snap")){g_snapTurning=true;return true;}return false;}
    if(!_stricmp(key,"SmoothTurnSpeed")){if(!MenuParseNumber(val,.25f,2.f,&v))return false;g_smoothTurnSpeed=v;return true;}
    if(!_stricmp(key,"SnapTurnAngle")){if(!MenuParseNumber(val,15.f,90.f,&v))return false;g_snapTurnAngle=v;return true;}
    if(!_stricmp(key,"GameUIScale")){if(!MenuParseNumber(val,.4f,1.f,&v))return false;g_gameUiScale=v;return true;}
    if(!_stricmp(key,"GameUIHeight")){if(!MenuParseNumber(val,-.2f,.2f,&v))return false;g_gameUiHeight=v;return true;}
    if(_stricmp(key,"MenuWidth")==0 || _stricmp(key,"MenuDistance")==0) {
        const bool width=_stricmp(key,"MenuWidth")==0;
        if(MenuParseNumber(val,width?.7f:.8f,width?1.6f:2.5f,&v)) {
            (width?g_menuSize:g_menuDistance)=v;return true;
        }
        return false;
    }
    if(_stricmp(key,"ShowFPS")==0) { if(!SettingBool(val,&b))return false;g_menuFps=b;return true; }
    // STRIDE-feel Phase A (docs/STRIDE_FEEL_PLAN.md).
    if(!_stricmp(key,"JumpMode")) {
        const char* names[]={"thrust","overhead","button"};for(int i=0;i<3;++i)if(!_stricmp(val,names[i])){g_jumpMode=i;return true;}return false;
    }
    if(!_stricmp(key,"BodyVisibility"))return mevr::parseBodyMode(val,&g_bodyVisibility);
    if(!_stricmp(key,"ShoulderDetach")){if(!SettingBool(val,&b))return false;g_shoulderDetach=b;return true;}
    if(!_stricmp(key,"BodyFollowHead")){if(!SettingBool(val,&b))return false;g_bodyFollowHead=b;return true;}
    if(!_stricmp(key,"BodyForwardCm")){if(!MenuParseNumber(val,-35.f,15.f,&v)||floorf(v)!=v)return false;g_bodyForwardCm=(int)v;return true;}
    if(!_stricmp(key,"BodyTorsoHeading")){if(!SettingBool(val,&b))return false;g_bodyTorsoHeading=b;return true;}
    if(!_stricmp(key,"BodyGapHide")){if(!SettingBool(val,&b))return false;g_bodyGapHide=b;return true;}
    if(!_stricmp(key,"ViewAnchor")) {
        if(!_stricmp(val,"body")){g_viewAnchorBody=true;return true;}
        if(!_stricmp(val,"game")){g_viewAnchorBody=false;return true;}
        return false;
    }
    if(!_stricmp(key,"CameraJointPin")){if(!SettingBool(val,&b))return false;g_cameraJointPin=b;return true;}
    if(!_stricmp(key,"DirectViewMatrix")){if(!SettingBool(val,&b))return false;g_directViewMatrix=b;return true;}
    if(!_stricmp(key,"SwingEffort")){if(!MenuParseNumber(val,.5f,1.5f,&v))return false;g_swingEffort=v;return true;}
    if(!_stricmp(key,"SwingHoldFraction")){if(!MenuParseNumber(val,.5f,.9f,&v))return false;g_swingHoldFraction=v;return true;}
    if(!_stricmp(key,"HapticStrength")){if(!MenuParseNumber(val,0.f,2.f,&v))return false;g_hapticStrength=v;return true;}
    struct { const char* name; bool* target; } feelSwitches[]={
        {"StickWalkOnly",&g_stickWalkOnly},
        {"SlideRateGate",&g_slideRateGate},{"SwingCoast",&g_swingCoastOn},{"JogStride",&g_jogStrideOn},{"HapticGrab",&g_hapticGrab},
        {"HapticWallRun",&g_hapticWallRun},{"HapticLanding",&g_hapticLanding},
        {"HapticZipline",&g_hapticZipline},{"HapticStroke",&g_hapticStroke},
        {"JumpPower",&g_jumpPower},{"WallJumpAssist",&g_wallJumpAssist},
        {"OneHandMantle",&g_oneHandMantle},{"ClimbSmoothing",&g_climbSmoothing},
        {"FallVignette",&g_fallVignette},{"GestureHints",&g_gestureHints},
        {"SeatedMode",&g_seatedMode},{"Southpaw",&g_southpaw},
        {"FloorHeightAlign",&g_heightCfg.floorHeightAlign}};
    for(auto& s:feelSwitches)if(!_stricmp(key,s.name)){if(!SettingBool(val,&b))return false;*s.target=b;g_heightCfg.seatedMode=g_seatedMode;return true;}
    if(!_stricmp(key,"StandingEyeHeightM"))return mevr::parseStandingEyeHeightM(val,&g_heightCfg.standingEyeHeightM);
    if(!_stricmp(key,"StandingHeightTrimMm"))return mevr::parseStandingTrimMm(val,&g_heightCfg.standingTrimMm);
    if(!_stricmp(key,"SeatedHeightOffsetMm"))return mevr::parseSeatedOffsetMm(val,&g_heightCfg.seatedOffsetMm);
    if(!_stricmp(key,"CrouchDropFraction"))return mevr::parseCrouchDropFraction(val,&g_heightCfg.crouchDropFraction);
    if(!_stricmp(key,"MoveHeading")) {
        if(!_stricmp(val,"head")){g_moveHeading=0;return true;}
        if(!_stricmp(val,"controller")){g_moveHeading=1;return true;}
        return false;
    }
    if(!_stricmp(key,"SpeedVignette")) {
        if(!_stricmp(val,"off")){g_speedVignette=0.f;return true;}
        if(!_stricmp(val,"low")){g_speedVignette=.35f;return true;}
        if(!_stricmp(val,"medium")){g_speedVignette=.60f;return true;}
        if(!_stricmp(val,"high")){g_speedVignette=.85f;return true;}
        if(MenuParseNumber(val,0.f,.85f,&v)){g_speedVignette=v;return true;}
        return false;
    }
    if(!_stricmp(key,"HintsRetired")) {
        if(!g_hintTracker.loadMask(val))return false;
        g_hintSavedMask=g_hintTracker.retiredMask();
        return true;
    }
    for(int h=0;h<2;++h)for(int axis=0;axis<5;++axis) {
        static const char* suffix[]={"WristDownDegrees","WristRightDegrees","ForwardMm","RightMm","UpMm"};
        char name[64];sprintf_s(name,"Gun%s%s",h==0?"Left":"Right",suffix[axis]);
        if(_stricmp(key,name)!=0)continue;
        const float limit=axis<2?90.0f:200.0f;
        if(!MenuParseNumber(val,-limit,limit,&v) || floorf(v)!=v)return false;
        if(axis==0)g_gunWristDownDeg[h]=(int)v;
        else if(axis==1)g_gunWristRightDeg[h]=(int)v;
        else g_gunPositionMm[h][axis-2]=(int)v;
        return true;
    }
    return false;
}
static void VrMenuInitializeSettings() {
    g_menuArm=g_armSwing;g_menuGuns=g_pistolHands;g_menuMelee=g_motionPunch;g_menuParkour=g_parkour;
    g_menuEx=g_wantEx;g_menuExAuto=g_exAuto;g_menuLens=g_lensFlares;
    if(g_resAuto)g_menuResolution="auto";
    else if(g_forceResW) {char v[48];sprintf_s(v,"%ux%u",g_forceResW,g_forceResH);g_menuResolution=v;}
    else g_menuResolution="off";
    MenuApplyFeatures();g_menuReady=true;
}
static bool MenuAtomicWrite(const std::string& text) {
    if(!g_settingsPath[0]) {MenuMessage("SAVE FAILED: NO SETTINGS PATH");return false;}
    wchar_t temp[MAX_PATH+48];swprintf_s(temp,L"%s.%lu.tmp",g_settingsPath,GetCurrentProcessId());
    HANDLE file=CreateFileW(temp,GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) {MenuMessage("SAVE FAILED: MEVR.INI FOLDER IS NOT WRITABLE");return false;}
    DWORD wrote=0;
    bool ok=WriteFile(file,text.data(),(DWORD)text.size(),&wrote,nullptr)!=0 && wrote==text.size();
    if(ok)ok=FlushFileBuffers(file)!=0;
    CloseHandle(file);
    if(ok)ok=MoveFileExW(temp,g_settingsPath,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
    if(!ok) {DeleteFileW(temp);MenuMessage("SAVE FAILED: SETTINGS APPLY ONLY THIS SESSION");}
    else MenuMessage(g_menuRestart?"SAVED - RESTART REQUIRED FOR SOME CHANGES":"SAVED TO MEVR.INI");
    Log("[menu] settings save %s",ok?"OK":"FAILED");
    return ok;
}
static bool SaveMenuSettings() {
    if(!g_menuReady)return false;
    std::string source;
    HANDLE file=CreateFileW(g_settingsPath,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file!=INVALID_HANDLE_VALUE) {
        LARGE_INTEGER length{};
        if(!GetFileSizeEx(file,&length) || length.QuadPart<0 || length.QuadPart>(1<<20)) {
            CloseHandle(file);MenuMessage("SAVE FAILED: INVALID INI SIZE");return false;
        }
        source.resize((size_t)length.QuadPart);DWORD got=0;
        const bool ok=ReadFile(file,source.data(),(DWORD)source.size(),&got,nullptr)!=0 && got==source.size();
        CloseHandle(file);if(!ok){MenuMessage("SAVE FAILED: COULD NOT READ MEVR.INI");return false;}
    } else if(GetLastError()==ERROR_FILE_NOT_FOUND)source=kVrShippedDefaults;
    else {MenuMessage("SAVE FAILED: COULD NOT READ MEVR.INI");return false;}
    std::vector<mevr::IniEdit> edits;
    auto boolean=[&](const char* k,bool b){edits.push_back({k,b?"on":"off"});};
    auto number=[&](const char* k,float v){char s[48];sprintf_s(s,"%.3g",(double)v);edits.push_back({k,s});};
    boolean("MotionHands",g_motionHands);boolean("ArmSwing",g_menuArm);boolean("ArmSwingJump",true);
    boolean("GripToGrip",g_motionHands);boolean("StickJumpTurn",g_motionHands);
    boolean("PistolHands",g_menuGuns);boolean("MotionPunch",g_menuMelee);boolean("Parkour",g_menuParkour);
    // Gun keys are parsed by LoadSettings in d3d9.cpp (integer percent), not VrMenuLoadSetting.
    boolean("GunTracking",g_gunTracking);boolean("GunCycle",g_gunCycleRequired);boolean("EnemyGunDrops",g_enemyGunDrops);
    edits.push_back({"DefaultGunHand",g_defaultGunHand==0?"left":"right"});
    edits.push_back({"GunWeight",std::to_string(g_gunWeightPct)});edits.push_back({"GunRecoil",std::to_string(g_gunRecoilPct)});
    edits.push_back({"GunHaptics",std::to_string(g_gunHapticPct)});
    boolean("ArmSwingCrouch",g_armSwingCrouch);boolean("BalanceHeadRoll",g_balanceRoll);
    boolean("DoorBarge",g_physDoorBarge);edits.push_back({"BalanceInput",mevr::phys::balanceInputName(g_physBalanceInput)});
    number("BalanceGain",g_physBalanceGain);boolean("HapticBalance",g_physHapticBalance);
    boolean("LandingRoll",g_physLandingRoll);boolean("ReachToUse",g_physReachToUse);
    boolean("FreeGrip",g_freeGripCfg.enabled);
    boolean("LockAnimPitch",!MenuAnimPreference(0));boolean("LockAnimRoll",!MenuAnimPreference(1));boolean("LockAnimYaw",!MenuAnimPreference(2));
    edits.push_back({"FrameCap",g_fpsCap==0?"unlimited":std::to_string((int)g_fpsCap)});
    edits.push_back({"Resolution",g_menuResolution});boolean("LensFlares",g_menuLens);edits.push_back({"D3D9Ex",g_menuExAuto?"auto":(g_menuEx?"force":"off")});
    boolean("FastCapture",g_fastCapture);boolean("ShowFPS",g_menuFps);boolean("Debug",g_debug && g_overlay);
    boolean("MotionHandsDebug",g_motionHandsDebug);boolean("ArmSwingDebug",g_armSwingDebug);boolean("ParkourDebug",g_parkourDebug);
    number("MenuWidth",g_menuSize);number("MenuDistance",g_menuDistance);
    edits.push_back({"ControllerMode",g_controllerMode==0?"auto":g_controllerMode==1?"quest":"gamepad"});
    edits.push_back({"TurnMode",g_snapTurning?"snap":"smooth"});
    number("SmoothTurnSpeed",g_smoothTurnSpeed);number("SnapTurnAngle",g_snapTurnAngle);
    number("GameUIScale",g_gameUiScale);number("GameUIHeight",g_gameUiHeight);
    boolean("ShowReticle",g_showReticle);boolean("FlatDrawDistance",g_flatDrawDistance);
    edits.push_back({"ViewAnchor",g_viewAnchorBody?"body":"game"});
    edits.push_back({"JumpMode",g_jumpMode==mevr::JumpModeOverhead?"overhead":g_jumpMode==mevr::JumpModeButton?"button":"thrust"});
    number("SwingEffort",g_swingEffort);boolean("StickWalkOnly",g_stickWalkOnly);boolean("SlideRateGate",g_slideRateGate);
    boolean("JogStride",g_jogStrideOn);
    number("HapticStrength",g_hapticStrength);boolean("HapticStroke",g_hapticStroke);
    boolean("JumpPower",g_jumpPower);boolean("WallJumpAssist",g_wallJumpAssist);
    boolean("OneHandMantle",g_oneHandMantle);boolean("ClimbSmoothing",g_climbSmoothing);
    if(g_speedVignette<=0.f)edits.push_back({"SpeedVignette","off"});
    else if(fabsf(g_speedVignette-.35f)<.01f)edits.push_back({"SpeedVignette","low"});
    else if(fabsf(g_speedVignette-.60f)<.01f)edits.push_back({"SpeedVignette","medium"});
    else if(fabsf(g_speedVignette-.85f)<.01f)edits.push_back({"SpeedVignette","high"});
    else number("SpeedVignette",g_speedVignette);
    boolean("FallVignette",g_fallVignette);boolean("GestureHints",g_gestureHints);
    edits.push_back({"MoveHeading",g_moveHeading==1?"controller":"head"});
    boolean("SeatedMode",g_seatedMode);boolean("Southpaw",g_southpaw);
    { char hbuf[32]; mevr::formatStandingEyeHeightIni(g_heightCfg.standingEyeHeightM,hbuf,sizeof(hbuf)); edits.push_back({"StandingEyeHeightM",hbuf}); }
    boolean("FloorHeightAlign",g_heightCfg.floorHeightAlign);
    edits.push_back({"StandingHeightTrimMm",std::to_string(g_heightCfg.standingTrimMm)});
    edits.push_back({"SeatedHeightOffsetMm",std::to_string(g_heightCfg.seatedOffsetMm)});
    number("CrouchDropFraction",g_heightCfg.crouchDropFraction);
    edits.push_back({"BodyVisibility",mevr::bodyModeName(g_bodyVisibility)});
    boolean("BodyFollowHead",g_bodyFollowHead);
    edits.push_back({"BodyForwardCm",std::to_string(g_bodyForwardCm)});
    boolean("BodyTorsoHeading",g_bodyTorsoHeading);
    boolean("BodyGapHide",g_bodyGapHide);
    { char maskBuf[16]; g_hintTracker.formatMask(maskBuf,sizeof(maskBuf)); edits.push_back({"HintsRetired",maskBuf}); }
    FlatScreenSaveEdits(&edits);
    for(int h=0;h<2;++h)for(int a=0;a<5;++a) {
        static const char* suffix[]={"WristDownDegrees","WristRightDegrees","ForwardMm","RightMm","UpMm"};
        char name[64];sprintf_s(name,"Gun%s%s",h==0?"Left":"Right",suffix[a]);
        number(name,(float)(a==0?g_gunWristDownDeg[h]:a==1?g_gunWristRightDeg[h]:g_gunPositionMm[h][a-2]));
    }
    return MenuAtomicWrite(mevr::updateIni(source,edits));
}

static int g_menuCrosshairTexOff[5] = { -1, -1, -1, -1, -1 };

// Resolve reflection metadata once on the existing discovery thread, not in Present.
static void VrMenuResolveEngine() {
    // Actor's Children chain is unavailable in this cooked build. Walk the
    // object table once and validate each property's declaring class instead.
    // Smoothing belongs to GameEngine, not its Engine base class.
    g_menuWorldOffset=g_menuPauserOffset=g_smoothFlagOffset=-1;g_smoothFlagMask=0;
    g_menuHudOffset=g_menuReticleOffset=-1;g_menuReticleMask=0;
    for(int k=0;k<5;++k)g_menuCrosshairTexOff[k]=-1;
    static const char* const kCrosshairTexNames[5]={
        "NormalCrossHair","OnTargetCrossHair","WeaponCrossHair","UnarmedCrossHair","ReactionCrossHair"
    };
    uint32_t data=0,count=0;
    if(g_offOuter<0 || g_offPropOff<0 || g_offBoolMask<0 ||
       !SafeU32(g_gobjAddr,&data) || !SafeU32(g_gobjAddr+4,&count) || count>2000000)return;
    for(uint32_t i=0;i<count;++i) {
        uint32_t obj=0,outer=0,cls=0,ownerClass=0,offset=0;
        char name[64]{},owner[64]{},kind[48]{};
        if(!SafeU32(data+i*4,&obj) || obj<0x10000 || !ReadObjName(obj,name,sizeof(name)))continue;
        int chIdx=-1;
        for(int k=0;k<5;++k) if(!strcmp(name,kCrosshairTexNames[k])) { chIdx=k; break; }
        if(chIdx<0 && strcmp(name,"WorldInfo") && strcmp(name,"Pauser") && strcmp(name,"bSmoothFrameRate")&&
           strcmp(name,"myHUD")&&strcmp(name,"bDisableDrawCrossHair"))continue;
        if(!SafeU32(obj+g_offOuter,&outer) || !ReadObjName(outer,owner,sizeof(owner)) ||
           !SafeU32(outer+kUObjectClassOff,&ownerClass) || !ObjNameIs(ownerClass,"Class") ||
           !SafeU32(obj+kUObjectClassOff,&cls) || !ReadObjName(cls,kind,sizeof(kind)) ||
           !SafeU32(obj+g_offPropOff,&offset) || offset>=0x8000)continue;
        if(!strcmp(name,"WorldInfo") && !strcmp(owner,"Actor") && !strcmp(kind,"ObjectProperty"))g_menuWorldOffset=(int)offset;
        if(!strcmp(name,"Pauser") && !strcmp(owner,"WorldInfo") && !strcmp(kind,"ObjectProperty"))g_menuPauserOffset=(int)offset;
        if(!strcmp(name,"myHUD")&&!strcmp(owner,"PlayerController")&&!strcmp(kind,"ObjectProperty"))g_menuHudOffset=(int)offset;
        if(!strcmp(name,"bDisableDrawCrossHair")&&!strcmp(owner,"TdSPHUD")&&!strcmp(kind,"BoolProperty")){
            g_menuReticleOffset=(int)offset;SafeU32(obj+g_offBoolMask,&g_menuReticleMask);
        }
        if(chIdx>=0 && (!strcmp(owner,"TdSPHUD")||!strcmp(owner,"TdHUD")) && !strcmp(kind,"ObjectProperty")) {
            g_menuCrosshairTexOff[chIdx]=(int)offset;
        }
        if(!strcmp(name,"bSmoothFrameRate") && !strcmp(owner,"GameEngine") && !strcmp(kind,"BoolProperty")) {
            g_smoothFlagOffset=(int)offset;SafeU32(obj+g_offBoolMask,&g_smoothFlagMask);
        }
    }
    if(!g_smoothFlagMask || (g_smoothFlagMask&(g_smoothFlagMask-1)))g_smoothFlagMask=0;
    if(!g_menuReticleMask||(g_menuReticleMask&(g_menuReticleMask-1)))g_menuReticleMask=0;
    Log("[hud] reticle metadata HUD=%d flag=%d mask=%08X textures=[%d %d %d %d %d]",
        g_menuHudOffset,g_menuReticleOffset,g_menuReticleMask,
        g_menuCrosshairTexOff[0],g_menuCrosshairTexOff[1],g_menuCrosshairTexOff[2],
        g_menuCrosshairTexOff[3],g_menuCrosshairTexOff[4]);
    Log("[menu] pause world=%d pauser=%d; frame smoothing offset=%d mask=%08X",
        g_menuWorldOffset,g_menuPauserOffset,g_smoothFlagOffset,g_smoothFlagMask);
}
static void VrMenuReticleTick() {
    // HUD visibility must work without combat hooks, hand tracking or Quest input.
    // If MenuFindPauseOffsets ran before TdSPHUD was loaded (e.g. during a flat intro cutscene),
    // flag/textures stayed -1; retry once TdSPHUD is live on the player controller.
    // ⚠️ The retry comes BEFORE the HUD lookup. It used to sit after it, so a first resolve that
    // ran mid-load and came back with myHUD = -1 as well (2026-12-08: HUD, flag, pauser and the
    // frame smoothing all -1) could never retry: the crosshair stayed on and pause detection was
    // blind for the whole run. Any missing field retries, once a controller exists.
    if(g_playerCtl && (g_menuHudOffset<0 || g_menuReticleOffset<0 || !g_menuReticleMask ||
                       g_menuPauserOffset<0)) {
        static int s_reticleRetries=0;
        static long s_reticleRetryFrame=-1000;
        if(s_reticleRetries<8 && g_frames-s_reticleRetryFrame>=120) {
            s_reticleRetryFrame=g_frames;
            ++s_reticleRetries;
            Log("[hud] engine metadata incomplete - resolving again (try %d of 8)",s_reticleRetries);
            VrMenuResolveEngine();
        }
    }
    uint32_t hud=0,bits=0;
    if(!g_playerCtl||g_menuHudOffset<0||
       !SafeU32(g_playerCtl+g_menuHudOffset,&hud)||!LooksLikeRigObject(hud,"TdSPHUD"))return;
    if(g_menuReticleOffset<0||!g_menuReticleMask||
       !SafeU32(hud+g_menuReticleOffset,&bits))return;
    const uint32_t wanted=g_showReticle?bits&~g_menuReticleMask:bits|g_menuReticleMask;
    if(wanted!=bits) {
        SIZE_T wrote=0;
        if(WriteProcessMemory(GetCurrentProcess(),(void*)(hud+g_menuReticleOffset),&wanted,4,&wrote)&&wrote==4)
            Log("[hud] native aiming reticle %s",g_showReticle?"enabled":"disabled");
    }
    // Also clear/restore all five HUD crosshair texture slots so neither weapon crosshairs nor
    // blue on-target / reaction reticles can flash when ShowReticle is off.
    static uint32_t savedHud=0;
    static uint32_t savedTex[5]{};
    if(hud!=savedHud){ savedHud=hud; for(int k=0;k<5;++k) savedTex[k]=0; }
    for(int k=0;k<5;++k) {
        if(g_menuCrosshairTexOff[k]<0)continue;
        uint32_t cur=0;
        if(!SafeU32(hud+g_menuCrosshairTexOff[k],&cur))continue;
        if(!g_showReticle) {
            if(cur) {
                savedTex[k]=cur;
                const uint32_t zero=0; SIZE_T w=0;
                WriteProcessMemory(GetCurrentProcess(),(void*)(hud+g_menuCrosshairTexOff[k]),&zero,4,&w);
            }
        } else if(!cur && savedTex[k]) {
            SIZE_T w=0;
            WriteProcessMemory(GetCurrentProcess(),(void*)(hud+g_menuCrosshairTexOff[k]),&savedTex[k],4,&w);
        }
    }
}
static int MenuPaused() {
    if(!g_playerCtl)return -1;
    uint32_t world=0,pauser=0;
    if(g_menuWorldOffset<0 || g_menuPauserOffset<0 ||
       !SafeU32(g_playerCtl+g_menuWorldOffset,&world) || !world ||
       !SafeU32(world+g_menuPauserOffset,&pauser))return -1;
    return pauser?1:0;
}
static void VrMenuFrameCapTick() {
    if(!g_engineObj || g_smoothFlagOffset<0 || !g_smoothFlagMask) {
        if(g_fpsCap==0)g_menuUnlimitedFailed=true;
        return;
    }
    uint32_t current=0;
    if(!SafeU32(g_engineObj+g_smoothFlagOffset,&current))return;
    const uint32_t wanted=g_fpsCap==0?current&~g_smoothFlagMask:current|g_smoothFlagMask;
    SIZE_T wrote=0;
    const bool ok=current==wanted || (WriteProcessMemory(GetCurrentProcess(),
        (void*)(g_engineObj+g_smoothFlagOffset),&wanted,sizeof(wanted),&wrote) && wrote==sizeof(wanted));
    g_menuUnlimitedFailed=g_fpsCap==0 && !ok;
}
static void MenuResetGestures() {
    ArmSwingCollapse("VR menu");
    g_swingL={};g_swingR={};g_swingJumpAsserted=false;g_swingJumpArmed=false;
    g_swingJumpSince=g_swingJumpGraceUntil=0;g_swingCrouching=false;
    g_pkAnchor=PK_HAND_NONE;g_pkHavePrevLoc=false;g_pkLeadPrevOk=false;g_pkAnchorRelOk=false;
    g_pkHoldGripped=false;g_pkHoldEmpty=0;g_pkHoldDrop=0;g_pkSwipeHold=0;g_pkPullUpHold=0;g_pkBarJumpHold=0;
    g_pkHandAnchored[0]=g_pkHandAnchored[1]=false;
    g_pkDirectHave=false;g_pkDirectLive=false;
    g_pkShimmy=g_pkBarShimmy=g_pkPumpStick=0;
    g_thrustJump.reset();g_slideGate.reset();g_swingCoast.reset();g_hapticCues.reset();
    g_pkMantleDetector.reset();g_pkClimbSmoother.reset();g_vignetteFilter.reset();g_vignetteStrength=0;g_lastThrustStarted=false;
    JumpPowerRestore("menu reset");WallJumpAssistReset();
    g_swingWindupFreeze=false;g_swingSoftStop=false;
    HapticSend(0,0,0);HapticSend(1,0,0); // no rumble left running under the panel
    g_gripValue[0]=g_gripValue[1]=0;
    g_padSentLX=g_padSentLY=g_padSentRX=0;
    g_stickJump.asserted=false;
    g_stickJump.armed=false;
    g_combatGripDetector.reset();
    InterlockedExchange(&g_combatGripAcquiredWeapon,0); // require a fresh squeeze before release-to-drop
    InterlockedExchange(&g_combatHeldMask,0);
    AcquireSRWLockExclusive(&g_combatRequestLock);g_combatRequestCount=0;ReleaseSRWLockExclusive(&g_combatRequestLock);
}
static void MenuFinishClose() {
    g_menuOpen=false;g_menuClosing=false;g_menuOwnsPause=false;g_menuPausePending=false;
    g_menuFromTheatre=false;g_menuLastQuadValid=false;
    g_menuInput.quarantine();MenuResetGestures();
}
static void HeightCancelCaptureIfActive() {
    if (g_heightCapture.isActive()) {
        g_heightCfg.seatedMode = g_seatedMode;
        const auto res = g_heightCapture.cancel(&g_heightCfg);
        g_seatedMode = g_heightCfg.seatedMode;
        g_captureHoldProgress = 0.0f;
        g_capturePrevTime = 0;
        g_menuInput.quarantine();
        if (res.statusText && res.statusText[0]) MenuMessage(res.statusText);
    }
}
static bool HeightPawnStandingOrMenu() {
    const int move = ReadFeelMoveState();
    // move < 0: main menu / no live pawn (safe to calibrate before loading a level).
    // 0 (None) or mevr::MoveWalking (1): grounded standing posture.
    return move < 0 || move == 0 || move == mevr::MoveWalking;
}
static void HeightApplySeatedToggle(bool seated) {
    HeightCancelCaptureIfActive();
    g_seatedMode = seated;
    g_heightCfg.seatedMode = seated;
    g_swingCrouching = false;
    g_slideGate.reset();
    g_crouchDebounce.reset();
    g_discontinuityCrouchPause = mevr::height::kDiscontinuityCrouchPauseFrames;
    if (seated && g_heightSample.headTracked) {
        // Anchor seated neutral eye height cleanly without touching standing H or standing trim.
        g_centre[1] = g_heightSample.localHead[1];
    } else if (!seated) {
        g_floorOracle.invalidate();
    }
}
static void VrMenuHeightCaptureTick(XrTime when, bool focused, bool holdActive, bool cancelPressed) {
    if (!g_heightCapture.isActive()) return;
    if (!focused || !g_menuOpen || g_menuClosing) {
        HeightCancelCaptureIfActive();
        return;
    }
    float dt = 1.0f / 72.0f;
    if (g_capturePrevTime != 0 && when > g_capturePrevTime) {
        dt = (float)((double)(when - g_capturePrevTime) * 1e-9);
    }
    g_capturePrevTime = when;
    g_heightCfg.seatedMode = g_seatedMode;
    const auto res = g_heightCapture.tick(g_heightSample, holdActive, cancelPressed, dt, &g_heightCfg);
    g_captureHoldProgress = res.holdProgress;
    HeightSendCaptureHaptic(res.haptic);
    if (res.statusText && res.statusText[0]) MenuMessage(res.statusText);
    if (res.phase == mevr::CapturePhase::Committed) {
        g_capturePrevTime = 0;
        g_captureHoldProgress = 0.0f;
        g_menuInput.quarantine();
        if (res.stageCommitted) {
            g_floorOracle.requestRefresh();
            g_localCalibratedBaseline = false;
            Log("[height] standing height calibrated: %.3f m (STAGE); trim reset to 0 mm",
                res.committedHeightM);
            SaveMenuSettings();
            MenuMessage("STANDING HEIGHT SAVED TO MEVR.INI");
        } else if (res.localBaselineCommitted) {
            g_crouchBaselineY = res.committedLocalY;
            g_haveCrouchBaseline = true;
            g_localCalibratedBaseline = true;
            Log("[height] LOCAL fallback baseline calibrated at head Y %+.3f m (saved STAGE height preserved)",
                res.committedLocalY);
        }
    } else if (res.phase == mevr::CapturePhase::Cancelled) {
        g_capturePrevTime = 0;
        g_captureHoldProgress = 0.0f;
        g_menuInput.quarantine();
        g_seatedMode = g_heightCfg.seatedMode;
    }
}
static void MenuClose() {
    HeightCancelCaptureIfActive();
    if(g_menuPausePending) {MenuMessage("WAITING FOR THE GAME TO PAUSE");return;}
    if(g_menuOwnsPause && MenuPaused()==1) {
        g_menuClosing=true;g_menuPulseUntil=GetTickCount64()+120;g_menuPauseDeadline=GetTickCount64()+2500;
        MenuMessage("RESUMING GAME");
    } else MenuFinishClose();
}
static void MenuOpen(uint64_t now) {
    HeightCancelCaptureIfActive();
    InterlockedExchange(&g_menuBlocksGameplay,1);
    g_menuOpen=true;g_menuClosing=false;g_menuPage=g_menuRow=0;
    g_menuFromTheatre=false;g_menuPlacement.valid=false;g_menuLastQuadValid=false;
    g_menuYUntil=0;MenuResetGestures();
    const int paused=MenuPaused();
    g_menuOwnsPause=false;g_menuPausePending=paused==0;
    if(g_menuPausePending) {
        g_menuPulseUntil=now+120;g_menuPauseDeadline=now+2500;MenuMessage("PAUSING GAME");
    } else MenuMessage(paused==1?"CHANGES SAVE AUTOMATICALLY":"CHANGES SAVE AUTOMATICALLY");
    Log("[menu] opened; previous pause state %d",paused);
}
static void MenuOpenFromTheatre() {
    HeightCancelCaptureIfActive();
    InterlockedExchange(&g_menuBlocksGameplay,1);
    g_menuOpen=true;g_menuClosing=false;g_menuPage=g_menuRow=0;
    g_menuFromTheatre=true;g_menuOwnsPause=false;g_menuPausePending=false;
    g_menuYUntil=0;g_menuLastQuadValid=false;MenuResetGestures();
    g_menuInput.quarantine();
    // Inherit the native theatre screen's exact world-locked placement so VR Settings
    // opens seamlessly in the same spot as the game's own Options screen.
    if (g_flatMode == 0 && g_flatPlacement.valid && g_xrSpace != XR_NULL_HANDLE) {
        g_menuPlacement = g_flatPlacement;
        g_menuPlacementSpace = g_xrSpace;
    } else {
        g_menuPlacement.valid = false;
    }
    MenuMessage("POINT AND CLICK, OR USE STICK + A   (B: BACK)");
    Log("[menu] opened from native theatre screen");
}
static void MenuRestoreDefaults() {
    if(!MenuAtomicWrite(kVrShippedDefaults))return;
    // Restart-only and hidden experimental settings take effect next launch.
    g_motionHands=true;g_menuArm=true;g_menuGuns=g_menuMelee=g_menuParkour=true;
    g_gunTracking=g_gunCycleRequired=g_enemyGunDrops=true;g_gunWeightPct=g_gunRecoilPct=g_gunHapticPct=100;g_defaultGunHand=1;
    g_armSwingCrouch=g_balanceRoll=true;
    g_physDoorBarge=g_physHapticBalance=g_physLandingRoll=g_physReachToUse=true;
    g_freeGripCfg.enabled=true;
    g_physBalanceInput=mevr::phys::BalanceInput::All;g_physBalanceGain=1.f;
    MenuAnimPreference(0)=MenuAnimPreference(1)=MenuAnimPreference(2)=false;
    g_fpsCap=0;g_menuResolution="auto";g_menuLens=false;g_menuEx=true;g_menuExAuto=true;g_fastCapture=true;
    g_debug=false;g_overlay=true;g_motionHandsDebug=g_armSwingDebug=g_parkourDebug=false;
    g_menuSize=1.1f;g_menuDistance=1.5f;g_menuFps=false;
    g_controllerMode=0;g_snapTurning=false;g_smoothTurnSpeed=1;g_snapTurnAngle=45;
    g_gameUiScale=.65f;g_gameUiHeight=0;
    g_showReticle=false;g_flatDrawDistance=true;g_viewAnchorBody=true;
    g_jumpMode=mevr::JumpModeThrust;g_swingEffort=1;g_stickWalkOnly=true;g_slideRateGate=false;g_swingCoastOn=true;g_jogStrideOn=true;
    g_swingHoldFraction=.65f;g_hapticStrength=1;
    g_hapticGrab=g_hapticWallRun=g_hapticLanding=g_hapticZipline=true;g_hapticStroke=false;
    g_jumpPower=g_wallJumpAssist=g_oneHandMantle=g_climbSmoothing=false;
    g_speedVignette=0;g_fallVignette=false;g_gestureHints=true;
    g_moveHeading=0;g_seatedMode=false;g_southpaw=false;
    g_heightCfg.resetAllDefaults();
    g_sessionAutoEyeHeightM=0.f;g_localCalibratedBaseline=false;
    g_floorOracle.invalidate();g_crouchDebounce.reset();
    g_bodyVisibility=mevr::BodyMode::Hands;
    g_bodyFollowHead=true;g_bodyForwardCm=-18;g_bodyTorsoHeading=true;g_bodyGapHide=true;
    g_hintTracker.resetAll();g_hintSavedMask=0;
    g_pkMantleDetector.reset();g_vignetteFilter.reset();g_vignetteStrength=0;
    FlatScreenRestoreDefaults();
    g_gunWristDownDeg[0]=g_gunWristDownDeg[1]=40;
    g_gunWristRightDeg[0]=g_gunWristRightDeg[1]=-10;
    memset(g_gunPositionMm,0,sizeof(g_gunPositionMm));
    g_gunPositionMm[0][1]=40;
    MenuApplyFeatures();g_menuRestart=true;g_menuPage=4;g_menuRow=0;
    MenuMessage("DEFAULTS SAVED - RESTART TO APPLY ALL SETTINGS");
}
static void MenuActivate(MenuId id,int delta) {
    const bool activate=delta==0;
    if(activate)delta=1;
    const auto choose=[&](bool current){return activate?!current:delta>0;};
    if(MenuBlockedItem(id)){MenuMessage("ENABLE THE REQUIRED FEATURE FIRST");return;}
    if(id>=MPageHands && id<=MPageTrouble){
        g_menuPage=1+(id-MPageHands);g_menuRow=0;
        if(g_menuPage==2)g_floorOracle.requestRefresh();
        return;
    }
    if(id==MPageFeel){g_menuPage=9;g_menuRow=0;return;}
    if(id==MPageAssists){g_menuPage=10;g_menuRow=0;return;}
    if(id==MPageVignette){g_menuPage=11;g_menuRow=0;return;}
    if(id==MPageHeight){g_floorOracle.requestRefresh();g_menuPage=12;g_menuRow=0;return;}
    if(id==MPageFlat){g_menuPage=13;g_menuRow=0;return;}
    if(id==MPagePhysical){g_menuPage=14;g_menuRow=0;return;}
    if(id==MPageGuns){g_menuPage=15;g_menuRow=0;return;}
    if(id==MBack){HeightCancelCaptureIfActive();g_menuPage=MenuParentPage();g_menuRow=0;return;}
    if(id==MPageControls){g_menuPage=8;g_menuRow=0;return;}
    if(id==MDone){MenuClose();return;}
    if(id==MGunPage){g_menuPage=6;g_menuRow=0;return;}
    if(id==MDefaults){g_menuPage=7;g_menuRow=0;return;}
    if(id==MConfirmReset){MenuRestoreDefaults();return;}
    if(id==MRecenter){RecenterSixDof();MenuMessage("VIEW RECENTERED");return;}
    if(id==MCalibrateHeight){
        g_heightCfg.seatedMode=g_seatedMode;
        g_floorOracle.requestRefresh();
        g_capturePrevTime=0;g_captureHoldProgress=0.f;
        const auto res=g_heightCapture.begin(g_heightCfg,g_pkMode!=PK_NONE,HeightPawnStandingOrMenu());
        MenuMessage(res.statusText);
        if(res.phase==mevr::CapturePhase::Refused)
            Log("[height] calibration refused: %s",res.statusText);
        return;
    }
    if(id==MResetHeight){
        HeightCancelCaptureIfActive();
        g_heightCfg.resetHeightOnly();
        g_heightCfg.seatedMode=g_seatedMode;
        g_sessionAutoEyeHeightM=0.f;
        g_localCalibratedBaseline=false;
        g_haveCrouchBaseline=false;
        g_floorOracle.requestRefresh();
        g_crouchDebounce.reset();
        SaveMenuSettings();
        if(!g_seatedMode && g_pkMode==PK_NONE && HeightPawnStandingOrMenu()) {
            PreGameHeightGateReopen();
            MenuMessage("HEIGHT RESET - CALIBRATE NOW");
        } else {
            MenuMessage("HEIGHT CALIBRATION RESET");
        }
        return;
    }
    if(id==MResetHints){
        g_hintTracker.resetAll();g_hintSavedMask=0;
        SaveMenuSettings();MenuMessage("GESTURE HINTS RESET");return;
    }
    if(id==MResetGun){
        g_gunWristDownDeg[0]=g_gunWristDownDeg[1]=40;
        g_gunWristRightDeg[0]=g_gunWristRightDeg[1]=-10;
        memset(g_gunPositionMm,0,sizeof(g_gunPositionMm));
        g_gunPositionMm[0][1]=40;
        SaveMenuSettings();MenuMessage("GUN ALIGNMENT RESET");return;
    }
    if(id==MGunHand){g_menuGunHand=activate?1-g_menuGunHand:delta>0?1:0;return;}
    switch(id) {
        case MController:g_controllerMode=(g_controllerMode+delta+3)%3;break;
        case MMoveHeading:g_moveHeading=(g_moveHeading+delta+2)%2;break;
        case MSouthpaw:g_southpaw=choose(g_southpaw);break;
        case MBodyVisibility:g_bodyVisibility=(mevr::BodyMode)(((int)g_bodyVisibility-delta+3)%3);break;
        case MBodyForward:g_bodyForwardCm=(std::max)(-35,(std::min)(15,g_bodyForwardCm+delta));break;
        case MSeatedMode:case MHeightPlayMode:HeightApplySeatedToggle(choose(g_seatedMode));break;
        case MHeightFloorAlign:g_heightCfg.floorHeightAlign=choose(g_heightCfg.floorHeightAlign);break;
        case MHeightFineTune:
            if(g_seatedMode)
                g_heightCfg.seatedOffsetMm=mevr::height::clampi(
                    g_heightCfg.seatedOffsetMm+delta*mevr::height::kTrimStepMm,
                    mevr::height::kSeatedOffsetMinMm,mevr::height::kSeatedOffsetMaxMm);
            else
                g_heightCfg.standingTrimMm=mevr::height::clampi(
                    g_heightCfg.standingTrimMm+delta*mevr::height::kTrimStepMm,
                    mevr::height::kStandingTrimMinMm,mevr::height::kStandingTrimMaxMm);
            break;
        case MHeightCrouchRatio: {
            static const float presets[]={0.f,.15f,.18f,.20f,.22f,.25f};
            int index=3;float best=1e9f;
            for(int i=0;i<6;++i){const float d=fabsf(g_heightCfg.crouchDropFraction-presets[i]);if(d<best){best=d;index=i;}}
            g_heightCfg.crouchDropFraction=presets[(index+delta+6)%6];break;
        }
        case MTurnMode:g_snapTurning=choose(g_snapTurning);InterlockedExchange(&g_pendingSnapYaw,0);break;
        case MTurnSpeed:g_smoothTurnSpeed=(std::max)(.25f,(std::min)(2.f,g_smoothTurnSpeed+delta*.25f));break;
        case MSnapAngle:g_snapTurnAngle=(std::max)(15.f,(std::min)(90.f,g_snapTurnAngle+delta*15.f));break;
        case MUiScale:g_gameUiScale=(std::max)(.4f,(std::min)(1.f,g_gameUiScale+delta*.05f));break;
        case MUiHeight:g_gameUiHeight=(std::max)(-.2f,(std::min)(.2f,g_gameUiHeight+delta*.025f));break;
        case MJumpMode:g_jumpMode=(g_jumpMode+delta+3)%3;break;
        case MSwingEffort:g_swingEffort=(std::max)(.5f,(std::min)(1.5f,roundf((g_swingEffort+delta*.1f)*10)/10));break;
        case MStickWalkOnly:g_stickWalkOnly=choose(g_stickWalkOnly);break;
        case MSlideGate:g_slideRateGate=choose(g_slideRateGate);break;
        case MJogStride:g_jogStrideOn=choose(g_jogStrideOn);break;
        case MHaptics:g_hapticStrength=(std::max)(0.f,(std::min)(2.f,g_hapticStrength+delta*.25f));break;
        case MHapticStroke:g_hapticStroke=choose(g_hapticStroke);break;
        case MJumpPower:g_jumpPower=choose(g_jumpPower);break;
        case MWallJumpAssist:g_wallJumpAssist=choose(g_wallJumpAssist);break;
        case MOneHandMantle:g_oneHandMantle=choose(g_oneHandMantle);break;
        case MClimbSmooth:g_climbSmoothing=choose(g_climbSmoothing);break;
        case MDoorBarge:g_physDoorBarge=choose(g_physDoorBarge);break;
        case MBalanceInput:g_physBalanceInput=(mevr::phys::BalanceInput)(((int)g_physBalanceInput+delta+4)%4);break;
        case MBalanceGain:g_physBalanceGain=(std::max)(.5f,(std::min)(2.f,roundf((g_physBalanceGain+delta*.25f)*100)/100));break;
        case MHapticBalance:g_physHapticBalance=choose(g_physHapticBalance);break;
        case MLandingRoll:g_physLandingRoll=choose(g_physLandingRoll);break;
        case MReachToUse:g_physReachToUse=choose(g_physReachToUse);break;
        case MFreeGrip:g_freeGripCfg.enabled=choose(g_freeGripCfg.enabled);break;
        case MSpeedVignette: {
            static const float presets[]={0.f,.35f,.60f,.85f};
            int index=0;float best=1e9f;
            for(int i=0;i<4;++i){const float d=fabsf(g_speedVignette-presets[i]);if(d<best){best=d;index=i;}}
            g_speedVignette=presets[(index+delta+4)%4];break;
        }
        case MFallVignette:g_fallVignette=choose(g_fallVignette);break;
        case MGestureHints:g_gestureHints=choose(g_gestureHints);break;
        case MHands:g_motionHands=choose(g_motionHands);break;
        case MArm:g_menuArm=choose(g_menuArm);break;
        case MGuns:g_menuGuns=choose(g_menuGuns);break;
        case MGunAll:g_gunTracking=choose(g_gunTracking);break;
        case MGunDefaultHand:g_defaultGunHand=activate?1-g_defaultGunHand:delta>0?1:0;break;
        case MGunCycle:g_gunCycleRequired=choose(g_gunCycleRequired);break;
        case MGunDrops:g_enemyGunDrops=choose(g_enemyGunDrops);break;
        case MGunWeight:case MGunRecoil:case MGunRumble: { // 25% steps; off-grid INI values snap to the next step
            int* pct=id==MGunWeight?&g_gunWeightPct:id==MGunRecoil?&g_gunRecoilPct:&g_gunHapticPct;
            *pct=(std::max)(0,(std::min)(200,delta>0?(*pct/25+1)*25:((*pct+24)/25-1)*25));break;
        }
        case MMelee:g_menuMelee=choose(g_menuMelee);break;
        case MParkour:g_menuParkour=choose(g_menuParkour);break;
        case MCrouch:g_armSwingCrouch=choose(g_armSwingCrouch);break;
        case MBalance:g_balanceRoll=choose(g_balanceRoll);break;
        case MPitch:MenuAnimPreference(0)=!choose(!MenuAnimPreference(0));break;
        case MRoll:MenuAnimPreference(1)=!choose(!MenuAnimPreference(1));break;
        case MYaw:MenuAnimPreference(2)=!choose(!MenuAnimPreference(2));break;
        case MViewAnchor:g_viewAnchorBody=choose(g_viewAnchorBody);break;
        case MReticle:g_showReticle=choose(g_showReticle);break;
        case MFlatDraw:g_flatDrawDistance=choose(g_flatDrawDistance);break;
        case MFps:g_menuFps=choose(g_menuFps);break;
        case MFpsCap: {
            static const float values[]={30,36,60,72,90,120,144,0};int index=-1;
            for(int i=0;i<8;++i)if(g_fpsCap==values[i])index=i;
            const float next=values[(index+delta+8)%8];
            if(next==0 && !g_smoothFlagMask){MenuMessage("UNLIMITED UNAVAILABLE: ENGINE LIMITER NOT FOUND");return;}
            g_fpsCap=next;break;
        }
        case MResolution: {
            static const char* values[]={"off","auto","1920x1080","2560x1440","3200x1800","3840x2160","4224x2376"};
            int index=0;for(int i=0;i<7;++i)if(g_menuResolution==values[i])index=i;
            g_menuResolution=values[(index+delta+7)%7];g_menuRestart=true;break;
        }
        case MLens:g_menuLens=choose(g_menuLens);g_menuRestart=true;break;
        case MEx:g_menuEx=choose(g_menuEx);g_menuExAuto=false;g_menuRestart=true;break;
        case MFast:g_fastCapture=choose(g_fastCapture);break;
        case MDebug:g_debug=choose(g_debug&&g_overlay);g_overlay=g_debug;break;
        case MLogging:g_motionHandsDebug=g_armSwingDebug=g_parkourDebug=choose(g_motionHandsDebug||g_armSwingDebug||g_parkourDebug);break;
        case MSize:g_menuSize=(std::max)(.7f,(std::min)(1.6f,g_menuSize+delta*.1f));break;
        case MDistance:g_menuDistance=(std::max)(.8f,(std::min)(2.5f,g_menuDistance+delta*.1f));break;
        case MFlatMode:g_flatMode=1-g_flatMode;FlatScreenSettingsChanged();break;
        case MFlatDistance:g_flatDistance=(std::max)(kFlatDistanceMin,(std::min)(kFlatDistanceMax,roundf((g_flatDistance+delta*.1f)*100)/100));FlatScreenSettingsChanged();break;
        case MFlatWidth:g_flatWidth=(std::max)(kFlatWidthMin,(std::min)(kFlatWidthMax,roundf((g_flatWidth+delta*.1f)*100)/100));FlatScreenSettingsChanged();break;
        case MFlatHeight:g_flatHeight=(std::max)(kFlatHeightMin,(std::min)(kFlatHeightMax,roundf((g_flatHeight+delta*.05f)*100)/100));FlatScreenSettingsChanged();break;
        case MFlatControls:g_flatMenuControls=choose(g_flatMenuControls);break;
        case MFlatCutscene:g_cutsceneMode=1-g_cutsceneMode;break;
        case MGunDown:case MGunRight:case MGunF:case MGunR:case MGunU: {
            int* value=id==MGunDown?&g_gunWristDownDeg[g_menuGunHand]:id==MGunRight?&g_gunWristRightDeg[g_menuGunHand]:
                &g_gunPositionMm[g_menuGunHand][id-MGunF];const int limit=id<=MGunRight?90:200;
            *value=(std::max)(-limit,(std::min)(limit,*value+delta*5));break;
        }
        default:return;
    }
    MenuApplyFeatures();SaveMenuSettings();
}
static void MenuValue(MenuId id,char* out,size_t cap) {
    const char* word=nullptr;bool b=false;bool boolean=true;
    switch(id) {
        case MHands:b=g_motionHands;break;case MArm:b=g_menuArm;break;
        case MGuns:b=g_menuGuns;break;case MGunAll:b=g_gunTracking;break;case MGunCycle:b=g_gunCycleRequired;break;case MGunDrops:b=g_enemyGunDrops;break;case MMelee:b=g_menuMelee;break;case MParkour:b=g_menuParkour;break;
        case MCrouch:b=g_armSwingCrouch;break;case MBalance:b=g_balanceRoll;break;
        case MReticle:b=g_showReticle;break;case MFlatDraw:b=g_flatDrawDistance;break;
        case MViewAnchor:b=g_viewAnchorBody;break;
        case MStickWalkOnly:b=g_stickWalkOnly;break;
        case MSlideGate:b=g_slideRateGate;break;case MJogStride:b=g_jogStrideOn;break;case MHapticStroke:b=g_hapticStroke;break;
        case MJumpPower:b=g_jumpPower;break;case MWallJumpAssist:b=g_wallJumpAssist;break;
        case MOneHandMantle:b=g_oneHandMantle;break;case MClimbSmooth:b=g_climbSmoothing;break;
        case MDoorBarge:b=g_physDoorBarge;break;case MHapticBalance:b=g_physHapticBalance;break;
        case MLandingRoll:b=g_physLandingRoll;break;case MReachToUse:b=g_physReachToUse;break;case MFreeGrip:b=g_freeGripCfg.enabled;break;
        case MFallVignette:b=g_fallVignette;break;case MGestureHints:b=g_gestureHints;break;
        case MSeatedMode:b=g_seatedMode;break;case MSouthpaw:b=g_southpaw;break;
        case MHeightFloorAlign:b=g_heightCfg.floorHeightAlign;break;
        case MPitch:b=!MenuAnimPreference(0);break;case MRoll:b=!MenuAnimPreference(1);break;case MYaw:b=!MenuAnimPreference(2);break;
        case MLens:b=g_menuLens;break;case MFps:b=g_menuFps;break;case MEx:b=g_menuEx;break;case MFast:b=g_fastCapture;break;
        case MFlatControls:b=g_flatMenuControls;break;
        case MDebug:b=g_debug&&g_overlay;break;case MLogging:b=g_motionHandsDebug||g_armSwingDebug||g_parkourDebug;break;
        default:boolean=false;break;
    }
    if(boolean){sprintf_s(out,cap,"%s%s",b?"ON":"OFF",MenuBlockedItem(id)?" (INACTIVE)":"");return;}
    switch(id) {
        case MController:word=g_controllerMode==0?"AUTO":g_controllerMode==1?"QUEST":"GAMEPAD";break;
        case MMoveHeading:word=g_moveHeading==1?"CONTROLLER":"HEAD";
            if(MenuBlockedItem(id)){sprintf_s(out,cap,"%s (INACTIVE)",word);word=nullptr;}break;
        case MTurnMode:word=g_snapTurning?"SNAP":"SMOOTH";break;
        case MPageGuns:sprintf_s(out,cap,"%s%s",g_menuGuns?"ON":"OFF",MenuBlockedItem(MGuns)?" (INACTIVE)":"");break;
        case MGunDefaultHand:word=g_defaultGunHand==0?"LEFT":"RIGHT";
            if(MenuBlockedItem(id)){sprintf_s(out,cap,"%s (INACTIVE)",word);word=nullptr;}break;
        case MGunWeight:case MGunRecoil:case MGunRumble: {
            const int pct=id==MGunWeight?g_gunWeightPct:id==MGunRecoil?g_gunRecoilPct:g_gunHapticPct;
            if(pct<=0)strcpy_s(out,cap,"OFF");else sprintf_s(out,cap,"%d%%",pct);
            if(MenuBlockedItem(id)){char base[24];strcpy_s(base,out);sprintf_s(out,cap,"%s (INACTIVE)",base);}
            break;
        }
        case MBodyVisibility:word=g_bodyVisibility==mevr::BodyMode::Full?"FULL BODY":
            g_bodyVisibility==mevr::BodyMode::Forearms?"FOREARMS":"HANDS";
            if(MenuBlockedItem(id)){sprintf_s(out,cap,"%s (INACTIVE)",word);word=nullptr;}break;
        case MBodyForward:
            sprintf_s(out,cap,"%+d CM%s",g_bodyForwardCm,MenuBlockedItem(id)?" (INACTIVE)":"");break;
        case MHeightPlayMode:word=g_seatedMode?"SEATED":"STANDING";break;
        case MCalibrateHeight:
            if(g_heightCapture.isActive())sprintf_s(out,cap,"HOLD %.0f%%",(double)(g_captureHoldProgress*100.f));
            else if(g_heightCfg.standingEyeHeightM>0.f)sprintf_s(out,cap,"%.2f M",(double)g_heightCfg.standingEyeHeightM);
            else word="UNSET";
            break;
        case MHeightFineTune: {
            const int mm=g_seatedMode?g_heightCfg.seatedOffsetMm:g_heightCfg.standingTrimMm;
            sprintf_s(out,cap,"%+d CM",mm/10);break;
        }
        case MHeightCrouchRatio:
            if(g_heightCfg.crouchDropFraction<=0.f)word="FIXED 25 CM";
            else sprintf_s(out,cap,"%.0f%%",(double)(g_heightCfg.crouchDropFraction*100.f));
            if(MenuBlockedItem(id)){char base[24];strcpy_s(base,word?word:out);sprintf_s(out,cap,"%s (INACTIVE)",base);word=nullptr;}
            break;
        case MTurnSpeed:sprintf_s(out,cap,"%.0f%%",g_smoothTurnSpeed*100.);break;
        case MBalanceInput:word=g_physBalanceInput==mevr::phys::BalanceInput::Head?"HEAD TILT":
            g_physBalanceInput==mevr::phys::BalanceInput::Arms?"ARMS (POLE)":
            g_physBalanceInput==mevr::phys::BalanceInput::Lean?"LEAN":"ALL";
            if(MenuBlockedItem(id)){sprintf_s(out,cap,"%s (INACTIVE)",word);word=nullptr;}break;
        case MBalanceGain:sprintf_s(out,cap,"%.2fX%s",(double)g_physBalanceGain,MenuBlockedItem(id)?" (INACTIVE)":"");break;
        case MSnapAngle:sprintf_s(out,cap,"%.0f DEG",(double)g_snapTurnAngle);break;
        case MUiScale:sprintf_s(out,cap,"%.0f%%",g_gameUiScale*100.);break;
        case MUiHeight:sprintf_s(out,cap,"%+.0f%%",g_gameUiHeight*100.);break;
        case MJumpMode:word=g_jumpMode==mevr::JumpModeOverhead?"OVERHEAD":g_jumpMode==mevr::JumpModeButton?"BUTTON":"THRUST";
            if(MenuBlockedItem(id)){sprintf_s(out,cap,"%s (INACTIVE)",word);word=nullptr;}break;
        case MSwingEffort:sprintf_s(out,cap,"%.0f%%%s",g_swingEffort*100.,MenuBlockedItem(id)?" (INACTIVE)":"");break;
        case MHaptics:if(g_hapticStrength<=0)word="OFF";else sprintf_s(out,cap,"%.0f%%",g_hapticStrength*100.);
            if(MenuBlockedItem(id)){char base[24];strcpy_s(base,word?word:out);sprintf_s(out,cap,"%s (INACTIVE)",base);word=nullptr;}break;
        case MSpeedVignette:
            if(g_speedVignette<=0.f)word="OFF";
            else if(fabsf(g_speedVignette-.35f)<.01f)word="LOW";
            else if(fabsf(g_speedVignette-.60f)<.01f)word="MEDIUM";
            else if(fabsf(g_speedVignette-.85f)<.01f)word="HIGH";
            else sprintf_s(out,cap,"%.0f%%",g_speedVignette*100.);
            break;
        case MFpsCap:if(g_fpsCap==0)word=g_menuUnlimitedFailed?"UNAVAILABLE":"UNLIMITED";else sprintf_s(out,cap,"%.0f",(double)g_fpsCap);break;
        case MResolution:word=g_menuResolution.c_str();break;
        case MSize:sprintf_s(out,cap,"%.2f M",(double)g_menuSize);break;
        case MDistance:sprintf_s(out,cap,"%.2f M",(double)g_menuDistance);break;
        case MFlatMode:word=g_flatMode==1?"HEAD":"WORLD";break;
        case MFlatCutscene:word=g_cutsceneMode==1?"STEREO":"FLAT";break;
        case MFlatDistance:sprintf_s(out,cap,"%.2f M",(double)g_flatDistance);break;
        case MFlatWidth:sprintf_s(out,cap,"%.2f M - %.0f DEG",(double)g_flatWidth,(double)mevr::flatWidthDegrees(g_flatWidth,g_flatDistance));break;
        case MFlatHeight:sprintf_s(out,cap,"%+.2f M",(double)g_flatHeight);break;
        case MGunHand:word=g_menuGunHand==0?"LEFT":"RIGHT";break;
        case MGunDown:sprintf_s(out,cap,"%+d DEG",g_gunWristDownDeg[g_menuGunHand]);break;
        case MGunRight:sprintf_s(out,cap,"%+d DEG",g_gunWristRightDeg[g_menuGunHand]);break;
        case MGunF:case MGunR:case MGunU:sprintf_s(out,cap,"%+d MM",g_gunPositionMm[g_menuGunHand][id-MGunF]);break;
        default:word="";break;
    }
    if(word)strcpy_s(out,cap,word);
}

static bool VrMenuInputTick(XrTime, bool focused,bool y,bool a,bool b,bool other,float x,float z,bool* shortY) {
    const uint64_t now=GetTickCount64();
    const mevr::MenuInput input{focused,y,a,b,other,x,z};
    const auto events=g_menuInput.sample(now,input,g_menuOpen);
    if(events.open)MenuOpen(now);
    if(events.close && !g_menuClosing)MenuClose();
    if(events.shortY)g_menuYUntil=now+100;
    if(g_menuOpen && !g_menuClosing) {
        if(g_heightCapture.isActive()) {
            // Input lockout during guided capture: VrMenuHeightCaptureTick handles hold and B cancel.
        } else {
            int count=0;const auto* items=MenuItems(&count);
            if(events.back) {if(g_menuPage==0)MenuClose();else {g_menuPage=MenuParentPage();g_menuRow=0;}}
            else if(events.row)g_menuRow=(g_menuRow+events.row+count)%count;
            else if(events.accept)MenuActivate(items[g_menuRow].id,0);
            else if(events.value) {
                const auto id=items[g_menuRow].id;
                if(id<=MFps || id==MSize || id==MDistance || (id>=MDebug && id<=MGunU) || (id>=MController&&id<=MSeatedMode)||(id>=MFlatMode&&id<=MFlatCutscene))MenuActivate(id,events.value);
            }
        }
    }
    if(g_menuPausePending || g_menuClosing) {
        const int paused=MenuPaused();
        if(g_menuPausePending && paused==1) {
            g_menuPausePending=false;g_menuOwnsPause=true;MenuMessage("GAME PAUSED - CHANGES SAVE AUTOMATICALLY");
        } else if(g_menuClosing && paused==0)MenuFinishClose();
        else if(now>=g_menuPauseDeadline) {
            g_menuPausePending=false;g_menuClosing=false;
            MenuMessage("PAUSE DID NOT CONFIRM - DONE TO CLOSE OR RETRY");
        }
    }
    const bool blocked=g_menuOpen || g_menuInput.waitNeutral || !focused || now<g_menuPulseUntil;
    InterlockedExchange(&g_menuBlocksGameplay,blocked?1:0);
    if(blocked) {
        MEVR_XINPUT_STATE state{};
        if(focused && now<g_menuPulseUntil)state.Gamepad.wButtons=MEVR_PAD_START;
        EnterCriticalSection(&g_padLock);state.dwPacketNumber=g_pad.dwPacketNumber+1;g_pad=state;LeaveCriticalSection(&g_padLock);
        g_padSentLX=g_padSentLY=g_padSentRX=0;
    }
    *shortY=!blocked && now<g_menuYUntil;
    return blocked;
}

// CPU-rasterized version of the existing debug font, uploaded only when text changes.
// Independent swapchain: never split across eyes or scaled with game resolution.
static XrSwapchain g_menuSwap=XR_NULL_HANDLE;
static std::vector<ID3D11Texture2D*> g_menuImages;
static ID3D11Texture2D* g_menuUpload=nullptr;
static const int kMenuW=1200,kMenuH=1000;
static std::vector<uint32_t> g_menuPixels;
static std::string g_menuLastImage;
static void MenuRect(int x,int y,int w,int h,uint32_t colour) {
    for(int row=(std::max)(0,y);row<(std::min)(kMenuH,y+h);++row)
        for(int col=(std::max)(0,x);col<(std::min)(kMenuW,x+w);++col)g_menuPixels[row*kMenuW+col]=colour;
}
static void MenuText(int x,int y,const char* text,int scale,uint32_t colour) {
    for(int i=0;text[i];++i) {
        const auto* glyph=kFont[GlyphIndex(text[i])];
        for(int r=0;r<7;++r)for(int c=0;c<5;++c)
            if(glyph[r]&(0x10>>c))MenuRect(x+i*6*scale+c*scale,y+r*scale,scale,scale,colour);
    }
}
static bool MenuEnsureSwapchain() {
    if(g_menuSwap && g_menuUpload)return true;
    if(!g_dev11 || !g_xrSession)return false;
    if(g_menuSwap){xrDestroySwapchain(g_menuSwap);g_menuSwap=XR_NULL_HANDLE;g_menuImages.clear();}
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    info.format=g_scFormat;info.sampleCount=1;info.width=kMenuW;info.height=kMenuH;info.faceCount=info.arraySize=info.mipCount=1;
    if(XR_FAILED(xrCreateSwapchain(g_xrSession,&info,&g_menuSwap)))return false;
    uint32_t count=0;
    if(XR_FAILED(xrEnumerateSwapchainImages(g_menuSwap,0,&count,nullptr)) || !count)return false;
    std::vector<XrSwapchainImageD3D11KHR> images(count,{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    if(XR_FAILED(xrEnumerateSwapchainImages(g_menuSwap,count,&count,(XrSwapchainImageBaseHeader*)images.data())))return false;
    g_menuImages.clear();for(auto& i:images)g_menuImages.push_back(i.texture);
    D3D11_TEXTURE2D_DESC desc{};desc.Width=kMenuW;desc.Height=kMenuH;desc.MipLevels=desc.ArraySize=1;
    desc.Format=(DXGI_FORMAT)g_scFormat;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;
    if(FAILED(g_dev11->CreateTexture2D(&desc,nullptr,&g_menuUpload)))return false;
    g_menuPixels.resize(kMenuW*kMenuH);g_menuLastImage.clear();return true;
}
static bool MenuIsAdjustable(MenuId id) {
    return id<=MFps || id==MSize || id==MDistance || (id>=MDebug && id<=MGunU) ||
           (id>=MController&&id<=MSeatedMode) || (id>=MFlatMode&&id<=MFlatCutscene);
}
static void MenuRowLayout(int count, int* outY0, int* outStep, int* outBoxOff, int* outBoxH) {
    if (count >= 9)      { *outY0 = 140; *outStep = 62; *outBoxOff = 10; *outBoxH = 50; }
    else if (count == 8) { *outY0 = 144; *outStep = 70; *outBoxOff = 12; *outBoxH = 56; }
    else                 { *outY0 = 152; *outStep = 80; *outBoxOff = 14; *outBoxH = 64; }
}
static bool MenuPointerHoverAndClick(float u, float v, bool clicked, int* outHoverRow) {
    if (outHoverRow) *outHoverRow = -1;
    if (!g_menuOpen || g_menuClosing || g_heightCapture.isActive()) return false;
    int count = 0;
    const auto* items = MenuItems(&count);
    if (count <= 0) return false;
    int y0 = 0, step = 0, boxOff = 0, boxH = 0;
    MenuRowLayout(count, &y0, &step, &boxOff, &boxH);
    const int px = (int)(u * (float)kMenuW);
    const int py = (int)(v * (float)kMenuH);
    int hitRow = -1;
    if (px >= 28 && px <= 1172) {
        for (int i = 0; i < count; ++i) {
            const int top = y0 + i * step - boxOff;
            if (py >= top && py < top + boxH) { hitRow = i; break; }
        }
    }
    if (outHoverRow) *outHoverRow = hitRow;
    if (hitRow >= 0) {
        g_menuRow = hitRow;
        if (clicked) {
            const MenuId id = items[hitRow].id;
            if (MenuIsAdjustable(id) && px >= 760 && px < 960) {
                MenuActivate(id, -1);
            } else {
                MenuActivate(id, 0);
            }
            return true;
        }
    }
    return false;
}
static uint32_t MenuColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    const bool bgra = g_scFormat == DXGI_FORMAT_B8G8R8A8_UNORM || g_scFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    return bgra ? (((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b)
                : (((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r);
}
static void MenuRasterize(int count,const MenuItem* items,const char values[][64],const char* fpsText,const char* hintBanner=nullptr,uint32_t hintRgb=0) {
        const uint32_t bgPanel = MenuColor(244, 246, 248); // Mirror's Edge crisp off-white
        const uint32_t inkDark = MenuColor(24, 28, 34);    // Deep charcoal text
        const uint32_t inkDim  = MenuColor(132, 142, 154); // Muted grey for blocked/meta text
        const uint32_t red     = MenuColor(230, 36, 36);   // Runner Vision red
        const uint32_t white   = MenuColor(255, 255, 255);
        const uint32_t divider = MenuColor(208, 214, 220);
        const uint32_t rowAlt  = MenuColor(234, 238, 242);
        const uint32_t hudBg   = MenuColor(18, 22, 28);
        uint32_t bannerCol = red;
        if (hintRgb != 0) {
            bannerCol = MenuColor((uint8_t)((hintRgb >> 16) & 0xFF),
                                  (uint8_t)((hintRgb >> 8) & 0xFF),
                                  (uint8_t)(hintRgb & 0xFF));
        }
        if(g_menuOpen) {
            std::fill(g_menuPixels.begin(), g_menuPixels.end(), bgPanel);
            // Runner Vision red top bar & crisp frame border
            MenuRect(0, 0, kMenuW, 10, red);
            MenuRect(0, kMenuH - 4, kMenuW, 4, divider);
            MenuRect(0, 0, 4, kMenuH, divider);
            MenuRect(kMenuW - 4, 0, 4, kMenuH, divider);

            static const char* titles[]={"VR SETTINGS","HANDS AND MOVEMENT","COMFORT AND HEIGHT","DISPLAY AND BODY",
                "CALIBRATION","TROUBLESHOOTING","GUN ALIGNMENT","RESTORE DEFAULTS?","CONTROLS AND TURNING",
                "MOVEMENT FEEL","PARKOUR ASSISTS","COMFORT EXTRAS","HEIGHT AND POSTURE","FLAT SCREEN",
                "PHYSICAL INTERACTIONS","GUNS"};
            MenuText(44, 34, titles[g_menuPage], 5, inkDark);
            MenuText(950, 44, "MIRROR'S EDGE", 2, red);
            MenuRect(44, 92, 1112, 3, red);

            if(g_menuPage==2) {
                char live[112];
                if(g_heightSample.stageAvailable && g_heightSample.stageHeadValid)
                    sprintf_s(live,"FLOOR: STAGE   LIVE EYE: %.2f M   CROUCH DROP: %.2f M",
                        (double)g_heightSample.stageHeadY,(double)g_lastVerticalOffsets.thresholds.crouchDropM);
                else if(g_heightSample.stageAvailable)
                    sprintf_s(live,"FLOOR: STAGE (WAITING FOR TRACKED HEAD)   CROUCH: %.2f M",
                        (double)g_lastVerticalOffsets.thresholds.crouchDropM);
                else
                    sprintf_s(live,"FLOOR: LOCAL FALLBACK   CROUCH DROP: %.2f M",
                        (double)g_lastVerticalOffsets.thresholds.crouchDropM);
                MenuText(44, 104, live, 2, inkDim);
            }
            int y0 = 0, step = 0, boxOff = 0, boxH = 0;
            MenuRowLayout(count, &y0, &step, &boxOff, &boxH);
            const int textScale = count >= 9 ? 3 : 4;
            const int charW = 6 * textScale;
            for(int i=0;i<count;++i) {
                const int y = y0 + i * step;
                const bool selected = (i == g_menuRow);
                if (selected) {
                    MenuRect(28, y - boxOff, 1144, boxH, red);
                } else if (i % 2 == 1) {
                    MenuRect(28, y - boxOff, 1144, boxH, rowAlt);
                }
                const uint32_t ink = selected ? white : (MenuBlockedItem(items[i].id) ? inkDim : inkDark);
                const uint32_t valInk = selected ? white : (MenuBlockedItem(items[i].id) ? inkDim : red);
                MenuText(48, y, items[i].label, textScale, ink);
                if (values[i][0]) {
                    MenuText(1148 - (int)strlen(values[i]) * charW, y, values[i], textScale, valInk);
                }
            }
            MenuRect(44, 742, 1112, 2, divider);
            const MenuId selectedId = items[g_menuRow].id;
            std::string help = items[g_menuRow].help;
            if(MenuBlockedItem(selectedId)) {
                if(selectedId==MTurnSpeed)help="SELECT SMOOTH TURNING TO ADJUST ITS SPEED.";
                else if(selectedId==MSnapAngle)help="SELECT SNAP TURNING TO ADJUST ITS ANGLE.";
                else if(selectedId==MBodyForward)help="SELECT FULL BODY VISIBILITY TO ADJUST BODY FORWARD.";
                else if(selectedId==MHeightFloorAlign)help="UNAVAILABLE WITHOUT OPENXR STAGE FLOOR SPACE.";
                else if(g_standardControllerActive&&selectedId!=MFast)help="MOTION FEATURES RESUME WHEN YOU SWITCH BACK TO QUEST.";
                else help="INACTIVE: ENABLE THE PARENT FEATURE FIRST. YOUR CHOICE IS REMEMBERED.";
            }
            size_t split = help.size() > 61 ? help.rfind(' ', 61) : std::string::npos;
            if(split!=std::string::npos){
                MenuText(44, 766, help.substr(0,split).c_str(), 3, inkDark);
                MenuText(44, 798, help.substr(split+1).c_str(), 3, inkDark);
            } else {
                MenuText(44, 766, help.c_str(), 3, inkDark);
            }
            if(g_heightCapture.isActive()) {
                MenuRect(44, 836, 1112, 18, divider);
                const int fillW=(int)(1112.f*mevr::height::clampf(g_captureHoldProgress,0.f,1.f));
                if(fillW>0)MenuRect(44, 836, fillW, 18, red);
            }
            MenuText(44, 864, g_menuStatus, 2, red);
            MenuRect(44, 896, 1112, 2, divider);
            MenuText(44, 914, "LASER + TRIGGER OR STICK + A: SELECT / ADJUST", 3, inkDim);
            MenuText(44, 952, "B: BACK   HOLD Y: CLOSE", 3, inkDim);
            MenuText(980, 952, fpsText, 3, inkDim);
        } else {
            std::fill(g_menuPixels.begin(), g_menuPixels.end(), hudBg);
            if(fpsText && fpsText[0]) {
                MenuRect(0, 0, 300, 4, red);
                MenuText(20, 22, fpsText, 5, white);
            }
            if(hintBanner && hintBanner[0]) {
                MenuRect(2, 102, 1196, 3, bannerCol); MenuRect(2, 185, 1196, 3, bannerCol);
                MenuRect(2, 102, 3, 86, bannerCol);   MenuRect(1195, 102, 3, 86, bannerCol);
                const int textW = (int)strlen(hintBanner) * 18;
                const int x = (std::max)(16, (kMenuW - textW) / 2);
                MenuText(x, 134, hintBanner, 3, white);
            }
        }
}
static int VrMenuLayers(XrTime when, XrCompositionLayerQuad* outLayers, int maxLayers) {
    static double fpsAt=0;static int fpsFrames=0;static float fps=0;
    const double now=NowMs();++fpsFrames;
    if(now-fpsAt>=500){fps=(float)(fpsFrames*1000.0/(now-fpsAt));fpsFrames=0;fpsAt=now;}
    char disarmHint[96]{};
    uint32_t hintRgb=0;
    if(!g_menuOpen) {
        AcquireSRWLockShared(&g_disarmHintLock);
        if(g_disarmHintText[0]) { strncpy_s(disarmHint,g_disarmHintText,_TRUNCATE); hintRgb=g_disarmHintRgb; }
        ReleaseSRWLockShared(&g_disarmHintLock);
    }
    const mevr::Hint activeHint=(!g_menuOpen && !disarmHint[0] && g_hintsGameplayActive)
        ? g_hintTracker.current() : mevr::Hint::None;
    const char* hintBanner=disarmHint[0]?disarmHint:((activeHint!=mevr::Hint::None)?mevr::hintText(activeHint):"");
    const bool showHint=hintBanner[0]!='\0';
    if(!g_menuOpen && !g_menuFps && !showHint){g_menuLastQuadValid=false;return 0;}
    if(maxLayers<=0 || !MenuEnsureSwapchain()){g_menuLastQuadValid=false;return 0;}
    int count=0;const auto* items=MenuItems(&count);if(count>12)count=12;
    std::string signature=g_menuStatus;signature+=std::to_string(g_menuPage)+":"+std::to_string(g_menuRow);
    signature+=g_menuOpen?"OPEN_ME":"HUD_ME";
    char fpsText[48];sprintf_s(fpsText,"%.0f FPS",(double)fps);
    if(g_menuOpen || g_menuFps)signature+=fpsText;
    if(g_menuOpen && g_menuPage==2) {
        char liveSig[64];
        sprintf_s(liveSig,"|HT:%d:%d:%.2f:%d",(int)g_heightSample.stageAvailable,
            (int)g_heightSample.stageHeadValid,(double)g_heightSample.stageHeadY,
            (int)(g_captureHoldProgress*100.f));
        signature+=liveSig;
    }
    if(showHint){signature+="|H:";signature+=hintBanner;signature+="|C:";signature+=std::to_string(hintRgb);}
    char values[12][64]{};for(int i=0;i<count;++i){MenuValue(items[i].id,values[i],sizeof(values[i]));signature+=values[i];}
    if(signature!=g_menuLastImage) {
        MenuRasterize(count,items,values,(g_menuOpen||g_menuFps)?fpsText:"",showHint?hintBanner:nullptr,hintRgb);
        g_ctx11->UpdateSubresource(g_menuUpload,0,nullptr,g_menuPixels.data(),kMenuW*4,0);
        g_menuLastImage=signature;
    }
    uint32_t index=0;XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if(XR_FAILED(xrAcquireSwapchainImage(g_menuSwap,&ai,&index))){g_menuLastQuadValid=false;return 0;}
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wi.timeout=XR_INFINITE_DURATION;
    const bool ready=XR_SUCCEEDED(xrWaitSwapchainImage(g_menuSwap,&wi));
    if(ready && index<g_menuImages.size())g_ctx11->CopyResource(g_menuImages[index],g_menuUpload);
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    const bool released=XR_SUCCEEDED(xrReleaseSwapchainImage(g_menuSwap,&ri));
    if(!ready || !released){g_menuLastQuadValid=false;return 0;}
    int emitted=0;
    if(g_menuOpen) {
        if (g_menuPlacementSpace != g_xrSpace) {
            g_menuPlacementSpace = g_xrSpace;
            g_menuPlacement.valid = false;
        }
        const float panelDist = g_menuFromTheatre ? g_flatDistance : g_menuDistance;
        const float panelW    = g_menuFromTheatre ? (std::min)(1.65f, g_flatWidth * 0.85f) : g_menuSize;
        const float panelH    = panelW * (float)kMenuH / (float)kMenuW;
        if (!g_menuPlacement.valid && g_xrSpace != XR_NULL_HANDLE) {
            mevr::FlatVec3 head; mevr::FlatQuat headQ;
            if (FlatLocateHead(when, &head, &headQ)) {
                float yaw = 0.0f;
                mevr::flatHeadYaw(headQ, &yaw);
                g_menuPlacement = mevr::flatPlace(head, yaw, panelDist, -0.05f);
            }
        }
        auto& layer = outLayers[emitted++];
        layer = { XR_TYPE_COMPOSITION_LAYER_QUAD };
        layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        layer.subImage.swapchain = g_menuSwap;
        layer.subImage.imageRect = { {0, 0}, {kMenuW, kMenuH} };
        layer.size = { panelW, panelH };
        if (g_menuPlacement.valid && g_xrSpace != XR_NULL_HANDLE) {
            layer.space = g_xrSpace;
            layer.pose.position = { g_menuPlacement.centre.x, g_menuPlacement.centre.y, g_menuPlacement.centre.z };
            layer.pose.orientation = { g_menuPlacement.orientation.x, g_menuPlacement.orientation.y,
                                       g_menuPlacement.orientation.z, g_menuPlacement.orientation.w };
        } else {
            layer.space = g_viewSpace;
            layer.pose.orientation.w = 1;
            layer.pose.position = { 0, -.08f, -panelDist };
        }
        g_menuLastQuad = layer;
        g_menuLastQuadValid = true;
        return emitted;
    }
    g_menuLastQuadValid = false;
    if(g_menuFps && emitted<maxLayers) {
        auto& layer=outLayers[emitted++];
        layer={XR_TYPE_COMPOSITION_LAYER_QUAD};layer.space=g_viewSpace;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation.w=1;layer.subImage.swapchain=g_menuSwap;
        layer.pose.position={.45f,-.4f,-1.5f};layer.size={.22f,.065f};
        layer.subImage.imageRect={{0,0},{300,85}};
    }
    if(showHint && emitted<maxLayers) {
        auto& layer=outLayers[emitted++];
        layer={XR_TYPE_COMPOSITION_LAYER_QUAD};layer.space=g_viewSpace;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation.w=1;layer.subImage.swapchain=g_menuSwap;
        layer.pose.position={0.f,-.34f,-1.5f};layer.size={.90f,.068f};
        layer.subImage.imageRect={{0,100},{1200,90}};
    }
    return emitted;
}

// ---- Pre-game first-launch height calibration screen (world-locked in the void) ----
static mevr::PreGameHeightGate g_preGameHeightGate;
static XrTime                  g_preGamePrevTime = 0;
static mevr::FlatPlacement     g_preGamePlacement;
static mevr::FlatVec3          g_preGameLastHead;
static bool                    g_preGameHaveLastHead = false;
static XrSpace                 g_preGamePlacementSpace = XR_NULL_HANDLE;

static void PreGameHeightGateSpaceSwapped() {
    g_preGamePlacement.valid = false;
    g_preGameHaveLastHead = false;
    g_preGamePlacementSpace = XR_NULL_HANDLE;
}

static void PreGameHeightGateReopen() {
    g_heightCfg.seatedMode = g_seatedMode;
    g_preGameHeightGate.reset();
    if (g_preGameHeightGate.evaluateStartup(g_heightCfg)) {
        g_floorOracle.requestRefresh();
        PreGameHeightGateSpaceSwapped();
        g_preGamePrevTime = 0;
        if (g_menuOpen) MenuFinishClose();
        Log("[height] height calibration screen reopened after reset");
    }
}

static bool PreGameHeightGateActive() {
    g_heightCfg.seatedMode = g_seatedMode;
    if (!g_preGameHeightGate.evaluated) {
        if (g_preGameHeightGate.evaluateStartup(g_heightCfg)) {
            g_floorOracle.requestRefresh();
            PreGameHeightGateSpaceSwapped();
            g_preGamePrevTime = 0;
            Log("[height] pre-game height calibration opened (StandingEyeHeightM unset)");
        }
    }
    return g_preGameHeightGate.active;
}

static void PreGameHeightGateTick(XrTime when, bool focused, bool holdActive, bool seatedPressed, bool skipPressed) {
    if (!g_preGameHeightGate.active) return;
    float dt = 1.0f / 72.0f;
    if (g_preGamePrevTime != 0 && when > g_preGamePrevTime) {
        dt = (float)((double)(when - g_preGamePrevTime) * 1e-9);
    }
    g_preGamePrevTime = when;
    g_heightCfg.seatedMode = g_seatedMode;
    const auto res = g_preGameHeightGate.tick(
        g_heightSample, focused, holdActive, seatedPressed, skipPressed, dt, &g_heightCfg);
    HeightSendCaptureHaptic(res.haptic);
    if (res.action == mevr::PreGameAction::None) return;

    g_preGamePrevTime = 0;
    g_menuInput.quarantine();
    FlatScreenSettingsChanged();
    if (res.action == mevr::PreGameAction::CalibratedStage) {
        g_floorOracle.requestRefresh();
        g_localCalibratedBaseline = false;
        SaveMenuSettings();
        Log("[height] pre-game standing height calibrated: %.3f m (STAGE); saved to mevr.ini",
            res.committedHeightM);
    } else if (res.action == mevr::PreGameAction::CalibratedLocal) {
        g_crouchBaselineY = res.committedLocalY;
        g_haveCrouchBaseline = true;
        g_localCalibratedBaseline = true;
        Log("[height] pre-game LOCAL baseline calibrated at head Y %+.3f m", res.committedLocalY);
    } else if (res.action == mevr::PreGameAction::SwitchToSeated) {
        HeightApplySeatedToggle(true);
        SaveMenuSettings();
        Log("[height] pre-game calibration switched to Seated mode; saved to mevr.ini");
    } else if (res.action == mevr::PreGameAction::Skipped) {
        Log("[height] pre-game height calibration skipped for this session");
    }
}

static void MenuRasterizePreGameHeight() {
    const uint32_t bgPanel = MenuColor(244, 246, 248);
    const uint32_t inkDark = MenuColor(24, 28, 34);
    const uint32_t inkDim  = MenuColor(120, 130, 142);
    const uint32_t red     = MenuColor(230, 36, 36);
    const uint32_t divider = MenuColor(208, 214, 220);
    std::fill(g_menuPixels.begin(), g_menuPixels.end(), bgPanel);

    MenuRect(0, 0, kMenuW, 10, red);
    MenuRect(0, kMenuH - 4, kMenuW, 4, divider);
    MenuRect(0, 0, 4, kMenuH, divider);
    MenuRect(kMenuW - 4, 0, 4, kMenuH, divider);

    MenuText(50, 48, "HEIGHT CALIBRATION", 5, inkDark);
    MenuText(950, 56, "MIRROR'S EDGE", 2, red);
    MenuText(50, 106, "ONE-TIME SETUP BEFORE ENTERING THE GAME", 3, inkDim);
    MenuRect(50, 144, 1100, 3, red);

    char live[112];
    if (g_heightSample.stageAvailable && g_heightSample.stageHeadValid) {
        sprintf_s(live, "FLOOR TRACKING: STAGE    LIVE EYE HEIGHT: %.2f M",
            (double)g_heightSample.stageHeadY);
    } else if (g_heightSample.stageAvailable) {
        sprintf_s(live, "FLOOR TRACKING: STAGE    WAITING FOR TRACKED HEAD...");
    } else {
        sprintf_s(live, "FLOOR TRACKING: LOCAL FALLBACK (NO STAGE FLOOR)");
    }
    MenuText(50, 174, live, 3, red);

    MenuText(50, 252, "1. STAND UP STRAIGHT ON LEVEL GROUND", 4, inkDark);
    MenuText(50, 320, "2. LOOK STRAIGHT AHEAD (LEVEL GAZE)", 4, inkDark);
    MenuText(50, 388, "3. HOLD BOTH GRIPS OR A FOR 1.0 SECOND", 4, inkDark);
    MenuText(50, 456, "4. RELEASE TO SAVE AND ENTER THE GAME", 4, inkDark);

    const float prog = mevr::height::clampf(g_preGameHeightGate.holdProgress, 0.0f, 1.0f);
    MenuRect(50, 548, 1100, 44, divider);
    const int fillW = (int)(1100.0f * prog);
    if (fillW > 0) MenuRect(50, 548, fillW, 44, red);
    char pct[32];
    sprintf_s(pct, "HOLD PROGRESS: %3.0f%%", (double)(prog * 100.0f));
    MenuText(50, 610, pct, 3, inkDark);

    const char* status = (g_preGameHeightGate.statusText && g_preGameHeightGate.statusText[0])
                         ? g_preGameHeightGate.statusText
                         : "STAND STRAIGHT, LOOK LEVEL, HOLD BOTH GRIPS OR A FOR 1.0 S";
    MenuRect(50, 676, 1100, 2, divider);
    MenuText(50, 706, status, 3, red);

    MenuRect(50, 824, 1100, 2, divider);
    MenuText(50, 856, "GRIPS / A: CALIBRATE STANDING HEIGHT    B: SKIP", 3, inkDark);
    MenuText(50, 912, "SAVED TO MEVR.INI - RECALIBRATE ANYTIME IN VR SETTINGS", 2, inkDim);
}

static int PreGameHeightGateLayers(XrTime when, XrCompositionLayerQuad* outLayers, int maxLayers) {
    if (!g_preGameHeightGate.active || maxLayers <= 0 || !MenuEnsureSwapchain()) return 0;

    char sig[256];
    sprintf_s(sig, "PREGAME|%d|%d|%.2f|%d|%s",
        (int)g_heightSample.stageAvailable,
        (int)g_heightSample.stageHeadValid,
        (double)g_heightSample.stageHeadY,
        (int)(g_preGameHeightGate.holdProgress * 100.0f),
        g_preGameHeightGate.statusText ? g_preGameHeightGate.statusText : "");
    if (g_menuLastImage != sig) {
        MenuRasterizePreGameHeight();
        g_ctx11->UpdateSubresource(g_menuUpload, 0, nullptr, g_menuPixels.data(), kMenuW * 4, 0);
        g_menuLastImage = sig;
    }

    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (XR_FAILED(xrAcquireSwapchainImage(g_menuSwap, &ai, &index))) return 0;
    XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wi.timeout = XR_INFINITE_DURATION;
    const bool ready = XR_SUCCEEDED(xrWaitSwapchainImage(g_menuSwap, &wi));
    if (ready && index < g_menuImages.size()) g_ctx11->CopyResource(g_menuImages[index], g_menuUpload);
    XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    const bool released = XR_SUCCEEDED(xrReleaseSwapchainImage(g_menuSwap, &ri));
    if (!ready || !released) return 0;

    // World-locked placement in LOCAL space so straightening posture / leveling gaze
    // never drags the calibration panel with the headset.
    if (g_preGamePlacementSpace != g_xrSpace) {
        g_preGamePlacementSpace = g_xrSpace;
        g_preGamePlacement.valid = false;
        g_preGameHaveLastHead = false;
    }
    const float panelDistM  = 1.80f;
    const float panelWidthM = 1.50f;
    const float panelHeightM = panelWidthM * (float)kMenuH / (float)kMenuW;

    mevr::FlatVec3 head;
    mevr::FlatQuat headQ;
    if (FlatLocateHead(when, &head, &headQ)) {
        if (mevr::flatNeedsPlacement(g_preGamePlacement, g_preGameHaveLastHead, g_preGameLastHead, head)) {
            float yaw = g_preGamePlacement.yaw;
            mevr::flatHeadYaw(headQ, &yaw);
            g_preGamePlacement = mevr::flatPlace(head, yaw, panelDistM, 0.0f);
        }
        g_preGameLastHead = head;
        g_preGameHaveLastHead = true;
    }

    auto& layer = outLayers[0];
    layer = { XR_TYPE_COMPOSITION_LAYER_QUAD };
    layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    layer.subImage.swapchain = g_menuSwap;
    layer.subImage.imageRect = { {0, 0}, {kMenuW, kMenuH} };
    layer.size = { panelWidthM, panelHeightM };
    if (g_preGamePlacement.valid && g_xrSpace != XR_NULL_HANDLE) {
        layer.space = g_xrSpace;
        layer.pose.position = { g_preGamePlacement.centre.x, g_preGamePlacement.centre.y, g_preGamePlacement.centre.z };
        layer.pose.orientation = { g_preGamePlacement.orientation.x, g_preGamePlacement.orientation.y,
                                   g_preGamePlacement.orientation.z, g_preGamePlacement.orientation.w };
    } else {
        layer.space = g_viewSpace;
        layer.pose.position = { 0.0f, 0.0f, -panelDistM };
        layer.pose.orientation = { 0.0f, 0.0f, 0.0f, 1.0f };
    }
    return 1;
}
