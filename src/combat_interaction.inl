// Game calls and UObject writes below run only from Update1pArms / ProcessInternal.
// The input thread publishes small requests; it never calls ProcessEvent.
static bool g_combatInteractionReady = false;
static volatile LONG g_combatHand = 1, g_combatGripAcquiredWeapon = 0, g_combatHeldMask = 0;
static volatile LONG g_dualTriggerHeld = 0;
// Bit per hand with a gun it can take within reach (combat_spatial.inl, game thread). The input
// thread turns an armed off hand's squeeze into a second-pistol pickup only on that bit.
static volatile LONG g_combatHandNearPickup = 0;
static bool g_combatGripBlocksPunch = false; // input-thread only
static uintptr_t g_combatMeleeMove = 0;
static uintptr_t g_vrZiplineMove=0;
static uintptr_t g_vrIntoZiplineMove=0;
static bool g_vrZiplineViewOverride=false,g_vrZiplineSavedConstraint=false;
static uintptr_t g_combatLeftBoneWeapon = 0;
static long g_combatLeftBoneFrame = -100;

struct CombatField { const char* owner; const char* name; const char* kind; int offset=-1; uint32_t mask=0; };
enum CombatFieldId { CInvManager, CAgainstWall, CMoveGroup, CAllowPickup, CCinematic,
    CWorld, CPauser, CActorVelocity, CHidden, CTarget, CMinRange, CMaxRange, CMaxAngle,
    CLeft, CComboCounter, CComboQueued, CPickupClass, CPickupInventory, CBasicFieldCount,
    CDeleted=CBasicFieldCount, CFade, CCanPickupInventory, CPickupInstigator, CPickMesh, CPickBounds, CFieldCount,
    CZipAssist=CFieldCount, CZipConstrain, CMyHUD, CDisableCrosshair,
    CGodMode, CReactionTime, CDisarmState,
    CMyWeapon, CRepWeaponClass, CWeaponInvManager, CSocketBone, CSocketLoc, CSocketRot,
    CLocalToWorld, CFireInterval, CLifeSpan, CAutoDrop, CClickSound, CAllFieldCount };
static CombatField g_combatFields[CAllFieldCount] = {
    {"Pawn","InvManager","ObjectProperty"}, {"TdPawn","AgainstWallState","ByteProperty"},
    {"TdMove","MovementGroup","ByteProperty"}, {"TdMove","bAllowPickup","BoolProperty"},
    {"PlayerController","bCinematicMode","BoolProperty"}, {"Actor","WorldInfo","ObjectProperty"},
    {"WorldInfo","Pauser","ObjectProperty"}, {"Actor","Velocity","StructProperty"},
    {"Actor","bHidden","BoolProperty"}, {"TdPlayerController","TargetPawn","ObjectProperty"},
    {"TdPlayerController","CloseCombatMinRange","FloatProperty"},
    {"TdPlayerController","CloseCombatMaxRange","FloatProperty"},
    {"TdPlayerController","CloseCombatMaxAngle","FloatProperty"},
    {"TdMove_Melee","bLeft","BoolProperty"}, {"TdMove_Melee","ComboCounter","IntProperty"},
    {"TdMove_Melee","ComboQueuedActions","IntProperty"},
    {"DroppedPickup","InventoryClass","ClassProperty"}, {"DroppedPickup","Inventory","ObjectProperty"},
    {"Actor","bDeleteMe","BoolProperty"}, {"DroppedPickup","bFadeOut","BoolProperty"},
    {"Pawn","bCanPickupInventory","BoolProperty"}, {"Actor","Instigator","ObjectProperty"},
    {"TdPickup","PickMesh","ComponentProperty"}, {"PrimitiveComponent","Bounds","StructProperty"},
    // Optional camera fields: failures must not disable weapon interactions.
    {"TdMove_ZipLine","bZipLineLookAssist","BoolProperty"}, {"TdMove","bConstrainLook","BoolProperty"},
    {"PlayerController","myHUD","ObjectProperty"}, {"TdSPHUD","bDisableDrawCrossHair","BoolProperty"},
    // Optional disarm fields (disarm_choreo.inl): missing ones keep Y on the game's own disarm.
    {"TdBotPawn","bAIGodMode","BoolProperty"}, {"TdPlayerController","bReactionTime","BoolProperty"},
    {"TdMOVE_Disarm","DisarmState","ByteProperty"},
    // Optional second-pistol fields (dual_wield.inl): missing ones leave dual wielding off.
    {"TdPawn","MyWeapon","ObjectProperty"}, {"TdPawn","ReplicatedWeaponClass","ClassProperty"},
    {"Inventory","InvManager","ObjectProperty"}, {"SkeletalMeshSocket","BoneName","NameProperty"},
    {"SkeletalMeshSocket","RelativeLocation","StructProperty"},
    {"SkeletalMeshSocket","RelativeRotation","StructProperty"},
    {"PrimitiveComponent","LocalToWorld","StructProperty"}, {"Weapon","FireInterval","ArrayProperty"},
    {"Actor","LifeSpan","FloatProperty"},
    {"TdWeapon","bAutoDrop","BoolProperty"}, {"TdWeapon","WeaponClickSnd","ObjectProperty"}
};
struct CombatFunction { const char* owner; const char* name; uintptr_t fn=0; };
enum CombatFunctionId { CIgnore, CFindPickup, CPickup, CCanDrop, CCanThrow, CJoint,
    CDropFrom, CRemove, CLOIOff, CAttack, CTrigger, CStopMelee, CGetTarget, CCanDisarm,
    CHandleAction, CBasicFunctionCount, CAmmo=CBasicFunctionCount, CState, CFastTrace, CBlueBox,
    CFreeSlot, CSetPickupAmmo, CMeshPosition, CRootBody, CBodyTransform, CFunctionCount,
    CZipView=CFunctionCount, CAbortLook, CWeaponStartFire,
    CSetCurrentWeapon, CAttachToHand, CRemoveInvuln,
    CSpawn, CPickedUpBy, CAttachToPlayer, CAttachComponent, CDetachComponent, CGetSocket,
    CFireAmmo, CStopMuzzle, CPlaySound, CIntoZipCanDo, CAllFunctionCount };
static CombatFunction g_combatFunctions[CAllFunctionCount] = {
    {"TdPlayerController","IsButtonInputIgnored"}, {"TdInventoryManager","FindNearbyPickup"},
    {"TdInventoryManager","TryToPickUpWeapon"}, {"TdPawn","CanDropWeapon"},
    {"Weapon","CanThrow"}, {"TdPawn","GetWeaponJointPosition"},
    {"TdWeapon","DropFromEx"}, {"TdPawn","RemoveWeaponAfterDrop"},
    {"TdPawn","WeaponLOINotifyOFF"}, {"TdPlayerController","AttackPress"},
    {"TdMove_Melee","TriggerMove"}, {"TdMove_Melee","StopMove"},
    {"TdPlayerController","GetHumanTarget"}, {"TdMOVE_Disarm","CanDoMove"},
    {"TdPawn","HandleMoveAction"}, {"TdPickup","GetAmmoCount"}, {"Object","GetStateName"},
    {"Actor","FastTrace"}, {"Actor","DrawDebugBoxTime"}, {"TdInventoryManager","FindFreeSlotForWeaponClass"},
    {"TdPickup","SetAmmoCount"}, {"PrimitiveComponent","GetPosition"},
    {"PrimitiveComponent","GetRootBodyInstance"}, {"RB_BodyInstance","GetUnrealWorldTM"},
    {"TdMove_ZipLine","UpdateViewRotation"}, {"TdMove","AbortLookAtTarget"},
    {"TdWeapon","StartFire"},
    {"TdInventoryManager","SetCurrentWeapon"}, {"TdPawn","AttachWeaponToHand"},
    {"TdBotPawn","RemoveAllInvulnerableTo"},
    {"Actor","Spawn"}, {"DroppedPickup","PickedUpBy"}, {"TdWeapon","AttachWeaponComponentsToPlayer"},
    {"SkeletalMeshComponent","AttachComponent"}, {"SkeletalMeshComponent","DetachComponent"},
    {"SkeletalMeshComponent","GetSocketByName"}, {"TdWeapon","FireAmmunition"},
    {"TdWeapon","StopMuzzleFlash"}, {"Actor","PlaySound"},
    {"TdMove_IntoZipLine","CanDoMove"}
};
static bool g_combatSpatialReady=false;
static bool CombatSpatialValidate();

