// Included after configuration/rig definitions. All UI work runs on Present;
// the game sees only a neutral pad or an explicit pause-button pulse.
#include "vr_menu_state.h"
#include "vr_defaults.inl"

static bool g_menuOpen = false, g_menuClosing = false, g_menuOwnsPause = false;
static bool g_menuPausePending = false, g_menuReady = false, g_menuRestart = false;
static bool VrMenuSuppressesPauseFlat() { return g_menuOpen || g_menuClosing || g_menuPausePending; }
static bool g_menuArm = true, g_menuGuns = true, g_menuMelee = true, g_menuParkour = true;
static bool g_menuFps = false, g_menuEx = true, g_menuLens = false;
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
    MSpeedVignette, MFallVignette, MGestureHints, MMoveHeading, MSouthpaw, MBodyVisibility,
    MHeightPlayMode, MHeightFloorAlign, MHeightFineTune, MHeightCrouchRatio, MViewAnchor, MSeatedMode,
    MPageControls,
    MBack, MDone, MConfirmReset, MPageHands, MPageComfort, MPageGraphics, MPageCalibration, MPageTrouble,
    MPageFeel, MPageAssists, MPageVignette, MPageHeight, MResetHints, MCalibrateHeight, MResetGun, MResetHeight,
    MPageFlat, MFlatMode, MFlatDistance, MFlatWidth, MFlatHeight, MFlatControls, MFlatCutscene, MPagePhysical,
    MPageGuns
};
struct MenuItem { MenuId id; const char* label; const char* help; };
static const MenuItem kMenuRoot[] = {
    {MPageHands,"HANDS AND MOVEMENT","CHOOSE YOUR MOTION CONTROL FEATURES"},
    {MPageControls,"CONTROLLERS AND TURNING","INPUT DEVICE, SNAP TURN AND SMOOTH TURN SPEED"},
    {MPageComfort,"COMFORT","CAMERA MOTION AND PHYSICAL CROUCHING"},
    {MPageGraphics,"GRAPHICS AND PERFORMANCE","FRAME CAP, RESOLUTION AND EFFECTS"},
    {MPageCalibration,"CALIBRATION AND MENU","RECENTER, GUN ALIGNMENT AND PANEL SIZE"},
    {MPageTrouble,"TROUBLESHOOTING","DIAGNOSTICS AND GRAPHICS COMPATIBILITY"},
    {MDone,"DONE","CLOSE SETTINGS AND RETURN TO THE GAME"}
};
static const MenuItem kMenuControls[] = {
    {MController,"CONTROLLER","AUTO SWITCHES ON INPUT. GAMEPAD DISABLES MOTION GESTURES"},
    {MMoveHeading,"MOVE HEADING","HEAD MOVES WHERE YOU LOOK. CONTROLLER FOLLOWS YOUR HAND"},
    {MSouthpaw,"SOUTHPAW STICKS","SWAP LEFT AND RIGHT THUMBSTICKS ON QUEST CONTROLLERS"},
    {MTurnMode,"TURNING","SMOOTH OR ONE SNAP PER STICK DEFLECTION"},
    {MTurnSpeed,"SMOOTH SPEED","PERCENT OF THE ORIGINAL GAME SPEED. DEFAULT 100"},
    {MSnapAngle,"SNAP ANGLE","DEGREES PER TURN. RELEASE STICK TO CENTER TO REPEAT"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
static const MenuItem kMenuHands[] = {
    {MHands,"HAND TRACKING","GRIP MAKES A FIST. RIGHT STICK UP: JUMP; DOWN: TURN"},
    {MArm,"ARM SWING LOCOMOTION","INCLUDES THE ARM JUMP GESTURE. SEE PARKOUR FEEL"},
    {MPageGuns,"GUNS","TRACKED AIM, WEIGHT, RECOIL, RUMBLE AND PUMP/BOLT"},
    {MMelee,"MELEE","PHYSICAL PUNCHES AND TWO-HAND DISARM"},
    {MParkour,"MOTION PARKOUR","LEDGES, PIPES AND BARS WITH GUIDES AND CAMERA MOTION"},
    {MBodyVisibility,"BODY VISIBILITY","SHOW HANDS ONLY, HANDS AND FOREARMS, OR FAITH'S FULL BODY"},
    {MPageFeel,"PARKOUR FEEL","JUMP GESTURE, SWING EFFORT, SLIDE AND HAPTICS"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
// Gun handling (gun_tracking.inl), page 15. Hands is full, so GUNS moved here behind a link.
static const MenuItem kMenuGuns[] = {
    {MGuns,"GUNS","TRACKED AIM, PICKUP AND THROW. EVERY GUN IS TRACKED"},
    {MGunDefaultHand,"DEFAULT HAND","HAND THAT TAKES GUNS FROM Y PICKUP AND DISARMS. DEFAULT RIGHT"},
    {MGunAll,"ALL GUNS","OFF TRACKS ONLY THE COLT AND GLOCK PISTOLS. DEFAULT ON"},
    {MGunWeight,"GUN WEIGHT","HOW FAR HEAVY GUNS LAG BEHIND YOUR HAND. 0 = NONE. DEFAULT 100"},
    {MGunRecoil,"GUN RECOIL","SIZE OF THE VISIBLE KICK ON EACH SHOT. DEFAULT 100"},
    {MGunRumble,"GUN RUMBLE","SHOT VIBRATION, ALSO SCALED BY VIBRATION. DEFAULT 100"},
    {MGunCycle,"PUMP/BOLT BY HAND","WORK THE SHOTGUN PUMP AND SNIPER BOLT AFTER EACH SHOT. OFF: AUTOMATIC"},
    {MGunDrops,"ENEMIES DROP GUNS","EVERY ARMED ENEMY DROPS A GRABBABLE GUN ON DEATH. OFF: THE GAME DECIDES"},
    {MBack,"BACK","RETURN TO HANDS AND MOVEMENT"}
};
static const MenuItem kMenuFeel[] = {
    {MJumpMode,"JUMP GESTURE","THRUST: BOTH ARMS UP FAST. OVERHEAD: RAISE BOTH HANDS. BUTTON: STICK ONLY"},
    {MSwingEffort,"SWING EFFORT","ARM SPEED NEEDED TO RUN. LOWER FOR SEATED PLAY. DEFAULT 100"},
    {MStickWalkOnly,"STICK WALK ONLY","LEFT STICK WALKS; PUMP ARMS TO SPRINT. OFF ALLOWS STICK SPRINT"},
    {MSlideGate,"QUICK SQUAT TO SLIDE","CROUCH ONLY ON A FAST HEAD DROP, NOT A SLOW LOOK DOWN"},
    {MJogStride,"JOG IN PLACE","JOGGING IN PLACE DRIVES SPRINT WITH RELAXED ARMS. DEFAULT ON"},
    {MHaptics,"VIBRATION","GRAB, WALL RUN, LANDING AND ZIPLINE PULSES. DEFAULT 100"},
    {MHapticStroke,"STROKE TICKS","A LIGHT TICK ON EACH ARM SWING. DEFAULT OFF"},
    {MPageAssists,"PARKOUR ASSISTS (EXP)","EXPERIMENTAL: JUMP POWER, WALL-JUMP, MANTLE AND CLIMB SMOOTHING"},
    {MBack,"BACK","RETURN TO HANDS AND MOVEMENT"}
};
static const MenuItem kMenuAssists[] = {
    {MJumpPower,"JUMP POWER (EXP)","EXPERIMENTAL: SCALE JUMP HEIGHT BY UPWARD THRUST SPEED. DEFAULT OFF"},
    {MWallJumpAssist,"WALL-JUMP ASSIST (EXP)","EXPERIMENTAL: STEER IDLE-STICK WALL JUMPS TOWARD VIEW. DEFAULT OFF"},
    {MOneHandMantle,"ONE-HAND MANTLE (EXP)","EXPERIMENTAL: PULL UP WITH ONE ANCHORED HAND AT 1.5X DROP. DEFAULT OFF"},
    {MClimbSmooth,"CLIMB SMOOTHING (EXP)","EXPERIMENTAL: SMOOTH PIPE DIRECT-DRIVE CLIMBING MOTION. DEFAULT OFF"},
    {MPagePhysical,"PHYSICAL INTERACTIONS","SPRINT THROUGH DOORS, LEAN ON BEAMS, SQUAT TO ROLL, PRESS AND TURN BY HAND"},
    {MBack,"BACK","RETURN TO PARKOUR FEEL"}
};
static const MenuItem kMenuPhysical[] = {
    {MDoorBarge,"DOOR BARGE","SPRINT INTO A DOOR, OR SHOVE IT WITH AN OPEN HAND, TO BARGE IT OPEN"},
    {MBalanceInput,"BEAM BALANCE INPUT","HEAD TILT, ARMS OUT LIKE A POLE, LEANING, OR ALL THREE"},
    {MBalanceGain,"BEAM BALANCE GAIN","HOW STRONGLY YOUR BALANCE MOTION STEERS. NEEDS MOTION BEAM BALANCE"},
    {MHapticBalance,"BEAM BALANCE BUZZ","BUZZ THE HAND ON THE SIDE YOU ARE TIPPING TOWARDS"},
    {MLandingRoll,"LANDING ROLL","SQUAT WHILE FALLING TO ROLL OUT OF A BIG DROP"},
    {MReachToUse,"BUTTONS AND VALVES BY HAND","PUSH BUTTONS WITH YOUR FINGER, GRIP AND TURN VALVE WHEELS"},
    {MFreeGrip,"FREE GRIP","GRAB ANY EDGE, PIPE OR BAR AND CLIMB IT WITH YOUR HANDS; OPEN THEM TO LET GO"},
    {MBack,"BACK","RETURN TO PARKOUR ASSISTS"}
};
static const MenuItem kMenuComfort[] = {
    {MCrouch,"PHYSICAL CROUCHING","REQUIRES ARM SWING. RECENTER WHILE STANDING"},
    {MBalance,"MOTION BEAM BALANCE","TILT YOUR HEAD, HOLD YOUR ARMS OUT OR LEAN TO BALANCE ON BEAMS"},
    {MPitch,"LOCK ANIMATION PITCH","REMOVE ANIMATED UP/DOWN CAMERA ROTATION"},
    {MRoll,"LOCK ANIMATION ROLL","REMOVE ANIMATED CAMERA TILT"},
    {MYaw,"LOCK ANIMATION YAW","ADVANCED: CAN SEPARATE VIEW FROM BODY DIRECTION"},
    {MViewAnchor,"BODY-ANCHORED VIEW","VIEW FOLLOWS FAITH'S BODY, NOT THE ANIMATED CAMERA. DEFAULT ON"},
    {MReticle,"RETICLE","SHOW THE NATIVE AIMING RETICLE. DEFAULT OFF"},
    {MPageVignette,"COMFORT EXTRAS","VIGNETTE, SEATED MODE AND ONE-TIME GESTURE HINTS"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
static const MenuItem kMenuVignette[] = {
    {MSpeedVignette,"SPEED VIGNETTE","DARKEN EDGES AT HIGH GROUND SPEED. DEFAULT OFF"},
    {MFallVignette,"FALL VIGNETTE","DARKEN EDGES WHILE FALLING FAST. DEFAULT OFF"},
    {MSeatedMode,"SEATED MODE","SUPPRESS PHYSICAL CROUCH WHILE SEATED. TRIGGER STILL CROUCHES"},
    {MGestureHints,"GESTURE HINTS","ONE-TIME CONTEXTUAL HINTS THAT RETIRE ON FIRST SUCCESS"},
    {MResetHints,"RESET GESTURE HINTS","SHOW ALL ONE-TIME GESTURE HINTS AGAIN"},
    {MBack,"BACK","RETURN TO COMFORT"}
};
static const MenuItem kMenuGraphics[] = {
    {MFpsCap,"FRAME CAP","UNLIMITED REMOVES ENGINE CAP; XR STILL PACES FRAMES"},
    {MResolution,"RESOLUTION","RESTART REQUIRED. AUTO USES YOUR HEADSET"},
    {MLens,"LENS FLARES","RESTART REQUIRED"},
    {MFps,"FPS DISPLAY","SMALL HEADSET READOUT WITHOUT THE DEBUG OVERLAY"},
    {MUiScale,"GAME UI SIZE","TRAINING POP-UPS AND NATIVE MENUS. DEFAULT 65 PERCENT"},
    {MUiHeight,"GAME UI HEIGHT","MOVE NATIVE GAME UI UP OR DOWN. DEFAULT CENTERED"},
    {MFlatDraw,"FLAT DRAW DISTANCE","KEEPS THE SKY AND DISTANT SCENERY. OFF MAY GAIN FPS. DEFAULT ON"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
static const MenuItem kMenuCalibration[] = {
    {MRecenter,"RECENTER VIEW","RECENTERS HORIZONTAL VIEW; KEEPS SAVED STANDING HEIGHT"},
    {MPageHeight,"HEIGHT AND POSTURE","STANDING CALIBRATION, SEATED OFFSET AND FLOOR ALIGNMENT"},
    {MGunPage,"GUN ALIGNMENT","INDEPENDENT LEFT AND RIGHT GUN OFFSETS"},
    {MSize,"MENU WIDTH","METRES; DEFAULT 1.10"},
    {MDistance,"MENU DISTANCE","METRES; DEFAULT 1.50"},
    {MPageFlat,"FLAT SCREEN","MENUS, LOADING AND VIDEOS: PLACEMENT, SIZE AND CONTROLS"},
    {MDefaults,"RESTORE SHIPPED DEFAULTS","REQUIRES CONFIRMATION. RESETS YOUR MEVR SETTINGS"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
static const MenuItem kMenuHeight[] = {
    {MHeightPlayMode,"PLAY MODE","STANDING USES FLOOR HEIGHT; SEATED KEEPS STANDING EYE LEVEL"},
    {MCalibrateHeight,"CALIBRATE STANDING HEIGHT","STAND STRAIGHT, LOOK LEVEL, HOLD BOTH GRIPS OR A FOR 1.0 S"},
    {MHeightFloorAlign,"FLOOR HEIGHT ALIGNMENT","MATCHES REAL FLOOR HEIGHT IN STANDING MODE (BOUNDED FOR VENTS)"},
    {MHeightFineTune,"HEIGHT FINE TUNE","1 CM STEPS; SAVED SEPARATELY FOR STANDING AND SEATED MODES"},
    {MHeightCrouchRatio,"CROUCH DROP","FRACTION OF STANDING HEIGHT TO CROUCH OR SLIDE. DEFAULT 15 PERCENT"},
    {MResetHeight,"RESET HEIGHT CALIBRATION","RESTORE DEFAULT HEIGHT AND OFFSETS ONLY"},
    {MBack,"BACK","RETURN TO CALIBRATION"}
};
static const MenuItem kMenuTrouble[] = {
    {MDebug,"DEBUG OVERLAY","DEVELOPMENT TEXT AND KEYBOARD HOTKEYS"},
    {MLogging,"DETAILED LOGGING","HAND, ARM SWING AND PARKOUR LOGGING"},
    {MFast,"FAST CAPTURE","GPU FRAME COPY. REQUIRES D3D9EX AT STARTUP"},
    {MEx,"D3D9EX","RESTART REQUIRED. OFF ALSO DISABLES FAST CAPTURE"},
    {MBack,"BACK","RETURN TO THE MAIN SETTINGS PAGE"}
};
static const MenuItem kMenuGun[] = {
    {MGunHand,"CALIBRATE HAND","CHOOSE LEFT OR RIGHT"},
    {MGunDown,"WRIST DOWN","DEGREES; ADJUST IN FIVE DEGREE STEPS"},
    {MGunRight,"WRIST RIGHT","DEGREES; ADJUST IN FIVE DEGREE STEPS"},
    {MGunF,"FORWARD OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MGunR,"RIGHT OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MGunU,"UP OFFSET","MILLIMETRES; ADJUST IN FIVE MM STEPS"},
    {MResetGun,"RESET GUN ALIGNMENT","RESTORE DEFAULT LEFT AND RIGHT PISTOL OFFSETS ONLY"},
    {MBack,"BACK","RETURN TO CALIBRATION"}
};
static const MenuItem kMenuFlat[] = {
    {MFlatMode,"SCREEN","WORLD STAYS IN PLACE. HEAD FOLLOWS YOUR VIEW"},
    {MFlatDistance,"DISTANCE","METRES FROM YOUR EYES; DEFAULT 2.00"},
    {MFlatWidth,"WIDTH","METRES; DEFAULT 2.00. HEIGHT FOLLOWS THE PICTURE"},
    {MFlatHeight,"HEIGHT","METRES ABOVE OR BELOW EYE LEVEL; DEFAULT -0.10"},
    {MFlatControls,"MENU CONTROLS","EITHER STICK MOVES, A OR TRIGGER SELECTS, GRIPS PAGE"},
    {MFlatCutscene,"CUTSCENES","FLAT: ON THIS SCREEN, B SKIPS. STEREO: AS BEFORE"},
    {MBack,"BACK","RETURN TO CALIBRATION. RECENTER ALSO MOVES THE SCREEN"}
};
static const MenuItem kMenuReset[] = {
    {MBack,"CANCEL","KEEP YOUR CURRENT SETTINGS"},
    {MConfirmReset,"RESTORE DEFAULTS","REPLACE MEVR.INI WITH THE SHIPPED SETTINGS"}
};
static const MenuItem* MenuItems(int* count) {
#define MENU_PAGE(n, a) case n: *count = (int)(sizeof(a)/sizeof(a[0])); return a
    switch(g_menuPage) {
        MENU_PAGE(1,kMenuHands); MENU_PAGE(2,kMenuComfort); MENU_PAGE(3,kMenuGraphics);
        MENU_PAGE(4,kMenuCalibration); MENU_PAGE(5,kMenuTrouble); MENU_PAGE(6,kMenuGun);
        MENU_PAGE(7,kMenuReset); MENU_PAGE(8,kMenuControls); MENU_PAGE(9,kMenuFeel);
        MENU_PAGE(10,kMenuAssists); MENU_PAGE(11,kMenuVignette); MENU_PAGE(12,kMenuHeight);
        MENU_PAGE(13,kMenuFlat); MENU_PAGE(14,kMenuPhysical); MENU_PAGE(15,kMenuGuns);
        default: *count=7; return kMenuRoot;
    }
#undef MENU_PAGE
}
// Gun alignment/reset/height sit under Calibration; Feel and Guns under Hands; Assists under Feel; Vignette under Comfort.
static int MenuParentPage() {
    if(g_menuPage==6||g_menuPage==7||g_menuPage==12||g_menuPage==13)return 4;
    if(g_menuPage==9||g_menuPage==15)return 1;
    if(g_menuPage==10)return 9;
    if(g_menuPage==14)return 10;
    if(g_menuPage==11)return 2;
    return 0;
}
static void MenuMessage(const char* message) { strcpy_s(g_menuStatus,message); }
static bool MenuBlockedItem(MenuId id) {
    if(id==MArm || id==MGuns || id==MMelee || id==MParkour || id==MBodyVisibility) return !g_motionHands||g_standardControllerActive;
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
    g_menuEx=g_wantEx;g_menuLens=g_lensFlares;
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
    edits.push_back({"Resolution",g_menuResolution});boolean("LensFlares",g_menuLens);boolean("D3D9Ex",g_menuEx);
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
    uint32_t hud=0,bits=0;
    if(!g_playerCtl||g_menuHudOffset<0||
       !SafeU32(g_playerCtl+g_menuHudOffset,&hud)||!LooksLikeRigObject(hud,"TdSPHUD"))return;
    if(g_menuReticleOffset<0 || !g_menuReticleMask) {
        static int s_reticleRetries=0;
        static long s_reticleRetryFrame=-1000;
        if(s_reticleRetries<5 && g_frames-s_reticleRetryFrame>=120) {
            s_reticleRetryFrame=g_frames;
            ++s_reticleRetries;
            VrMenuResolveEngine();
        }
    }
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
    g_stickJump.asserted=g_stickTurn.asserted=false;
    g_stickJump.armed=g_stickTurn.armed=false;
    g_combatGripDetector.reset();
    InterlockedExchange(&g_combatGripAcquiredWeapon,0); // require a fresh squeeze before release-to-drop
    InterlockedExchange(&g_combatHeldMask,0);
    AcquireSRWLockExclusive(&g_combatRequestLock);g_combatRequestCount=0;ReleaseSRWLockExclusive(&g_combatRequestLock);
}
static void MenuFinishClose() {
    g_menuOpen=false;g_menuClosing=false;g_menuOwnsPause=false;g_menuPausePending=false;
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
            g_floorOracle.invalidate();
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
    g_menuYUntil=0;MenuResetGestures();
    const int paused=MenuPaused();
    g_menuOwnsPause=false;g_menuPausePending=paused==0;
    if(g_menuPausePending) {
        g_menuPulseUntil=now+120;g_menuPauseDeadline=now+2500;MenuMessage("PAUSING GAME");
    } else MenuMessage(paused==1?"GAME WAS ALREADY PAUSED":"PAUSE UNAVAILABLE - GAME MAY STILL BE RUNNING");
    Log("[menu] opened; previous pause state %d",paused);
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
    g_fpsCap=0;g_menuResolution="auto";g_menuLens=false;g_menuEx=true;g_fastCapture=true;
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
    if(id>=MPageHands && id<=MPageTrouble){g_menuPage=1+(id-MPageHands);g_menuRow=0;return;}
    if(id==MPageFeel){g_menuPage=9;g_menuRow=0;return;}
    if(id==MPageAssists){g_menuPage=10;g_menuRow=0;return;}
    if(id==MPageVignette){g_menuPage=11;g_menuRow=0;return;}
    if(id==MPageHeight){g_floorOracle.invalidate();g_menuPage=12;g_menuRow=0;return;}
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
        g_floorOracle.invalidate();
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
        g_floorOracle.invalidate();
        g_crouchDebounce.reset();
        SaveMenuSettings();
        MenuMessage("HEIGHT CALIBRATION RESET");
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
            static const float presets[]={0.f,.12f,.15f,.18f,.20f};
            int index=2;float best=1e9f;
            for(int i=0;i<5;++i){const float d=fabsf(g_heightCfg.crouchDropFraction-presets[i]);if(d<best){best=d;index=i;}}
            g_heightCfg.crouchDropFraction=presets[(index+delta+5)%5];break;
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
        case MEx:g_menuEx=choose(g_menuEx);g_menuRestart=true;break;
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
static void MenuRasterize(int count,const MenuItem* items,const char values[][64],const char* fpsText,const char* hintBanner=nullptr,uint32_t hintRgb=0) {
        const bool bgra=g_scFormat==DXGI_FORMAT_B8G8R8A8_UNORM || g_scFormat==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        const uint32_t green=bgra?0xFF00FF60:0xFF60FF00,black=0xFF000000,dim=bgra?0xFF007030:0xFF307000;
        uint32_t bannerCol=green;
        if(hintRgb!=0) {
            const uint32_t r=(hintRgb>>16)&0xFF, g=(hintRgb>>8)&0xFF, b=hintRgb&0xFF;
            bannerCol=bgra?(0xFF000000u|(r<<16)|(g<<8)|b):(0xFF000000u|(b<<16)|(g<<8)|r);
        }
        std::fill(g_menuPixels.begin(),g_menuPixels.end(),black);
        if(g_menuOpen) {
            static const char* titles[]={"MIRROR'S EDGE VR","HANDS AND MOVEMENT","COMFORT","GRAPHICS AND PERFORMANCE",
                "CALIBRATION AND MENU","TROUBLESHOOTING","GUN ALIGNMENT","RESTORE DEFAULTS?","CONTROLLERS AND TURNING",
                "PARKOUR FEEL","PARKOUR ASSISTS (EXP)","COMFORT EXTRAS","HEIGHT AND POSTURE","FLAT SCREEN",
                "PHYSICAL INTERACTIONS","GUNS"};
            MenuText(40,40,titles[g_menuPage],5,green);MenuRect(40,98,1120,3,green);
            if(g_menuPage==12) {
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
                MenuText(40,108,live,2,green);
            }
            const int step=count>7?72:82;
            const int boxOff=count>7?14:16;
            const int boxH=count>7?60:68;
            for(int i=0;i<count;++i) {
                const int y=140+i*step;const bool selected=i==g_menuRow;
                if(selected)MenuRect(28,y-boxOff,1144,boxH,green);
                const uint32_t ink=selected?black:MenuBlockedItem(items[i].id)?dim:green;
                const char* rowLabel=(items[i].id==MHeightFineTune && g_seatedMode)?"SEATED HEIGHT OFFSET":items[i].label;
                MenuText(48,y,rowLabel,4,ink);
                MenuText(1144-(int)strlen(values[i])*24,y,values[i],4,ink);
            }
            MenuRect(40,747,1120,2,green);
            // Wrap help at a word boundary; three-pixel glyphs fit 62 characters.
            const MenuId selectedId=items[g_menuRow].id;
            std::string help=items[g_menuRow].help;
            if(MenuBlockedItem(selectedId)) {
                if(selectedId==MTurnSpeed)help="SELECT SMOOTH TURNING TO ADJUST ITS SPEED.";
                else if(selectedId==MSnapAngle)help="SELECT SNAP TURNING TO ADJUST ITS ANGLE.";
                else if(selectedId==MHeightFloorAlign)help=g_seatedMode?"DISABLED IN SEATED MODE. USE SEATED HEIGHT OFFSET.":"UNAVAILABLE WITHOUT OPENXR STAGE FLOOR SPACE.";
                else if(selectedId==MHeightCrouchRatio)help="PHYSICAL CROUCH IS SUPPRESSED IN SEATED MODE. CHOICE IS REMEMBERED.";
                else if(g_standardControllerActive&&selectedId!=MFast)help="MOTION FEATURES RESUME WHEN YOU SWITCH BACK TO QUEST.";
                else help="INACTIVE: ENABLE THE PARENT FEATURE FIRST. YOUR CHOICE IS REMEMBERED.";
            }
            size_t split=help.size()>61?help.rfind(' ',61):std::string::npos;
            if(split!=std::string::npos){MenuText(40,774,help.substr(0,split).c_str(),3,green);MenuText(40,805,help.substr(split+1).c_str(),3,green);}
            else MenuText(40,774,help.c_str(),3,green);
            if(g_heightCapture.isActive()) {
                MenuRect(40,838,1120,16,dim);
                const int fillW=(int)(1120.f*mevr::height::clampf(g_captureHoldProgress,0.f,1.f));
                if(fillW>0)MenuRect(40,838,fillW,16,green);
            }
            MenuText(40,861,g_menuStatus,2,green);
            MenuText(40,909,"STICK: SELECT / ADJUST   A / TRIGGER: CONFIRM",3,green);
            MenuText(40,949,"B: BACK   HOLD Y: CLOSE",3,green);MenuText(960,949,fpsText,3,green);
        } else {
            if(fpsText && fpsText[0])MenuText(20,20,fpsText,5,green);
            if(hintBanner && hintBanner[0]) {
                MenuRect(2,102,1196,2,bannerCol);MenuRect(2,186,1196,2,bannerCol);
                MenuRect(2,102,2,86,bannerCol);MenuRect(1196,102,2,86,bannerCol);
                const int textW=(int)strlen(hintBanner)*18;
                const int x=(std::max)(16,(kMenuW-textW)/2);
                MenuText(x,134,hintBanner,3,bannerCol);
            }
        }
}
static int VrMenuLayers(XrCompositionLayerQuad* outLayers,int maxLayers) {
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
    if(!g_menuOpen && !g_menuFps && !showHint)return 0;
    if(maxLayers<=0 || !MenuEnsureSwapchain())return 0;
    int count=0;const auto* items=MenuItems(&count);
    std::string signature=g_menuStatus;signature+=std::to_string(g_menuPage)+":"+std::to_string(g_menuRow);
    signature+=g_menuOpen?"OPEN":"HUD";
    char fpsText[48];sprintf_s(fpsText,"%.0f FPS",(double)fps);
    if(g_menuOpen || g_menuFps)signature+=fpsText;
    if(g_menuOpen && g_menuPage==12) {
        char liveSig[64];
        sprintf_s(liveSig,"|HT:%d:%d:%.2f:%d",(int)g_heightSample.stageAvailable,
            (int)g_heightSample.stageHeadValid,(double)g_heightSample.stageHeadY,
            (int)(g_captureHoldProgress*100.f));
        signature+=liveSig;
    }
    if(showHint){signature+="|H:";signature+=hintBanner;signature+="|C:";signature+=std::to_string(hintRgb);}
    char values[9][64]{};for(int i=0;i<count;++i){MenuValue(items[i].id,values[i],sizeof(values[i]));signature+=values[i];}
    if(signature!=g_menuLastImage) {
        MenuRasterize(count,items,values,(g_menuOpen||g_menuFps)?fpsText:"",showHint?hintBanner:nullptr,hintRgb);
        g_ctx11->UpdateSubresource(g_menuUpload,0,nullptr,g_menuPixels.data(),kMenuW*4,0);
        g_menuLastImage=signature;
    }
    uint32_t index=0;XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if(XR_FAILED(xrAcquireSwapchainImage(g_menuSwap,&ai,&index)))return 0;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wi.timeout=XR_INFINITE_DURATION;
    const bool ready=XR_SUCCEEDED(xrWaitSwapchainImage(g_menuSwap,&wi));
    if(ready && index<g_menuImages.size())g_ctx11->CopyResource(g_menuImages[index],g_menuUpload);
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    const bool released=XR_SUCCEEDED(xrReleaseSwapchainImage(g_menuSwap,&ri));
    if(!ready || !released)return 0;
    int emitted=0;
    if(g_menuOpen) {
        auto& layer=outLayers[emitted++];
        layer={XR_TYPE_COMPOSITION_LAYER_QUAD};layer.space=g_viewSpace;layer.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
        layer.pose.orientation.w=1;layer.subImage.swapchain=g_menuSwap;
        layer.pose.position={0,-.10f,-g_menuDistance};layer.size={g_menuSize,g_menuSize*kMenuH/kMenuW};
        layer.subImage.imageRect={{0,0},{kMenuW,kMenuH}};
        return emitted;
    }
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