static void CombatInteractionMetadata()
{
    uint32_t data=0,count=0;
    if (g_offOuter<0 || g_offPropOff<0 || g_offBoolMask<0 ||
        !SafeU32(g_gobjAddr,&data) || !SafeU32(g_gobjAddr+4,&count)) return;
    // One background table walk for all new functions and fields, not one per name.
    // 2026-12-04: only the objects the name index lists under a wanted name are read; the whole
    // table is walked as before if the index is unavailable or anything is still missing after it.
    std::vector<uint32_t> objects,found;
    bool indexed=true;
    for(const auto& f:g_combatFields) if(indexed) {
        if(ObjIndexFind(f.name,found,false)<0) indexed=false; else objects.insert(objects.end(),found.begin(),found.end()); }
    for(const auto& f:g_combatFunctions) if(indexed) {
        if(ObjIndexFind(f.name,found,false)<0) indexed=false; else objects.insert(objects.end(),found.begin(),found.end()); }
    for(int walk=indexed?0:1;walk<2;++walk) {
    if(walk) {
        bool missing=false;
        for(const auto& f:g_combatFunctions) missing=missing||!f.fn;
        for(const auto& f:g_combatFields) missing=missing||f.offset<0;
        if(indexed&&!missing) break;
        if(indexed) Log("[combat-grab] interaction metadata: the name index missed some - walking the object table");
        objects.assign(count,0);
        for(uint32_t i=0;i<count;++i) SafeU32(data+i*4,&objects[i]);
    }
    for(uint32_t obj:objects) {
        uint32_t outer=0,cls=0,ownerClass=0; char name[96]{},owner[96]{},kind[64]{};
        if(obj<0x10000 || !ReadObjName(obj,name,sizeof(name))) continue;
        bool wanted=false;
        for(const auto& f:g_combatFields) if(!strcmp(f.name,name)) wanted=true;
        for(const auto& f:g_combatFunctions) if(!strcmp(f.name,name)) wanted=true;
        if(!wanted || !SafeU32(obj+g_offOuter,&outer) || !ReadObjName(outer,owner,sizeof(owner)) ||
            !SafeU32(outer+kUObjectClassOff,&ownerClass) || !ObjNameIs(ownerClass,"Class") ||
            !SafeU32(obj+kUObjectClassOff,&cls) || !ReadObjName(cls,kind,sizeof(kind))) continue;
        for(auto& f:g_combatFunctions)
            if(!strcmp(f.name,name) && !strcmp(f.owner,owner) && !strcmp(kind,"Function")) f.fn=obj;
        for(auto& f:g_combatFields) {
            if(strcmp(f.name,name) || strcmp(f.owner,owner) || strcmp(f.kind,kind)) continue;
            uint32_t offset=0,mask=0;
            if(!SafeU32(obj+g_offPropOff,&offset) || offset>=0x8000) continue;
            if(!strcmp(kind,"BoolProperty") &&
                (!SafeU32(obj+g_offBoolMask,&mask) || !mask || (mask&(mask-1)))) continue;
            f.offset=(int)offset; f.mask=mask;
        }
    }
    }
}

static bool CombatInteractionValidate()
{
    bool ok=true;
    for(int i=0;i<CBasicFunctionCount;++i) { const auto& f=g_combatFunctions[i]; if(!f.fn) { Log("[combat-grab] missing %s::%s",f.owner,f.name); ok=false; } }
    for(int i=0;i<CBasicFieldCount;++i) { const auto& f=g_combatFields[i]; if(f.offset<0) { Log("[combat-grab] missing %s::%s",f.owner,f.name); ok=false; } }
    struct Param { int fn; const char *name,*kind; uint32_t offset; };
    const Param params[]={
        {CIgnore,"ReturnValue","BoolProperty",0}, {CFindPickup,"ReturnValue","ObjectProperty",0},
        {CCanDrop,"ReturnValue","BoolProperty",0}, {CCanThrow,"ReturnValue","BoolProperty",0},
        {CJoint,"JointLoc","StructProperty",0}, {CJoint,"JointRot","StructProperty",12},
        {CDropFrom,"StartLocation","StructProperty",0}, {CDropFrom,"StartVelocity","StructProperty",12},
        {CDropFrom,"StartRotation","StructProperty",24}, {CDropFrom,"StartAngularVelocity","StructProperty",36},
        {CGetTarget,"MaxDistance","FloatProperty",0}, {CGetTarget,"MaxAngle","FloatProperty",4},
        {CGetTarget,"ReturnValue","ObjectProperty",8}, {CCanDisarm,"ReturnValue","BoolProperty",0},
        {CHandleAction,"Action","ByteProperty",0}
    };
    for(const auto& p:params) ok=CombatParameter(g_combatFunctions[p.fn].fn,p.name,p.kind,p.offset) && ok;
    uint32_t exec=0;
    ok=SafeU32(g_combatFunctions[CTrigger].fn+g_funcOffsetCached,&exec) &&
        exec==g_scriptTargetCached && ok;
    Log("[combat-grab] grip pickup/drop, left-hand pistol and hand-matched fourth-punch combo: %s",
        ok ? "ready" : "DISABLED: metadata/ABI validation failed");
    g_combatSpatialReady=ok && CombatSpatialValidate();
    return ok;
}

static bool CombatReadField(uintptr_t object,int id,void* out,size_t size)
{
    return object && g_combatFields[id].offset>=0 && SafeRead(object+g_combatFields[id].offset,out,size);
}
static bool CombatBoolField(uintptr_t object,int id,bool* out)
{
    uint32_t value=0;
    if(!g_combatFields[id].mask || !CombatReadField(object,id,&value,4)) return false;
    *out=(value&g_combatFields[id].mask)!=0; return true;
}
static bool CombatWriteBool(uintptr_t object,int id,bool value)
{
    uint32_t bits=0;
    if(!g_combatFields[id].mask || !CombatReadField(object,id,&bits,4)) return false;
    bits=value ? bits|g_combatFields[id].mask : bits&~g_combatFields[id].mask;
    return WriteRigBytes(object+g_combatFields[id].offset,&bits,4);
}
#include "combat_native.inl"
static bool CombatInvoke(uintptr_t object,int fn,void* parms=nullptr)
{
    if(fn==CState||fn==CFastTrace)return CombatIndexedQuery(object,fn,parms);
    uint32_t empty=0;
    return CombatCall(object,g_combatFunctions[fn].fn,parms ? parms : &empty);
}
static bool CombatBoolCall(uintptr_t object,int fn,bool* out)
{
    uint32_t value=0xCDCDCDCD;
    if(!CombatInvoke(object,fn,&value) || value>1) return false;
    *out=value!=0; return true;
}
static int CombatHoldingHand() { return (int)InterlockedCompareExchange(&g_combatHand,0,0); }
static bool CombatLeftHandGun() { return CombatHoldingHand()==0 && PistolCalibrationActive(); }
static bool CombatLeftBoneReady(uintptr_t weapon)
{
    return g_combatLeftBoneWeapon==weapon && g_frames-g_combatLeftBoneFrame>=0 &&
        g_frames-g_combatLeftBoneFrame<=3;
}

struct CombatRequest { uintptr_t pawn=0, weapon=0; int action=CombatNone; long frame=0;
    MEVR_Vec3 velocity{},angular{}; bool motionValid=false; double time=0; };
static SRWLOCK g_combatRequestLock=SRWLOCK_INIT;
static CombatRequest g_combatRequests[8]{};
static int g_combatRequestCount=0;
static CombatGripDetector g_combatGripDetector;
static void CombatSampleRelease(CombatRequest* request,int hand=-1)
{
    if(hand<0) hand=CombatHoldingHand();
    if(!g_motionPoseHeadValid || g_xrSpace==XR_NULL_HANDLE || g_viewSpace==XR_NULL_HANDLE) return;
    const XrSpace space=hand==0?g_sLGripPose:g_sRGripPose;
    if(space==XR_NULL_HANDLE) return;
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION},location{XR_TYPE_SPACE_LOCATION};
    XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY}; location.next=&velocity;
    // Base-space velocity includes real head/body movement; view-space velocity
    // would subtract head motion and would throw sideways when looking around.
    const XrTime when=g_combatGripDetector.previousTime>0 ? (XrTime)(g_combatGripDetector.previousTime*1e9):0;
    if(!when || XR_FAILED(xrLocateSpace(g_viewSpace,g_xrSpace,when,&head)) ||
        XR_FAILED(xrLocateSpace(space,g_xrSpace,when,&location)) ||
        !(head.locationFlags&XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ||
        !(location.locationFlags&XR_SPACE_LOCATION_POSITION_TRACKED_BIT) ||
        !(velocity.velocityFlags&XR_SPACE_VELOCITY_LINEAR_VALID_BIT)) return;
    const auto q=head.pose.orientation;
    const XrQuaternionf inverse{-q.x,-q.y,-q.z,q.w};
    auto v=RotateByQuaternion(inverse,{velocity.linearVelocity.x,velocity.linearVelocity.y,velocity.linearVelocity.z});
    if(!FiniteVec(v) || VecLength(v)>12.0f) return;
    v=XrViewToUECamera(v);
    request->velocity=CameraVectorToWorld(g_motionPoseHead,{v.x*g_worldScale,v.y*g_worldScale,v.z*g_worldScale});
    if(velocity.velocityFlags&XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) {
        v=RotateByQuaternion(inverse,{velocity.angularVelocity.x,velocity.angularVelocity.y,velocity.angularVelocity.z});
        // Angular velocity is an axial vector: the XR -> UE reflection changes its sign.
        v=XrViewToUECamera({-v.x,-v.y,-v.z});
        if(FiniteVec(v) && VecLength(v)<30.0f) request->angular=CameraVectorToWorld(g_motionPoseHead,v);
    }
    request->motionValid=true;
}
static void CombatQueueAction(int action,uintptr_t weapon)
{
    CombatRequest request{g_playerPawn,weapon,action,g_frames}; request.time=NowMs();
    if(action==CombatDrop) CombatSampleRelease(&request);
    if(action==CombatDualDrop) CombatSampleRelease(&request,DualWieldHand());
    AcquireSRWLockExclusive(&g_combatRequestLock);
    if(g_combatRequestCount<8) g_combatRequests[g_combatRequestCount++]=request;
    ReleaseSRWLockExclusive(&g_combatRequestLock);
}

static void CombatGripTick(XrTime when)
{
    auto& detector=g_combatGripDetector;
    static uintptr_t previousPawn=0;
    uint32_t weapon=0;
    const bool live=g_combatInteractionReady && g_motionHands && g_gripToGrip && g_padEnabled &&
        g_xrState==XR_SESSION_STATE_FOCUSED && g_playerPawn && CurrentViewTargetIsPawn(g_playerPawn) &&
        SafeU32(g_playerPawn+g_offWeapon,&weapon);
    if(!live || previousPawn!=g_playerPawn) {
        detector.reset(); previousPawn=g_playerPawn;
        InterlockedExchange(&g_combatHeldMask,0); g_combatGripBlocksPunch=false;
        return;
    }
    const MotionPoseSample* pose[2]={&g_poseLGrip,&g_poseRGrip};
    bool valid[2]{},forward[2]{};
    const XrSpaceLocationFlags required=XR_SPACE_LOCATION_POSITION_VALID_BIT|XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    for(int h=0;h<2;++h) {
        valid[h]=pose[h]->active && (pose[h]->flags&required)==required;
        const auto& p=pose[h]->pose.position; // head/view frame, metres, -Z forward
        forward[h]=valid[h] && p.z < -0.25f && p.y>-0.55f && p.y<0.25f && fabsf(p.x)<0.70f;
    }
    const bool gripAcquired=(uint32_t)InterlockedCompareExchange(&g_combatGripAcquiredWeapon,0,0)==weapon;
    const int holding=CombatHoldingHand();
    const LONG gunMask=InterlockedCompareExchange(&g_gunGripMask,0,0);
    // The mask also carries the second pistol's hand (dual_wield.inl), which is not supporting the gun.
    const bool supportLatched=weapon && holding>=0 && holding<=1 && (gunMask&(1L<<(1-holding)))!=0 &&
        DualWieldHand()!=1-holding;
    const bool wasHeld[2]={detector.held[0],detector.held[1]},wasSeen[2]={detector.seen[0],detector.seen[1]};
    const int action=detector.sample((double)when*1e-9,weapon,holding,gripAcquired,
        valid,g_gripValue,forward,supportLatched,InterlockedCompareExchange(&g_combatHandNearPickup,0,0));
    InterlockedExchange(&g_combatHeldMask,(detector.held[0] ? 1:0)|(detector.held[1] ? 2:0)|
        (valid[0] ? 4:0)|(valid[1] ? 8:0));
    g_combatGripBlocksPunch=g_motionPunch && action==CombatDisarm;
    if(g_pistolHands && !weapon && action!=CombatDisarm) for(int h=0;h<2;++h)
        if(wasSeen[h] && !wasHeld[h] && detector.held[h]) CombatQueueAction(h==0?CombatCatchLeft:CombatCatchRight,0);
    if(action!=CombatNone && (action==CombatDisarm ? g_motionPunch:g_pistolHands)) CombatQueueAction(action,weapon);
    // Second pistol (dual_wield.inl). The game thread publishes which hand holds it and which hands
    // have a pistol in reach; this thread turns that hand's trigger into shots and its grip release
    // into a throw, like the main gun.
    const int dualHand=DualWieldHand();
    static int lastDualHand=-1; static bool dualGripArmed=false, dualTrigger=false;
    if(dualHand!=lastDualHand) { lastDualHand=dualHand; dualGripArmed=false; dualTrigger=false; }
    if(g_pistolHands && weapon && dualHand>=0 && dualHand<=1) {
        // Armed by holding: a pistol that arrives after the grip already opened stays until a fresh squeeze.
        if(detector.held[dualHand]) dualGripArmed=true;
        else if(dualGripArmed && wasSeen[dualHand] && wasHeld[dualHand] && detector.seen[dualHand]) {
            dualGripArmed=false; CombatQueueAction(CombatDualDrop,weapon);
        }
        const float t=g_triggerValue[dualHand];
        const bool pulled=std::isfinite(t) && t>=(dualTrigger ? 0.35f:0.65f);
        InterlockedExchange(&g_dualTriggerHeld, pulled ? 1 : 0);
        if(pulled && !dualTrigger) CombatQueueAction(CombatDualFire,weapon);
        dualTrigger=pulled;
    } else {
        InterlockedExchange(&g_dualTriggerHeld, 0);
        if(g_pistolHands && weapon) {
            const LONG inReach=InterlockedCompareExchange(&g_combatHandNearPickup,0,0);
            for(int h=0;h<2;++h)
                if((inReach&(1L<<h)) && h!=holding && wasSeen[h] && !wasHeld[h] && detector.held[h])
                    CombatQueueAction(h==0?CombatPickupLeft:CombatPickupRight,weapon);
        }
    }
}

// These gates mirror the non-weapon subset of PressedSwitchWeapon. Calls below
// intentionally use its pickup/disarm branches separately, never the Y fallback
// that plays ForceMiss or drops a weapon when the intended target is absent.
static bool CombatCanUseY(uintptr_t pawn,uint8_t* movement,uintptr_t* move)
{
    bool ignored=true,cinematic=true; uint32_t world=0,pauser=0;
    uint8_t against=255,anim=255,state=255,group=255; char name[64]{};
    if(!CurrentViewTargetIsPawn(pawn) || !CombatBoolCall(g_playerCtl,CIgnore,&ignored) || ignored ||
        !CombatBoolField(g_playerCtl,CCinematic,&cinematic) || cinematic ||
        !CombatReadField(pawn,CWorld,&world,4) || !CombatReadField(world,CPauser,&pauser,4) || pauser ||
        !CombatReadField(pawn,CAgainstWall,&against,1) || against ||
        !SafeRead(pawn+g_offWeaponAnimState,&anim,1) || (anim!=0 && anim!=1 && anim!=2) ||
        !SafeRead(pawn+g_offMoveState,&state,1) || state==2 || state==20 ||
        !ReadMoveClassName(pawn,state,name,sizeof(name),move) ||
        !CombatReadField(*move,CMoveGroup,&group,1) || group) return false;
    *movement=state; return true;
}

static uintptr_t g_combatObservedWeapon=0, g_combatInteractionPawn=0;
static int g_combatPendingPickupHand=-1;
static long g_combatPendingPickupFrame=0;
static uintptr_t g_combatPendingDrop=0;
static CombatRequest g_combatRelease{};
static CombatFourPunchCombo g_combatCombo;
static int g_combatQueuedHands[4]{},g_combatQueuedHandCount=0,g_combatDispatchHand=-1;
static bool g_combatDispatchConsumed=false,g_combatTriggerOverride=false;
static int32_t g_combatSavedQueued=0;

static void CombatBeforeScript(uintptr_t object,uint32_t node)
{
    if(object==g_vrZiplineMove&&node==g_combatFunctions[CZipView].fn&&
        g_headTracking&&g_xrState==XR_SESSION_STATE_FOCUSED&&g_combatInteractionReady&&
        !g_vrZiplineViewOverride&&g_combatFunctions[CAbortLook].fn) {
        bool assist=false;
        if(CombatBoolField(object,CZipAssist,&assist)&&
            CombatBoolField(object,CZipConstrain,&g_vrZiplineSavedConstraint)) {
            if(assist&&CombatWriteBool(object,CZipAssist,false)&&CombatInvoke(object,CAbortLook))
                Log("[head] zipline automatic look target cancelled for headset control");
            // The native stick constraint clamps Controller.Rotation each tick,
            // competing with headset writes. Scope its bypass to this one call.
            g_vrZiplineViewOverride=CombatWriteBool(object,CZipConstrain,false);
        }
    }
    if(!g_combatInteractionReady || object!=g_combatMeleeMove ||
        node!=g_combatFunctions[CTrigger].fn) return;
    int hand=-1;
    if(g_combatDispatchHand>=0) { hand=g_combatDispatchHand; g_combatDispatchConsumed=true; }
    else if(g_combatQueuedHandCount>0) {
        hand=g_combatQueuedHands[0];
        for(int i=1;i<g_combatQueuedHandCount;++i) g_combatQueuedHands[i-1]=g_combatQueuedHands[i];
        --g_combatQueuedHandCount;
    }
    if(hand<0) { g_combatCombo.reset(); return; }
    if(!CombatReadField(object,CComboQueued,&g_combatSavedQueued,4) ||
        g_combatSavedQueued<0 || g_combatSavedQueued>2 || !CombatWriteBool(object,CLeft,hand==0)) return;
    const bool finisher=g_combatCombo.started(NowMs()*0.001);
    const int32_t counter=finisher ? 2:0, zero=0;
    g_combatTriggerOverride=WriteRigBytes(object+g_combatFields[CComboCounter].offset,&counter,4) &&
        WriteRigBytes(object+g_combatFields[CComboQueued].offset,&zero,4);
    Log("[combat-melee] accepted %s attack %s",hand==0 ? "LEFT":"RIGHT",
        finisher ? "4: two-hand finisher requested":"with matching hand");
}
static void CombatAfterScript(uintptr_t object,uint32_t node,void* result)
{
    if(object==g_vrIntoZiplineMove && g_combatFunctions[CIntoZipCanDo].fn &&
       node==g_combatFunctions[CIntoZipCanDo].fn && result &&
       g_motionHands && !g_standardControllerActive && !g_menuBlocksGameplay) {
        const bool leftUp  = g_swingL.tracked && g_swingL.rel.y > -0.05f;
        const bool rightUp = g_swingR.tracked && g_swingR.rel.y > -0.05f;
        const bool bothTracked = g_swingL.tracked && g_swingR.tracked;
        const bool raised = bothTracked ? (leftUp && rightUp) : (leftUp || rightUp);
        uint32_t ret = 0;
        const bool inReach = SafeU32((uintptr_t)result, &ret) && ret != 0;
        // The game says a zipline is in reach: offer the grab hint either way (the hint
        // tracker withdraws it again if the player gets on before reading it).
        if (inReach) InterlockedExchange(&g_ziplineNearHint, 1);
        if (!raised) {
            if (inReach) {
                const uint32_t zero = 0;
                WriteRigBytes((uintptr_t)result, &zero, 4);
                static double s_lastLog = 0.0;
                const double now = NowMs() * 0.001;
                if (now - s_lastLog > 1.0) {
                    s_lastLog = now;
                    Log("[zipline] blocked auto-engage (raise hands above head: L %+.2f R %+.2f m)",
                        g_swingL.rel.y, g_swingR.rel.y);
                }
            }
        }
        return;
    }
    if(object==g_vrZiplineMove&&node==g_combatFunctions[CZipView].fn&&g_vrZiplineViewOverride){
        CombatWriteBool(object,CZipConstrain,g_vrZiplineSavedConstraint);
        g_vrZiplineViewOverride=false;
    }
    if(!g_combatInteractionReady || object!=g_combatMeleeMove) return;
    if(node==g_combatFunctions[CTrigger].fn && g_combatTriggerOverride) {
        const int32_t zero=0;
        WriteRigBytes(object+g_combatFields[CComboCounter].offset,&zero,4);
        WriteRigBytes(object+g_combatFields[CComboQueued].offset,&g_combatSavedQueued,4);
        g_combatTriggerOverride=false;
    }
    if(node==g_combatFunctions[CStopMelee].fn) g_combatQueuedHandCount=0;
}

// dual_wield.inl, included at the end of this file.
static bool DualCanTake(uintptr_t pawn,uint32_t primary,int hand);
static bool DualPickupEligible(uintptr_t pawn,uint32_t object);
static bool DualTryTake(uintptr_t pawn,int hand,uint32_t target,uint32_t manager,uint32_t world);
static void DualTick(uintptr_t pawn,uint32_t primary);
static void DualFire(uintptr_t pawn,uint32_t primary);
static void DualDrop(uintptr_t pawn,const CombatRequest& request);
static void DualPublishOffHandRel(int hand,const Mat3& relative,const float local[3],const Mat3& adjust,const Mat3& restRight);
// KeepEmptyGuns: the game drops the player's gun 1.5 s after its last round (TdWeapon.WeaponEmpty ->
// state OutOfAmmo -> DropWeaponTimer, only while bAutoDrop). Clearing bAutoDrop on the held gun keeps
// it in the hand; release the grip to drop or throw it. An empty trigger pull gives a dry-click rumble.
// The game's own empty-trigger click (TdWeapon state OutOfAmmo.StartFire):
// Instigator.PlaySound(WeaponClickSnd, true, true, true, location). Falls back to a rumble.
static bool g_dryClickReady=false;
// Played through Weapon.WeaponPlaySound (a script function, so ProcessEvent runs it), the route the
// pump and bolt sounds use. Logs the first few clicks so a silent one can be traced.
// Only the gun's click field is needed up front; the function that plays it is found on use
// (game_sound.inl), so a missed startup lookup no longer silences the click for the session.
static bool CombatDryClickValidate()
{
    const bool ok=g_combatFields[CClickSound].offset>=0;
    Log("[gun] empty-gun click sound: %s",ok?"ready (the gun's WeaponClickSnd; Windows click if the game cannot play it)":
        "TdWeapon.WeaponClickSnd missing - Windows click instead");
    return true;
}
static void CombatDryClick(uintptr_t pawn,uint32_t weapon,int hand)
{
    (void)pawn;
    static uint32_t loggedWeapon=0;static int loggedHere=0;
    uint32_t cue=0;
    if(weapon&&g_combatFields[CClickSound].offset>=0)SafeU32(weapon+g_combatFields[CClickSound].offset,&cue);
    const int route=cue?GamePlayCue(weapon,cue):kSoundNone;
    if(route==kSoundNone)SoundWindowsClick();
    // The first two clicks of every gun, and every click that needed the Windows fallback.
    if(weapon!=loggedWeapon){loggedWeapon=weapon;loggedHere=0;}
    if(loggedHere<2||route==kSoundNone){++loggedHere;
        Log("[gun] empty trigger on %p (%s): click cue %08X %s",(void*)(uintptr_t)weapon,
            weapon==g_gun.weapon?g_gun.className:"second pistol",cue,
            route!=kSoundNone?SoundRouteName(route):!cue?"- gun has no click cue, Windows click":"- game route failed, Windows click");}
    if(route==kSoundNone&&!g_standardControllerActive&&hand>=0&&hand<=1)HapticSend(hand,0.12f*g_hapticStrength,0.008f);
}
static uint32_t g_keepEmptyWeapon=0;
static bool g_keepEmptyTriggerDown=false,g_keepEmptyLogged=false;
static void CombatKeepEmptyGun(uintptr_t pawn,uint32_t weapon)
{
    if(!weapon||g_combatFields[CAutoDrop].offset<0)return;
    if(weapon!=g_keepEmptyWeapon){g_keepEmptyWeapon=weapon;g_keepEmptyTriggerDown=false;g_keepEmptyLogged=false;}
    bool autoDrop=false;
    if(!CombatBoolField(weapon,CAutoDrop,&autoDrop))return;
    if(autoDrop==g_keepEmptyGuns){
        CombatWriteBool(weapon,CAutoDrop,!g_keepEmptyGuns);
        if(!g_keepEmptyLogged){Log("[gun] %s %p: drop when empty %s",g_keepEmptyGuns?"keeping empty gun":"restored auto-drop for",
            (void*)(uintptr_t)weapon,g_keepEmptyGuns?"off":"on");g_keepEmptyLogged=true;}
    }
    if(!g_keepEmptyGuns)return;
    const int hand=CombatHoldingHand();
    if(hand<0||hand>1)return;
    const float t=g_triggerValue[hand];
    if(!g_keepEmptyTriggerDown&&t>0.65f){
        g_keepEmptyTriggerDown=true;
        int ammo=1;   // Weapon.AmmoCount, the offset gun_tracking.inl resolved
        if(g_gunAmmoOff>=0&&SafeRead(weapon+g_gunAmmoOff,&ammo,sizeof(ammo))&&ammo==0)
            CombatDryClick(pawn,weapon,hand);
    } else if(g_keepEmptyTriggerDown&&t<0.35f) g_keepEmptyTriggerDown=false;
}
// Why the last drop attempt did not happen (logged on change while a drop is pending).
static const char* g_combatDropWhy=nullptr;
static void CombatTryDrop(uintptr_t pawn,uintptr_t weapon);   // also swaps an empty gun (combat_spatial.inl)

// ---- after a drop (2026-12-03: "the guns didn't release when I let go of grab") ----
// Three ways a released gun came straight back, all handled for a moment after the drop:
//   - the same hand's grip bounced past the pickup threshold and re-took it (hand pickups are
//     immediate now): that hand cannot pick up for 0.6 s;
//   - the game's touch pickup: in VR a dropped gun lands at the player's feet and the game hands
//     it back when its cool-down ends: Pawn.bCanPickupInventory is cleared for 4 s (set again
//     around the mod's own pickup calls);
//   - a second gun in the other inventory slot (light/heavy), which the game switches to when the
//     held one leaves: in VR there is no holster, so it is dropped as well.
static double   g_combatGripDropAt=-1e9;
static int      g_combatGripDropHand=-1;
static uint32_t g_combatHiddenGuns[8]{}; static int g_combatHiddenCount=0;
static uint32_t g_combatDropBack=0; static double g_combatDropBackUntil=0;
static int      g_invChainOff=-1,g_invNextOff=-1,g_canPickupOff=-1;
static uint32_t g_canPickupMask=0;
static uint32_t DualWieldWeapon();   // dual_wield.inl
static void CombatNoteGripDrop(int hand){g_combatGripDropAt=NowMs();g_combatGripDropHand=hand;}
static bool CombatJustDropped(int hand){return hand>=0&&hand==g_combatGripDropHand&&NowMs()-g_combatGripDropAt<600.0;}
static void CombatInventoryMetadata()
{
    DetachedPropRequest inv[]={{"InventoryManager","InventoryChain","ObjectProperty",&g_invChainOff},
                               {"Inventory","Inventory","ObjectProperty",&g_invNextOff}};
    LookupDetachedPropsBatch(inv,2);
    g_canPickupOff=LookupProp("Pawn","bCanPickupInventory",false);
    if(g_canPickupOff>=0&&g_lastPropObj&&g_offBoolMask>=0)SafeU32(g_lastPropObj+g_offBoolMask,&g_canPickupMask);
    if(!g_canPickupMask||(g_canPickupMask&(g_canPickupMask-1))){g_canPickupMask=0;}
    Log("[combat-grab] inventory metadata: InventoryChain=%d Inventory.Inventory=%d | Pawn.bCanPickupInventory=%d mask %08X"
        " (touch pickup after a drop %s)",g_invChainOff,g_invNextOff,g_canPickupOff,g_canPickupMask,
        g_canPickupMask?"can be held off":"CANNOT be held off");
}
// Weapons in the player's inventory other than `except` (and the second pistol), with their names.
static int CombatInventoryOthers(uintptr_t pawn,uint32_t except,uint32_t* out,int cap,char* text,size_t textCap)
{
    text[0]=0;int n=0;uint32_t manager=0,item=0;
    if(g_invChainOff<0||g_invNextOff<0||!CombatReadField(pawn,CInvManager,&manager,4)||manager<0x10000||
        !SafeU32(manager+g_invChainOff,&item)){snprintf(text,textCap,"(inventory unreadable)");return -1;}
    const uint32_t dual=DualWieldWeapon();
    for(int i=0;item>=0x10000&&i<16;++i){
        if(item!=except&&item!=dual&&LooksLikeRigObject(item,"TdWeapon")){
            char cls[64]="?";ReadClassName(item,cls,sizeof(cls));
            if(n<cap)out[n]=item;++n;
            const size_t len=strlen(text);
            snprintf(text+len,textCap-len,"%s%s %p",len?", ":"",cls,(void*)(uintptr_t)item);
        }
        uint32_t next=0;if(!SafeU32(item+g_invNextOff,&next)||next==item)break;item=next;
    }
    if(!n)snprintf(text,textCap,"no other gun");
    return n;
}
static uintptr_t g_touchPawn=0;static bool g_touchCleared=false;static int g_touchLogged=0;
static void CombatSetTouchPickup(uintptr_t pawn,bool on)
{
    uint32_t v=0;
    if(g_canPickupOff<0||!g_canPickupMask||!pawn||!SafeU32(pawn+g_canPickupOff,&v))return;
    const uint32_t want=on?(v|g_canPickupMask):(v&~g_canPickupMask);
    if(want!=v)WriteRigBytes(pawn+g_canPickupOff,&want,4);
}
// Game thread, every tick: touch pickup held off for 4 s after a drop, then given back.
static void CombatTouchPickupTick(uintptr_t pawn)
{
    if(g_canPickupOff<0||!g_canPickupMask)return;
    if(pawn!=g_touchPawn){g_touchPawn=pawn;g_touchCleared=false;}
    const bool hold=NowMs()-g_combatGripDropAt<4000.0;
    if(hold&&!g_touchCleared){
        uint32_t v=0;
        if(SafeU32(pawn+g_canPickupOff,&v)&&(v&g_canPickupMask)){
            CombatSetTouchPickup(pawn,false);g_touchCleared=true;
            if(g_touchLogged<3){++g_touchLogged;Log("[combat-grab] touch pickup held off for 4 s after the drop");}
        }
    }else if(!hold&&g_touchCleared){CombatSetTouchPickup(pawn,true);g_touchCleared=false;}
}
#include "combat_spatial.inl"
#include "combat_body_hits.inl"
#include "disarm_choreo.inl"

// The tutorial's "drop the gun" step waits for ETE_WeaponDropped (19), which the game reports only
// from the Y handler (TdPlayerController.PressedSwitchWeapon: myPawn.OnTutorialEvent(19) first).
// A physical drop goes straight to DropFrom, so the tutorial never heard it. On the tutorial pawn
// only, report the same event after a hand drop. Elsewhere this does nothing.
static void CombatTutorialWeaponDropped(uintptr_t pawn)
{
    if(!g_tutEventFn) return;
    char cls[48]{};
    if(!ReadClassName(pawn,cls,sizeof(cls)) || strcmp(cls,"TdTutorialPawn")) return;
    static int paramOk=-1;
    if(paramOk<0) {
        const int off=BhParamOffset(g_tutEventFn,"TutorialEvent");
        paramOk=off==0 ? 1:0;
        if(!paramOk) Log("[tutorial] OnTutorialEvent parameter at +%d, not +0 - physical drops will not count",off);
    }
    if(!paramOk) return;
    struct { int32_t ev; uint32_t pad[7]; } parms{ 19, {} };
    const bool ok=CombatCall(pawn,g_tutEventFn,&parms);
    Log("[tutorial] physical gun drop reported to the tutorial as a Y drop (ETE_WeaponDropped 19): %s",ok?"ok":"CALL FAILED");
}

static void CombatTryDrop(uintptr_t pawn,uintptr_t weapon)
{
    bool canDrop=false,canThrow=false;
    if(!GunIsTracked(weapon)) { g_combatDropWhy="gun not tracked"; return; }
    if(!CombatBoolCall(pawn,CCanDrop,&canDrop) || !canDrop) { g_combatDropWhy="game says the pawn cannot drop (CanDrop)"; return; }
    if(!CombatBoolCall(weapon,CCanThrow,&canThrow) || !canThrow) { g_combatDropWhy="game says the weapon cannot be thrown (CanThrow)"; return; }
    if(CombatHoldingHand()==0 && !CombatLeftBoneReady(weapon)) { g_combatDropWhy="left-hand bone not ready"; return; }
    struct Joint { MEVR_Vec3 location; int32_t rotation[3]; } joint{};
    if(!CombatInvoke(pawn,CJoint,&joint) || !FiniteVec(joint.location)) { g_combatDropWhy="no hand joint location"; return; }
    MEVR_Vec3 player{};
    if(!SafeRead(pawn+g_offActorLocation,&player,sizeof(player)) ||
        VecLength({joint.location.x-player.x,joint.location.y-player.y,joint.location.z-player.z})>300) {
        g_combatDropWhy="hand joint too far from the pawn"; return;
    }
    struct Drop { MEVR_Vec3 location,velocity; int32_t rotation[3]; MEVR_Vec3 angular; } drop{};
    static_assert(sizeof(Drop)==48,"drop ABI");
    drop.location=joint.location; memcpy(drop.rotation,joint.rotation,sizeof(drop.rotation));
    if(g_combatRelease.motionValid && NowMs()-g_combatRelease.time<150.0) {
        drop.velocity=g_combatRelease.velocity; drop.angular=g_combatRelease.angular;
        MEVR_Vec3 locomotion{};
        if(CombatReadField(pawn,CActorVelocity,&locomotion,sizeof(locomotion)) && FiniteVec(locomotion) && VecLength(locomotion)<2000) {
            drop.velocity.x+=locomotion.x;drop.velocity.y+=locomotion.y;drop.velocity.z+=locomotion.z;
        }
    }
    if(!CombatInvoke(pawn,CLOIOff)) { g_combatDropWhy="LOI off call failed"; return; }
    uint32_t world=0;
    if(CombatReadField(pawn,CWorld,&world,4) && world!=g_combatPickupWorld) {
        CombatSpatialReset();g_combatPickupWorld=world;
    }
    g_combatWatchingDrop=true; g_combatLastThrownPickup=0;
    const bool dropped=CombatInvoke(weapon,CDropFrom,&drop);
    g_combatWatchingDrop=false;
    if(!dropped) { g_combatDropWhy="DropFrom call failed"; return; }
    g_combatDropWhy=nullptr;
    BodyHitTrackThrown(g_combatLastThrownPickup);
    uint32_t stillEquipped=0; bool hidden=false;
    if(SafeU32(pawn+g_offWeapon,&stillEquipped) && stillEquipped==weapon &&
        CombatBoolField(weapon,CHidden,&hidden) && hidden) CombatInvoke(pawn,CRemove);
    g_combatPendingDrop=0;
    CombatNoteGripDrop(CombatHoldingHand());
    CombatTouchPickupTick(pawn);   // off before the game's next touch check, not a frame later
    Log("[combat-grab] %s-hand throw at (%.1f %.1f %.1f), velocity (%.1f %.1f %.1f) UU/s spin %.1f rad/s",
        CombatHoldingHand()==0 ? "LEFT":"RIGHT",joint.location.x,joint.location.y,joint.location.z,
        drop.velocity.x,drop.velocity.y,drop.velocity.z,VecLength(drop.angular));
    CombatTutorialWeaponDropped(pawn);
    char inv[256];
    g_combatHiddenCount=CombatInventoryOthers(pawn,(uint32_t)weapon,g_combatHiddenGuns,8,inv,sizeof(inv));
    if(g_combatHiddenCount<0)g_combatHiddenCount=0;
    Log("[combat-grab] inventory after the drop: %s",inv);
}

static void CombatTryDisarm(uintptr_t pawn)
{
    float minimum=0,maximum=0,angle=0; MEVR_Vec3 velocity{}; int32_t rotation[3]{};
    if(!CombatReadField(g_playerCtl,CMinRange,&minimum,4) || !CombatReadField(g_playerCtl,CMaxRange,&maximum,4) ||
        !CombatReadField(g_playerCtl,CMaxAngle,&angle,4) || !CombatReadField(pawn,CActorVelocity,&velocity,sizeof(velocity)) ||
        !SafeRead(pawn+g_offActorRotation,rotation,sizeof(rotation)) || !FiniteVec(velocity) ||
        !std::isfinite(minimum) || !std::isfinite(maximum) || !std::isfinite(angle) || minimum<0 || maximum<minimum) return;
    const float radians=3.14159265358979323846f/32768.0f;
    const float p=rotation[0]*radians,y=rotation[1]*radians;
    const float speed=velocity.x*cosf(p)*cosf(y)+velocity.y*cosf(p)*sinf(y)+velocity.z*sinf(p);
    struct Target { float distance,angle; uint32_t result; } target{};
    target.distance=(std::min)(maximum,(std::max)(minimum,(std::max)(0.0f,speed)*0.4f));
    target.angle=angle;
    if(!CombatInvoke(g_playerCtl,CGetTarget,&target) || !LooksLikeRigObject(target.result,"TdPawn")) return;
    uintptr_t disarm=0; char name[64]{};
    uint32_t previousTarget=0;
    if(!ReadMoveClassName(pawn,18,name,sizeof(name),&disarm) || !LooksLikeRigObject(disarm,"TdMOVE_Disarm") ||
        !CombatReadField(g_playerCtl,CTarget,&previousTarget,4) ||
        !WriteRigBytes(g_playerCtl+g_combatFields[CTarget].offset,&target.result,4)) return;
    bool allowed=false;
    if(CombatBoolCall(disarm,CCanDisarm,&allowed) && allowed) {
        uint32_t action=4;
        CombatInvoke(pawn,CHandleAction,&action);
        Log("[combat-grab] two-hand forward grab -> game-validated disarm attempt");
    } else {
        WriteRigBytes(g_playerCtl+g_combatFields[CTarget].offset,&previousTarget,4);
        Log("[combat-grab] two-hand grab: target rejected by normal disarm checks");
    }
}

static void CombatObserveWeapon(uintptr_t pawn,uint32_t weapon)
{
    if(pawn!=g_combatInteractionPawn) {
        g_combatInteractionPawn=pawn; g_combatObservedWeapon=0;
        g_combatPendingPickupHand=-1; g_combatPendingDrop=0;
        g_combatQueuedHandCount=0; g_combatCombo.reset();
        CombatSpatialReset();
        InterlockedExchange(&g_combatHand,g_defaultGunHand==0?0:1); InterlockedExchange(&g_combatGripAcquiredWeapon,0);
    }
    if(weapon!=g_combatObservedWeapon) {
        const bool grabbed=weapon && g_combatPendingPickupHand>=0 && g_frames-g_combatPendingPickupFrame<180;
        InterlockedExchange(&g_combatHand,grabbed ? g_combatPendingPickupHand:(g_defaultGunHand==0?0:1));
        InterlockedExchange(&g_combatGripAcquiredWeapon,grabbed ? (LONG)weapon:0);
        g_combatPendingPickupHand=-1; g_combatPendingDrop=0; g_combatObservedWeapon=weapon;
        g_combatLeftBoneWeapon=0; g_combatQueuedHandCount=0; g_combatCombo.reset();
        if(weapon) Log("[combat-grab] weapon %p assigned to %s hand (%s)",(void*)(uintptr_t)weapon,
            CombatHoldingHand()==0 ? "LEFT":"RIGHT",grabbed ? "grip release armed":"latched until first squeeze");
        const double sinceDrop=NowMs()-g_combatGripDropAt;
        if(weapon&&!grabbed&&sinceDrop<3000.0){
            bool hidden=false;
            for(int i=0;i<g_combatHiddenCount&&i<8;++i)if(g_combatHiddenGuns[i]==weapon)hidden=true;
            char cls[64]="?";ReadClassName(weapon,cls,sizeof(cls));
            Log("[combat-grab] the game equipped %s %p %.0f ms after the drop, not by hand: %s",cls,(void*)(uintptr_t)weapon,
                sinceDrop,hidden?"a second gun it was carrying - dropping it too":
                "not in the inventory at the drop (a floor pickup by the game, or a disarm)");
            if(hidden){g_combatDropBack=weapon;g_combatDropBackUntil=NowMs()+1500.0;}
        }
    }
    if(g_combatPendingPickupHand>=0 && g_frames-g_combatPendingPickupFrame>=180) g_combatPendingPickupHand=-1;
}

// Tutorial disarm (TdMove_Disarm_Tutorial only). 2026-12-05/06 runs: in the tutorial's "drop the
// gun" disarm the game's own TakeDisarmedPawnsWeapon creates the gun for Faith (a Colt1911, hidden
// until equipped) but its StopMove then skips SetCurrentWeapon (DisarmState read DS_Miss by then),
// so Faith ends the move empty-handed and the gun is never seen. Here, and only here, the game's
// own hand-over is finished: that same gun is equipped and attached when the move ends. Disarms
// where the tutorial creates no gun (its frontal ones) are left exactly as they are, and nothing
// outside the tutorial move is touched. Also logs what the move holds ([tut-gun]).
static void TutorialDisarmDiag(uintptr_t pawn,uint32_t weapon)
{
    static uint32_t lastWeapon=0,lastDisarmed=0; static int lastHidden[2]={-1,-1};
    static double lastAt=0; static bool was=false;
    static uint32_t created=0; static char createdCls[64]{};
    uint8_t move=0xFF; char mcls[48]{}; uintptr_t moveObj=0;
    const bool tut=g_offMoveState>=0 && SafeRead(pawn+g_offMoveState,&move,1) && move==18 &&
        ReadMoveClassName(pawn,18,mcls,sizeof(mcls),&moveObj) && moveObj && !_stricmp(mcls,"TdMove_Disarm_Tutorial");
    if(!tut) {
        if(was) {
            Log("[tut-gun] tutorial disarm over (move %u), pawn weapon %p",(unsigned)move,(void*)(uintptr_t)weapon);
            char cls[64]{};
            if(created && !weapon && DisarmCallsValid() && ReadClassName(created,cls,sizeof(cls)) && !strcmp(cls,createdCls)) {
                bool equipped=false,attached=false;
                const bool held=DisarmEquip(pawn,created,cls,1,&equipped,&attached);
                Log("[tut-gun] the tutorial made %s %p for Faith but did not equip it - handing it over"
                    " (SetCurrentWeapon %s, AttachWeaponToHand %s)%s",cls,(void*)(uintptr_t)created,
                    equipped?"ok":"FAILED",attached?"ok":"FAILED",held?" - now in hand":" - retrying");
                if(!held) {
                    g_disarmEquip=DisarmEquipRetry{};
                    g_disarmEquip.weapon=created;
                    strncpy_s(g_disarmEquip.cls,cls,_TRUNCATE);
                    g_disarmEquip.pawn=pawn;
                    g_disarmEquip.world=DisarmWorldOf(pawn);
                    g_disarmEquip.hand=1;
                    g_disarmEquip.framesLeft=10;
                }
            } else if(created) {
                Log("[tut-gun] tutorial gun %p not handed over: %s",(void*)(uintptr_t)created,
                    weapon?"Faith already holds a weapon":"the gun object is gone or the calls are unavailable");
            }
        }
        was=false; created=0; createdCls[0]=0;
        return;
    }
    uint32_t disarmed=0;
    if(g_disarmMoveWepOff>=0) SafeU32(moveObj+g_disarmMoveWepOff,&disarmed);
    if(disarmed>=0x10000 && disarmed!=created) {
        char cls[64]{};
        if(ReadClassName(disarmed,cls,sizeof(cls)) && strstr(cls,"TdWeapon") && !strstr(cls,"Taser")) {
            created=disarmed; strncpy_s(createdCls,cls,_TRUNCATE);
        }
    }
    bool hid[2]={false,false}; int hv[2]={-1,-1};
    if(weapon && CombatBoolField(weapon,CHidden,&hid[0])) hv[0]=hid[0]?1:0;
    if(disarmed && CombatBoolField(disarmed,CHidden,&hid[1])) hv[1]=hid[1]?1:0;
    const double now=NowMs();
    if(was && weapon==lastWeapon && disarmed==lastDisarmed && hv[0]==lastHidden[0] && hv[1]==lastHidden[1] && now-lastAt<500.0) return;
    char wc[48]="-",dc[48]="-";
    if(weapon) ReadClassName(weapon,wc,sizeof(wc));
    if(disarmed) ReadClassName(disarmed,dc,sizeof(dc));
    uint8_t ds=0xFF; CombatReadField(moveObj,CDisarmState,&ds,1);
    Log("[tut-gun] %s DisarmState %u | pawn Weapon %p %s bHidden %d tracked %d | DisarmedWeapon %p %s bHidden %d",
        was?"in":"ENTER",(unsigned)ds,(void*)(uintptr_t)weapon,wc,hv[0],weapon?(int)GunIsTracked(weapon):0,
        (void*)(uintptr_t)disarmed,dc,hv[1]);
    was=true; lastWeapon=weapon; lastDisarmed=disarmed; lastHidden[0]=hv[0]; lastHidden[1]=hv[1]; lastAt=now;
}

static void CombatGameplayTick(uintptr_t pawn)
{
    // Punches need only their own metadata (BhMetadataReady) and the event slot, which are ready
    // well before the gun hooks: 2026-12-04 09:48 run, hit metadata at t=23.5 s, the rest of the
    // background lookup (takedown, inventory, gun layout) at t=33.3 s - ten seconds of play in which
    // right-hand punches did nothing. Until the full set is ready, the hits run on their own.
    if(!g_combatInteractionReady && !g_menuBlocksGameplay && !g_combatFault && pawn==g_playerPawn &&
        g_peSlot>=0 && BhMetadataReady()) {
        uint32_t early=0;
        if(SafeU32(pawn+g_offWeapon,&early)) BodyHitTick(pawn,early);
        return;
    }
    if(g_menuBlocksGameplay || !g_combatInteractionReady || g_combatFault || pawn!=g_playerPawn) return;
    NativeLensFlareTick();
    uint32_t weapon=0;
    if(!SafeU32(pawn+g_offWeapon,&weapon)) return;
    CombatObserveWeapon(pawn,weapon);
    char name[64]{};
    // Seed during ordinary gameplay, before ZipLine.UpdateViewRotation / IntoZipLine.CanDoMove start.
    if(!ReadMoveClassName(pawn,27,name,sizeof(name),&g_vrIntoZiplineMove)||
        !LooksLikeRigObject(g_vrIntoZiplineMove,"TdMove_IntoZipLine"))g_vrIntoZiplineMove=0;
    if(!ReadMoveClassName(pawn,28,name,sizeof(name),&g_vrZiplineMove)||
        !LooksLikeRigObject(g_vrZiplineMove,"TdMove_ZipLine"))g_vrZiplineMove=0;
    if(!ReadMoveClassName(pawn,17,name,sizeof(name),&g_combatMeleeMove) ||
        !LooksLikeRigObject(g_combatMeleeMove,"TdMove_Melee")) g_combatMeleeMove=0;
    CombatRequest requests[8]{}; int count=0;
    AcquireSRWLockExclusive(&g_combatRequestLock);
    count=g_combatRequestCount; memcpy(requests,g_combatRequests,sizeof(CombatRequest)*count);
    g_combatRequestCount=0;
    ReleaseSRWLockExclusive(&g_combatRequestLock);
    CombatThrowawayWatch(pawn);
    CombatSpatialTick(pawn,weapon);
    CombatYPickupTick(pawn,weapon);
    BodyHitTick(pawn,weapon);
    DisarmChoreoGameplayTick(pawn,weapon);
    if(!SafeU32(pawn+g_offWeapon,&weapon))return;
    CombatObserveWeapon(pawn,weapon);
    TutorialDisarmDiag(pawn,weapon);
    GunTick(pawn,weapon);
    DualTick(pawn,weapon);
    CombatKeepEmptyGun(pawn,weapon);
    CombatTouchPickupTick(pawn);
    if(g_combatDropBack){
        if(weapon!=g_combatDropBack||NowMs()>g_combatDropBackUntil){
            if(weapon==g_combatDropBack)Log("[combat-grab] could not drop the second gun %p (%s)",
                (void*)(uintptr_t)weapon,g_combatDropWhy?g_combatDropWhy:"not tracked yet");
            g_combatDropBack=0;
        }else if(GunIsTracked(weapon)){
            g_combatRelease=CombatRequest{};g_combatDropWhy=nullptr;
            CombatTryDrop(pawn,weapon);
            if(!g_combatDropWhy){Log("[combat-grab] second gun %p dropped",(void*)(uintptr_t)weapon);g_combatDropBack=0;}
        }
    }
    // The second pistol's trigger and release act at once and never stop the loop below.
    for(int i=0;i<count;++i) {
        auto& r=requests[i];
        if(r.action!=CombatDualFire && r.action!=CombatDualDrop) continue;
        if(r.pawn==pawn && r.frame<=g_frames && g_frames-r.frame<=15) {
            if(r.action==CombatDualFire) DualFire(pawn,weapon); else DualDrop(pawn,r);
        }
        r.action=CombatNone;
    }
    if(!count && !g_combatPendingDrop) return;
    uint8_t state=255; uintptr_t move=0;
    const bool usable=g_xrState==XR_SESSION_STATE_FOCUSED && CombatCanUseY(pawn,&state,&move);
    for(int i=0;i<count;++i) {
        const auto& r=requests[i];
        if(r.action==CombatNone) continue;
        if(r.pawn!=pawn || r.frame>g_frames || g_frames-r.frame>15 || r.weapon!=weapon) {
            if(r.action==CombatDrop)
                Log("[combat-grab] grip release IGNORED: request for %p, now holding %p (age %ld frames)",
                    (void*)r.weapon,(void*)(uintptr_t)weapon,g_frames-r.frame);
            continue;
        }
        if(r.action==CombatDrop) {
            g_combatPendingDrop=weapon; g_combatRelease=r; g_combatDropWhy=nullptr;
            Log("[combat-grab] grip released on %p - drop pending (%s)",(void*)(uintptr_t)weapon,
                usable?"usable now":"waiting: the game is not taking Y/drop input in this state");
            continue;
        }
        // Armed, the only request taken here is the off hand reaching for a second pistol.
        const bool armedTake=weapon && (r.action==CombatPickupLeft || r.action==CombatPickupRight);
        if((weapon && !armedTake) || g_xrState!=XR_SESSION_STATE_FOCUSED || !CurrentViewTargetIsPawn(pawn)) continue;
        if(r.action==CombatCatchLeft || r.action==CombatCatchRight) {
            CombatBeginCatch(r.action==CombatCatchLeft?0:1); continue;
        }
        if(usable && (r.action==CombatPickupLeft || r.action==CombatPickupRight)) CombatTryPickup(pawn,r.action==CombatPickupLeft ? 0:1,move);
        else if(usable && r.action==CombatDisarm && InterlockedCompareExchange(&g_disarmActive,0,0)==0 &&
                !(g_disarmChoreo && DisarmYQuiet())) {
            CombatCancelCatch();
            const LONG parry=InterlockedCompareExchange(&g_disarmCanParry,0,0);
            if(g_disarmChoreo && parry==1) InterlockedExchange(&g_disarmStartRequest,1);
            else if(!g_disarmChoreo || parry==0) CombatTryDisarm(pawn);
        }
        else if((r.action==CombatPunchLeft || r.action==CombatPunchRight) && g_combatMeleeMove &&
            SafeRead(pawn+g_offMoveState,&state,1) && (state==1 || state==17)) {
            int32_t before=0,after=0;
            if(!CombatReadField(g_combatMeleeMove,CComboQueued,&before,4) || g_combatQueuedHandCount>=2) continue;
            g_combatDispatchHand=r.action==CombatPunchLeft ? 0:1; g_combatDispatchConsumed=false;
            CombatInvoke(g_playerCtl,CAttack);
            if(!g_combatDispatchConsumed && CombatReadField(g_combatMeleeMove,CComboQueued,&after,4) && after>before)
                g_combatQueuedHands[g_combatQueuedHandCount++]=g_combatDispatchHand;
            g_combatDispatchHand=-1;
        }
        // A request may synchronously equip a weapon or change movement.
        break;
    }
    const int held=(int)InterlockedCompareExchange(&g_combatHeldMask,0,0);
    const int holdHand=CombatHoldingHand();
    const bool supportStillHolding=g_gun.latch.latched() && (held&(1<<(1-holdHand)))!=0;
    if(g_combatPendingDrop && (g_combatPendingDrop!=weapon || (held&(1<<holdHand)) ||
        supportStillHolding || !(held&(4<<holdHand)) || g_xrState!=XR_SESSION_STATE_FOCUSED)) {
        Log("[combat-grab] pending drop cancelled: %s",
            g_combatPendingDrop!=weapon?"weapon changed":(held&(1<<holdHand))?"gun hand squeezed again":
            supportStillHolding?"support hand still holds the fore-end":!(held&(4<<holdHand))?"gun hand lost tracking":
            "headset not focused");
        g_combatPendingDrop=0;
    }
    if(usable && weapon && g_combatPendingDrop==weapon) {
        const char* before=g_combatDropWhy;
        CombatTryDrop(pawn,weapon);
        if(g_combatPendingDrop && g_combatDropWhy && g_combatDropWhy!=before)
            Log("[combat-grab] drop held back: %s",g_combatDropWhy);
    }
    if(SafeU32(pawn+g_offWeapon,&weapon)) CombatObserveWeapon(pawn,weapon);
}

// Rebase the per-instance RightWeapon bone onto the tracked left hand. The
// weapon remains attached to its original socket, so its muzzle/effects follow.
// SpaceBases is rebuilt by the game each pose; no shared socket asset is edited.
//
// ---- the gun's place in the hand (2026-12-03) ----
// The redirect used to keep the game's animated RightWeapon-in-RightHand transform. The armed
// animations move that bone for their own carry poses: crouch-walk folds it onto RightHand
// (measured 22 UU -> 0.0 UU the frame ground speed leaves 0), sprinting does the same (Walking,
// 1.7 UU), and the jump/fall poses shift it too - so the gun tilted out of the tracked hand and
// the latched support hand ended up behind the grip. In VR the gun belongs to the controller,
// so its place in the hand is now learned per weapon class only while the player has stood
// still in Walking for kStillMs (the stop blend is over by then), and that learned place is
// used in every state. Until a class has been learned the animated one is used as before.
struct CombatWeaponHold { char cls[48]; Mat3 relative; float local[3]; bool valid; bool refined; };
static CombatWeaponHold g_combatWeaponHolds[8]{};
static int g_combatWeaponHoldCount=0, g_combatWeaponHoldNext=0;
static uint32_t g_combatWeaponHoldObj=0;
static uint32_t g_combatWeaponHoldClassObj=0;
static int g_combatWeaponHoldSlot=-1;
static bool g_combatWeaponHoldValid=false;
static bool g_combatWeaponHoldLearnedLogged=false;
static bool g_combatWeaponHoldOverriding=false;
static double g_combatWeaponHoldStillSince=-1.0;
static double g_combatWeaponHoldSteadySince=-1.0;
static Mat3 g_combatWeaponHoldPrevRel{};
static float g_combatWeaponHoldPrevLocal[3]{};
static bool g_combatWeaponHoldHavePrev=false;

static void CombatHoldWeaponInHand(uint32_t weaponObj,Mat3* relative,float local[3])
{
    const double kStillMs=150.0;
    const double kSteadyMs=100.0;
    uint32_t classObj=0;
    if(weaponObj) SafeU32(weaponObj+kUObjectClassOff,&classObj);
    if(weaponObj!=g_combatWeaponHoldObj || classObj!=g_combatWeaponHoldClassObj) {
        g_combatWeaponHoldObj=weaponObj;
        g_combatWeaponHoldClassObj=classObj;
        g_combatWeaponHoldSlot=-1; g_combatWeaponHoldValid=false;
        g_combatWeaponHoldLearnedLogged=false; g_combatWeaponHoldOverriding=false;
        g_combatWeaponHoldStillSince=-1.0; g_combatWeaponHoldSteadySince=-1.0;
        g_combatWeaponHoldHavePrev=false;
        char cls[48]="";
        if(weaponObj && ReadClassName(weaponObj,cls,sizeof(cls)) && cls[0]) {
            for(int i=0;i<g_combatWeaponHoldCount;++i)
                if(!strcmp(g_combatWeaponHolds[i].cls,cls)) {
                    g_combatWeaponHoldSlot=i;
                    // Only reuse the slot if it was actually learned; an unlearned slot has a
                    // zero rotation matrix, which collapses the weapon mesh to 0 scale (invisible).
                    g_combatWeaponHoldValid=g_combatWeaponHoldLearnedLogged=g_combatWeaponHolds[i].valid;
                    break;
                }
            if(g_combatWeaponHoldSlot<0) {
                // A new class takes a free slot, or the oldest one; it stays invalid until learned.
                const int slot=(g_combatWeaponHoldCount<8?g_combatWeaponHoldCount++:g_combatWeaponHoldNext)&7;
                g_combatWeaponHoldSlot=slot;
                g_combatWeaponHoldNext=(slot+1)&7;
                g_combatWeaponHolds[slot]=CombatWeaponHold{};
                strncpy_s(g_combatWeaponHolds[slot].cls,cls,_TRUNCATE);
            }
        }
    }
    if(g_combatWeaponHoldSlot<0 || g_combatWeaponHoldSlot>=8) return;
    CombatWeaponHold& hold=g_combatWeaponHolds[g_combatWeaponHoldSlot];
    uint8_t move=0xFF;
    if(g_offMoveState>=0) SafeRead(g_playerPawn+g_offMoveState,&move,1);
    float spd=1e9f;
    const bool haveSpd=ReadPawnGroundSpeed(&spd);
    // Tolerate small roomscale sway (< 15 UU/s) when standing in Walking(1); crouch still needs
    // near-zero speed because crouch-walk folds RightWeapon immediately when speed leaves 0.
    const bool still=haveSpd && ((move==1 && spd<15.0f) || (move==15 && !hold.refined && spd<3.0f));
    const double now=NowMs();
    if(!still) g_combatWeaponHoldStillSince=-1.0;
    else if(g_combatWeaponHoldStillSince<0) g_combatWeaponHoldStillSince=now;
    const float len=VecLength({local[0],local[1],local[2]});
    const bool twoHanded=G::Profile(G::Classify(hold.cls)).twoHanded;
    const float minLen=twoHanded ? 8.0f : 2.5f;
    if(still && len>=minLen && len<=50.0f && now-g_combatWeaponHoldStillSince>=kStillMs) {
        hold.relative=*relative;
        for(int i=0;i<3;++i) hold.local[i]=local[i];
        const bool wasRefined=hold.refined;
        hold.valid=true;
        hold.refined=true;
        g_combatWeaponHoldValid=true;
        if(!g_combatWeaponHoldLearnedLogged || !wasRefined) {
            g_combatWeaponHoldLearnedLogged=true;
            Log("[gun-hold] learned %s's place in the hand standing still (move %u, speed %.1f): %.1f UU from the wrist",
                hold.cls,(unsigned)move,spd,len);
        }
    } else if(!hold.valid && move==1 && haveSpd && spd<260.0f && len>=minLen && len<=50.0f) {
        // Provisional capture while walking/jogging below sprint speed: Mirror's Edge only folds
        // RightWeapon during full-speed sprint or crouch-walk, so a steady walk pose locks the
        // rifle before the player ever sprints (avoiding sprint-fold sliding if they never paused).
        bool steady=false;
        if(g_combatWeaponHoldHavePrev) {
            float pd[3]; for(int i=0;i<3;++i) pd[i]=local[i]-g_combatWeaponHoldPrevLocal[i];
            float ptr=0; for(int i=0;i<3;++i) for(int j=0;j<3;++j) ptr+=relative->m[i][j]*g_combatWeaponHoldPrevRel.m[i][j];
            const float pdeg=acosf((std::max)(-1.0f,(std::min)(1.0f,(ptr-1.0f)*0.5f)))*57.2957795f;
            steady=(VecLength({pd[0],pd[1],pd[2]})<0.5f && pdeg<2.0f);
        }
        g_combatWeaponHoldPrevRel=*relative;
        for(int i=0;i<3;++i) g_combatWeaponHoldPrevLocal[i]=local[i];
        g_combatWeaponHoldHavePrev=true;
        if(!steady) g_combatWeaponHoldSteadySince=-1.0;
        else if(g_combatWeaponHoldSteadySince<0) g_combatWeaponHoldSteadySince=now;
        if(steady && g_combatWeaponHoldSteadySince>=0 && now-g_combatWeaponHoldSteadySince>=kSteadyMs) {
            hold.relative=*relative;
            for(int i=0;i<3;++i) hold.local[i]=local[i];
            hold.valid=true;
            g_combatWeaponHoldValid=true;
            if(!g_combatWeaponHoldLearnedLogged) {
                g_combatWeaponHoldLearnedLogged=true;
                Log("[gun-hold] learned %s's place in the hand while walking (move %u, speed %.0f): %.1f UU from the wrist",
                    hold.cls,(unsigned)move,spd,len);
            }
        }
    } else {
        g_combatWeaponHoldSteadySince=-1.0;
        g_combatWeaponHoldHavePrev=false;
    }
    if(!g_combatWeaponHoldValid || !hold.valid) return;
    // How far the animation is trying to move the gun in the hand - logged on change only, so the
    // next log names the moves that carry it (and shows the hold is what is drawn instead).
    float d[3]; for(int i=0;i<3;++i) d[i]=local[i]-hold.local[i];
    float tr=0; for(int i=0;i<3;++i) for(int j=0;j<3;++j) tr+=relative->m[i][j]*hold.relative.m[i][j];
    const float deg=acosf((std::max)(-1.0f,(std::min)(1.0f,(tr-1.0f)*0.5f)))*57.2957795f;
    const float off=VecLength({d[0],d[1],d[2]});
    const bool overriding=off>3.0f || deg>8.0f;
    if(overriding!=g_combatWeaponHoldOverriding) {
        g_combatWeaponHoldOverriding=overriding;
        Log("[gun-hold] %s %s (move %u, speed %.0f): animation has the gun %.1f UU / %.0f deg from the learned hold",
            overriding?"holding":"animation agrees again for",hold.cls,(unsigned)move,spd<1e8f?spd:-1.0f,off,deg);
    }
    *relative=hold.relative;
    for(int i=0;i<3;++i) local[i]=hold.local[i];
}

static void CombatRedirectWeaponBone(uintptr_t mesh,uint32_t bones,int count)
{
    const int hand=CombatHoldingHand();
    const auto& ownership=hand==0?g_p13LeftState:g_p13RightState;
    if(!g_combatInteractionReady || count<=49 || !ownership.owned ||
        ownership.ownedPawn!=g_playerPawn || mesh!=g_probeMesh1p || !PistolCalibrationActive()) {
        g_weaponRedirectWhy="inactive";
        return;
    }
    // Without a trim the right-hand gun already follows RightHand; the tracked-gun system still
    // needs the redirect to apply weight, the two-hand lever, droop and recoil.
    if(hand==1 && !g_gunTracking && !g_gunPositionMm[1][0] && !g_gunPositionMm[1][1] && !g_gunPositionMm[1][2]) {
        g_weaponRedirectWhy="rh-no-trim";
        return;
    }
    uint32_t currentWeapon=0; uint8_t anim=0;
    if(!SafeU32(g_playerPawn+g_offWeapon,&currentWeapon) ||
        !SafeRead(g_playerPawn+g_offWeaponAnimState,&anim,1) ||
        !PistolAllowsHandControl(g_playerPawn,currentWeapon,anim)) {
        g_weaponRedirectWhy="anim-blocked";
        return;
    }
    UE3Matrix44 left{},right{},weapon{};
    if(!SafeRead(bones+19*sizeof(left),&left,sizeof(left)) ||
        !SafeRead(bones+48*sizeof(right),&right,sizeof(right)) ||
        !SafeRead(bones+49*sizeof(weapon),&weapon,sizeof(weapon))) return;
    Mat3 l{},r{},w{};
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) { l.m[i][j]=left.m[i][j]; r.m[i][j]=right.m[i][j]; w.m[i][j]=weapon.m[i][j]; }
    for(const auto* basis : {&l,&r}) for(int i=0;i<3;++i) {
        const float len=VecLength({basis->m[i][0],basis->m[i][1],basis->m[i][2]});
        if(!std::isfinite(len) || fabsf(len-1)>0.03f) return;
    }
    bool wValid=true;
    for(int i=0;i<3;++i) {
        const float len=VecLength({w.m[i][0],w.m[i][1],w.m[i][2]});
        if(!std::isfinite(len) || fabsf(len-1)>0.03f) wValid=false;
    }
    if(!wValid && !g_combatWeaponHoldValid) return;
    // Same mirrored rest-frame convention as the wrist solver. Derive both
    // calibration quaternions without the gun trim, which is already in LeftHand.
    const auto rest=[](const int c[3]) {
        const float half=3.14159265358979323846f/360.0f;
        return MultiplyQuaternion(MultiplyQuaternion({0,0,sinf(c[1]*half),cosf(c[1]*half)},
            {0,-sinf(c[0]*half),0,cosf(c[0]*half)}),{sinf(c[2]*half),0,0,cosf(c[2]*half)});
    };
    const auto ql=rest(g_wristCalibrationDeg[0]),qr=rest(g_wristCalibrationDeg[1]);
    const auto delta=MultiplyQuaternion({-ql.x,-ql.y,-ql.z,ql.w},qr);
    Mat3 adjust{};
    for(int i=0;i<3;++i) {
        MEVR_Vec3 axis{}; if(i==0) axis.x=1; else if(i==1) axis.y=1; else axis.z=1;
        const auto v=RotateByQuaternion(delta,axis);
        adjust.m[i][0]=v.x; adjust.m[i][1]=v.y; adjust.m[i][2]=v.z;
    }
    const Mat3 virtualRight=hand==0?Mat3Multiply(adjust,l):r;
    Mat3 relative=Mat3Multiply(w,Mat3Transpose(r));
    float offset[3]{},local[3]{};
    for(int j=0;j<3;++j) offset[j]=weapon.m[3][j]-right.m[3][j];
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) local[i]+=offset[j]*r.m[i][j];
    // Apply the learned weapon-in-hand hold BEFORE the 50 UU sanity check: during Slide(16) and
    // other carry animations the game's animated RightWeapon bone sits >50 UU away at Faith's hip,
    // which used to abort the redirect before the learned hold could snap the gun back to the hand.
    CombatHoldWeaponInHand(currentWeapon,&relative,local);
    if(!FiniteVec({local[0],local[1],local[2]}) || VecLength({local[0],local[1],local[2]})>50) return;
    const Mat3 orientation=Mat3Multiply(relative,virtualRight);
    for(int j=0;j<3;++j) {
        weapon.m[3][j]=(hand==0?left:right).m[3][j];
        for(int i=0;i<3;++i) { weapon.m[i][j]=orientation.m[i][j]; weapon.m[3][j]+=local[i]*virtualRight.m[i][j]; }
    }
    // Remove the right hand's authored rest rotation to obtain the controller's
    // forward/right/up axes. Position trim moves only the gun, not the hand IK.
    Mat3 restRight{};
    for(int i=0;i<3;++i) {
        MEVR_Vec3 axis{}; if(i==0)axis.x=1; else if(i==1)axis.y=1; else axis.z=1;
        const auto v=RotateByQuaternion(qr,axis);
        restRight.m[i][0]=v.x;restRight.m[i][1]=v.y;restRight.m[i][2]=v.z;
    }
    DualPublishOffHandRel(hand,relative,local,adjust,restRight);
    const Mat3 controller=Mat3Multiply(Mat3Transpose(restRight),virtualRight);
    for(int j=0;j<3;++j) for(int i=0;i<3;++i)
        weapon.m[3][j]+=g_gunPositionMm[hand][i]*(g_worldScale/1000.0f)*controller.m[i][j];
    GunPresent(mesh,bones,count,hand,&weapon);
    uint32_t equipped=0;
    if(SafeU32(g_playerPawn+g_offWeapon,&equipped) &&
        WriteRigBytes(bones+49*sizeof(weapon),&weapon,sizeof(weapon))) {
        g_combatLeftBoneWeapon=equipped; g_combatLeftBoneFrame=g_frames;
        g_weaponRedirectFrame=g_frames; g_weaponRedirectWhy="redirected";
    }
}

#include "dual_wield.inl"
