// Included by combat_interaction.inl. All UObject access stays on the game thread.
//
// ---- hand-reach pickup (2026-12-03) ----
// Replaces the gaze pickup. "I don't like the implementation, it's not performant and causes
// jitters": the old version ran, every frame a grip was held with no gun (every ledge grab), a
// loop over every known pickup calling state/ammo/inventory-slot/root-body UFunctions and a
// FastTrace per hand, plus a 10 Hz gaze pass doing the same for every candidate and a 2 s log
// with more traces. Now:
//   - Candidate positions are refreshed at kRefreshMs from plain field reads (render bounds or
//     actor location); no UFunction is called on that path.
//   - Each free hand picks the closest gun within reach of the grip (CombatReachScore - larger
//     guns can be taken anywhere along them). Only that one target per hand has its eligibility
//     asked of the game, at most every kEligibleMs.
//   - The squeeze takes that target after one final eligibility check and one line-of-sight
//     trace (head -> gun, so a hand through a wall cannot take a gun behind it).
//   - Catches run per frame only while a gripping free hand exists AND a pickup is actually
//     flying; still pickups cost nothing per frame.
// Every gun class can be taken, into the hand that took it (2026-12-04, "when i grab with left hand
// it ends up in right": two-handed guns used to be moved to the right hand; gun_tracking.inl holds
// any gun in either hand, the other hand taking the fore-end).
// Hand modes: 0 busy, 1 empty-handed (into the inventory), 2 the free hand of a pistol holder (a
// second pistol only, dual_wield.inl), 3 the free hand while the held gun is empty (the empty gun is
// dropped and the new one taken - with KeepEmptyGuns an empty gun otherwise blocks every pickup).
//
// Snappy (2026-12-03, "picking them up is delayed ... gotta be snappy but efficient"): which gun is
// under each hand is chosen EVERY frame from the cached positions - plain arithmetic, no game calls -
// while the positions themselves (field reads) refresh at kRefreshMs, since guns at rest do not move
// and flying ones are swept per frame. Reach is the gun's render box plus kCombatGrabGap, so a rifle
// is taken by the stock as readily as the grip. A gun still in its post-drop CoolDown can be taken
// (the cached "not yet" made squeezes fail for a second after a throw). The squeeze re-asks the game
// about that one gun, so a cached answer never decides it.
#include "combat_spatial_math.h"
static uintptr_t g_combatPickupOverrideManager=0;
static uint32_t g_combatPickupOverride=0;
static unsigned g_combatPickupOverrideHits=0;
static bool g_combatWatchingDrop=false;
static uint32_t g_combatLastThrownPickup=0; // the pickup DropFromEx just spawned (combat_body_hits.inl)
static uint32_t g_combatPickupType=0;
struct CombatPickupEntry {
    uint32_t object=0;
    MEVR_Vec3 position{},previous{};
    float radius=0,speed=0;          // UU, metres per second
    MEVR_Vec3 extent{};              // render-box half size, UU
    double sampled=0;
    double eligibleAt=0; bool eligible=false; int eligibleMode=0;
};
static CombatPickupEntry g_combatPickups[128]{};
static uint32_t g_combatPickupCursor=0,g_combatPickupWorld=0;
static uint32_t g_combatReachTarget[2]{};
static double g_combatNextScan=0,g_combatNextRefresh=0;
static bool g_combatCatching[2]{};
static bool g_combatAnyFlying=false;
static bool g_combatContextOk=false;          // the last refresh's CombatSpatialContext result
static uint32_t g_combatContextManager=0;
struct CombatSwap { int hand=-1; uint32_t target=0; double until=0; };
static CombatSwap g_combatSwap;                // mode 3: the empty gun is dropped, then this one taken
static SRWLOCK g_combatHighlightLock=SRWLOCK_INIT;
static MEVR_Vec3 g_combatHighlightPosition{};
static float g_combatHighlightRadius=0;
static double g_combatHighlightUntil=0;
static const char* g_combatPickupGate="idle";
static const char* g_combatPositionSource="actor";
struct CombatPickupBounds { MEVR_Vec3 origin,extent;float radius; };
static const double kCombatPickupRefreshMs=66.0, kCombatEligibleMs=400.0;
static void CombatPublishHighlight(bool visible,MEVR_Vec3 position={},float radius=0)
{
    AcquireSRWLockExclusive(&g_combatHighlightLock);
    g_combatHighlightPosition=position; g_combatHighlightRadius=radius;
    g_combatHighlightUntil=visible?NowMs()+250.0:0;
    ReleaseSRWLockExclusive(&g_combatHighlightLock);
}
static bool CombatReadHighlight(MEVR_Vec3* position,float* radius=nullptr)
{
    AcquireSRWLockShared(&g_combatHighlightLock);
    *position=g_combatHighlightPosition;
    if(radius) *radius=g_combatHighlightRadius;
    const double until=g_combatHighlightUntil;
    ReleaseSRWLockShared(&g_combatHighlightLock);
    return NowMs()<until;
}

static bool CombatSpatialValidate()
{
    bool ok=true;
    for(int i=CBasicFieldCount;i<CFieldCount;++i) if(g_combatFields[i].offset<0) {
        Log("[combat-spatial] missing field %s",g_combatFields[i].name); ok=false;
    }
    for(int i=CBasicFunctionCount;i<CFunctionCount;++i) if(!g_combatFunctions[i].fn) {
        Log("[combat-spatial] missing function %s",g_combatFunctions[i].name); ok=false;
    }
    struct Param{int fn;const char *name,*kind;uint32_t offset;};
    const Param params[]={
        {CAmmo,"ReturnValue","IntProperty",0},{CState,"ReturnValue","NameProperty",0},
        {CFastTrace,"TraceEnd","StructProperty",0},{CFastTrace,"TraceStart","StructProperty",12},
        {CFastTrace,"BoxExtent","StructProperty",24},{CFastTrace,"bTraceBullet","BoolProperty",36},
        {CFastTrace,"ReturnValue","BoolProperty",40},
        {CBlueBox,"Center","StructProperty",0},{CBlueBox,"Extent","StructProperty",12},
        {CBlueBox,"R","ByteProperty",24},{CBlueBox,"G","ByteProperty",25},{CBlueBox,"B","ByteProperty",26},
        {CBlueBox,"timeToLive","FloatProperty",28},
        {CFreeSlot,"WeaponClass","ClassProperty",0},{CFreeSlot,"ReturnValue","ByteProperty",4},
        {CSetPickupAmmo,"Count","IntProperty",0}, {CMeshPosition,"ReturnValue","StructProperty",0},
        {CRootBody,"ReturnValue","ObjectProperty",0}, {CBodyTransform,"ReturnValue","StructProperty",0}
    };
    for(const auto& p:params) ok=CombatParameter(g_combatFunctions[p.fn].fn,p.name,p.kind,p.offset)&&ok;
    ok=SafeU32(g_combatFunctions[CAmmo].fn+g_offOuter,&g_combatPickupType)&&ok;
    Log("[combat-spatial] hand-reach pickup and hand catches: %s",ok?"ready":"DISABLED: layout validation failed");
    return ok;
}

static void CombatCancelCatch(){g_combatCatching[0]=g_combatCatching[1]=false;}
static void CombatSpatialReset()
{
    memset(g_combatPickups,0,sizeof(g_combatPickups));g_combatPickupCursor=0;g_combatPickupWorld=0;
    g_combatReachTarget[0]=g_combatReachTarget[1]=0;g_combatNextScan=g_combatNextRefresh=0;
    g_combatAnyFlying=false;CombatCancelCatch();InterlockedExchange(&g_combatHandNearPickup,0);
    InterlockedExchange(&g_combatYPickupReady,0);
    g_combatContextOk=false;g_combatSwap=CombatSwap{};
}
static void CombatRegisterPickup(uint32_t object)
{
    if(!object) return;
    if(g_combatWatchingDrop) g_combatLastThrownPickup=object;
    for(const auto& p:g_combatPickups) if(p.object==object) return;
    for(auto& p:g_combatPickups) if(!p.object){p=CombatPickupEntry{};p.object=object;
        if(g_combatWatchingDrop)Log("[combat-spatial] registered thrown pickup %p",(void*)(uintptr_t)object);
        return;
    }
}
static void CombatSpatialAfterScript(uintptr_t object,uint32_t node,void* result)
{
    if(!g_combatSpatialReady) return;
    if(g_combatWatchingDrop && node==g_combatFunctions[CSetPickupAmmo].fn) CombatRegisterPickup((uint32_t)object);
    // Confined to our explicit pickup invocation. Normal Y retains its own lookup.
    if(object==g_combatPickupOverrideManager && node==g_combatFunctions[CFindPickup].fn && result){
        if(WriteRigBytes((uintptr_t)result,&g_combatPickupOverride,4))++g_combatPickupOverrideHits;
    }
}
// precise=false is the per-refresh path: field reads only (render bounds, else actor location).
// precise=true may also ask the physics body / component for its position (grab time only).
// allowFade: a pickup the game is fading out still flies and is drawn for about a second. An empty
// gun is faded ~90 ms after it leaves the hand (2026-12-04: a thrown empty SMG stopped being tracked
// for hits after 8 samples and went "straight through" the enemy), so thrown-hit tracking keeps it.
static bool CombatPickupAlive(uint32_t object,uint32_t world,MEVR_Vec3* position,float* radius=nullptr,bool precise=true,
                              MEVR_Vec3* extent=nullptr,bool allowFade=false)
{
    uint32_t cls=0,ownerWorld=0;bool deleted=true,hidden=true,fade=true;
    const bool alive=object && SafeU32(object+kUObjectClassOff,&cls) && cls==g_combatPickupType &&
        CombatReadField(object,CWorld,&ownerWorld,4) && ownerWorld==world &&
        CombatBoolField(object,CDeleted,&deleted)&&!deleted && CombatBoolField(object,CHidden,&hidden)&&!hidden &&
        CombatBoolField(object,CFade,&fade)&&(!fade||allowFade) &&
        SafeRead(object+g_offActorLocation,position,sizeof(*position))&&FiniteVec(*position);
    if(!alive){g_combatPickupGate="pickup class/world/deleted/hidden/fade";return false;}
    g_combatPositionSource="actor";
    if(radius) *radius=0.15f*g_worldScale;
    if(extent) *extent={0.05f*g_worldScale,0.05f*g_worldScale,0.05f*g_worldScale};
    // A physics-driven skeletal body can move inside an unchanged component
    // LocalToWorld. Query its actual root rigid body before using component origin.
    uint32_t mesh=0;MEVR_Vec3 physical{};
    if(CombatReadField(object,CPickMesh,&mesh,4)&&mesh){
        // A skeletal body's root/pivot need not be at the visible gun.
        // The renderer's small, finite world bounds provide its visible center.
        CombatPickupBounds bounds{};
        if(CombatReadField(mesh,CPickBounds,&bounds,sizeof(bounds))&&FiniteVec(bounds.origin)&&
            FiniteVec(bounds.extent)&&std::isfinite(bounds.radius)&&bounds.radius>0&&
            bounds.radius<g_worldScale&&bounds.extent.x>0&&bounds.extent.y>0&&bounds.extent.z>0&&
            bounds.extent.x<=bounds.radius&&bounds.extent.y<=bounds.radius&&bounds.extent.z<=bounds.radius){
            *position=bounds.origin;g_combatPositionSource="render bounds";
            if(radius) *radius=bounds.radius;
            if(extent){const float cap=0.6f*g_worldScale;
                *extent={(std::min)(bounds.extent.x,cap),(std::min)(bounds.extent.y,cap),(std::min)(bounds.extent.z,cap)};}
            return true;
        }
        if(!precise) return true;
        uint32_t body=0;alignas(16) float transform[16]{};
        if(CombatInvoke(mesh,CRootBody,&body)&&body&&LooksLikeRigObject(body,"RB_BodyInstance")&&
            CombatInvoke(body,CBodyTransform,transform)){
            physical={transform[12],transform[13],transform[14]};
            if(FiniteVec(physical)&&fabsf(transform[15]-1.0f)<0.01f){*position=physical;g_combatPositionSource="rigid body";return true;}
        }
        if(CombatInvoke(mesh,CMeshPosition,&physical)&&FiniteVec(physical)){*position=physical;g_combatPositionSource="component";}
    }
    return true;
}
// The pickup's weapon class name, and whether the gun system holds it in two hands.
static bool CombatPickupGunClass(uint32_t object,char* name,size_t size,bool* twoHanded)
{
    uint32_t cls=0;
    if(!CombatReadField(object,CPickupClass,&cls,4)||!ReadObjName(cls,name,size)) return false;
    const G::GunClass gc=G::Classify(name);
    if(gc==G::GunClass::None) return false;
    if(twoHanded) *twoHanded=G::Profile(gc).twoHanded;
    return true;
}
static bool CombatPickupEligible(uintptr_t pawn,uint32_t object,uint32_t manager,bool catching=false,bool swapping=false)
{
    uint32_t cls=0,state[2]{0xCDCDCDCD,0xCDCDCDCD};char name[96]{};int32_t ammo=0;bool allowed=false;
    g_combatPickupGate="pawn inventory disabled";
    // The mod's own after-drop hold-off (CombatTouchPickupTick) clears this flag to stop the game's
    // touch pickup, not the player's hands (2026-12-04 log: every squeeze and Y for 4 s after a drop
    // refused as "pawn inventory disabled", the gun under the hand). CombatPickSelected sets it again
    // around the game's pickup call.
    if(!CombatBoolField(pawn,CCanPickupInventory,&allowed)||(!allowed&&!g_touchCleared))return false;
    g_combatPickupGate=g_gunTracking?"not a gun":"not a supported pistol";
    if(!CombatReadField(object,CPickupClass,&cls,4)||!ReadObjName(cls,name,sizeof(name)))return false;
    // With GunTracking off only the two pistols the old system was verified with.
    if(g_gunTracking ? G::Classify(name)==G::GunClass::None :
        (strcmp(name,"TdWeapon_Pistol_Colt1911")&&strcmp(name,"TdWeapon_Pistol_Glock18c")))return false;
    g_combatPickupGate="state query failed";
    if(!CombatInvoke(object,CState,state)||!NameOf(state[0],name,sizeof(name)))return false;
    g_combatPickupGate="pickup state/cooldown";
    if(_stricmp(name,"Pickup")&&!(catching&&!_stricmp(name,"CoolDown")))return false;
    g_combatPickupGate="empty ammunition";
    if(!CombatInvoke(object,CAmmo,&ammo)||ammo<=0)return false;
    g_combatPickupGate="inventory slot occupied";
    struct Slot{uint32_t cls;uint8_t value;uint8_t pad[3];} slot{cls,0,{}};
    // Swapping: the slot is the empty gun's, which is dropped first.
    const bool ok=swapping||(CombatInvoke(manager,CFreeSlot,&slot)&&slot.value>0&&slot.value<=2);
    if(ok)g_combatPickupGate="eligible";
    return ok;
}
static bool CombatPickupVisible(uintptr_t pawn,MEVR_Vec3 start,MEVR_Vec3 end)
{
    struct Trace{MEVR_Vec3 end,start,extent;uint32_t bullet,result;} trace{end,start,{},0,0};
    const bool visible=CombatInvoke(pawn,CFastTrace,&trace)&&trace.result!=0;
    if(!visible)g_combatPickupGate="occluded";
    return visible;
}
// Line of sight to a gun on the floor: its box centre can sit at floor level, where the trace grazes
// the floor (2026-12-03: rifles under the hand refused as "occluded"), so a point just above it counts.
static bool CombatGunVisible(uintptr_t pawn,MEVR_Vec3 head,MEVR_Vec3 position,MEVR_Vec3 extent)
{
    if(CombatPickupVisible(pawn,head,position))return true;
    const MEVR_Vec3 above{position.x,position.y,position.z+extent.z+0.08f*g_worldScale};
    return CombatPickupVisible(pawn,head,above);
}
// The game's own throwaway (TdPawn.DropWeapon: Y with a gun in hand, or out of ammo with auto-drop):
// WeaponAnimState 4 while the 'throwaway' animation plays, the gun tossed at its ReleaseWeaponNotify,
// and at the animation's end a RemoveWeaponAfterDrop timer that tosses and destroys whatever gun the
// pawn holds THEN. 2026-12-04: a gun grabbed 0.3 s after the first was tossed went the same way.
// No pickup until that timer has passed: state 4 last seen + kThrowawayTailMs (the throwaway ran
// 1.07 s, of which 0.33 s after the toss).
static const double kThrowawayTailMs=700.0;
static double g_throwawaySeenAt=-1e9;
static void CombatThrowawayWatch(uintptr_t pawn)
{
    uint8_t anim=0;
    if(g_offWeaponAnimState<0||!SafeRead(pawn+g_offWeaponAnimState,&anim,1)||anim!=4)return;
    if(NowMs()-g_throwawaySeenAt>kThrowawayTailMs)
        Log("[combat-spatial] the game is throwing the held gun away (WeaponAnimState 4) - pickups wait for it to finish");
    g_throwawaySeenAt=NowMs();
}
static bool CombatThrowawayPending(){return NowMs()-g_throwawaySeenAt<kThrowawayTailMs;}
static bool CombatSpatialContext(uintptr_t pawn,uint32_t* manager,uint32_t* world,P13PoseSnapshot* pose,uintptr_t* move)
{
    uint8_t state=0;bool allowed=false;
    g_combatPickupGate="feature/tracking inactive";
    if(!g_combatSpatialReady||!g_pistolHands||!g_motionHands||!g_gripToGrip||g_xrState!=XR_SESSION_STATE_FOCUSED)return false;
    g_combatPickupGate="the game's throwaway is still running (it would take the new gun too)";
    if(CombatThrowawayPending())return false;
    g_combatPickupGate="normal Y/movement gate";
    if(!CombatCanUseY(pawn,&state,move)||!CombatBoolField(*move,CAllowPickup,&allowed)||!allowed)return false;
    g_combatPickupGate="inventory manager unavailable";
    if(!CombatReadField(pawn,CInvManager,manager,4)||!LooksLikeRigObject(*manager,"TdInventoryManager"))return false;
    g_combatPickupGate="world unavailable";
    if(!CombatReadField(pawn,CWorld,world,4))return false;
    g_combatPickupGate="head pose unavailable";
    if(!ReadP13PoseSnapshot(pose)||!pose->sampledHeadValid)return false;
    g_combatPickupGate="head pose stale";
    // Up to ~0.2 s old: a hand moves a few cm in that time, far less than the reach.
    if(pose->presentFrame>g_frames||g_frames-pose->presentFrame>20)return false;
    // Line of sight starts at the centre of the actual eye views, not the animation camera.
    ReadPickupView(pawn,&pose->sampledHead);
    g_combatPickupGate="ready";   // a later failure names itself; never a stale reason from this check
    return true;
}
static void CombatSeedNearby(uint32_t manager)
{
    // Native touching-actor lookup is fast and knows which level pickups are live.
    // The object-table walk remains a fallback for pickups beyond that cylinder.
    uint32_t nearby=0;
    if(CombatInvoke(manager,CFindPickup,&nearby)&&nearby)CombatRegisterPickup(nearby);
}
// One line per nearby candidate, only when a squeeze found nothing to take.
// Quiet unless a gun lies within 1.5 m of the hand, so ledge grabs do not fill the log.
static void CombatReportPickup(uintptr_t pawn,int hand,const P13PoseSnapshot& pose,uint32_t manager,int mode)
{
    const auto& hp=hand==0?pose.left:pose.right;
    unsigned logged=0;
    for(const auto& p:g_combatPickups){
        if(!p.object||logged>=3)continue;
        const MEVR_Vec3 d{p.position.x-hp.worldPosition.x,p.position.y-hp.worldPosition.y,p.position.z-hp.worldPosition.z};
        const float dist=VecLength(d)/g_worldScale;
        if(dist>1.5f)continue;
        if(!logged++)Log("[combat-spatial] %s squeeze took nothing%s, gate=%s",hand==0?"LEFT":"RIGHT",
            mode==2?" (second pistol)":"",g_combatPickupGate);
        char cls[64]="?";CombatPickupGunClass(p.object,cls,sizeof(cls),nullptr);
        const char* saved=g_combatPickupGate;
        const bool eligible=mode==2?DualPickupEligible(pawn,p.object):manager&&CombatPickupEligible(pawn,p.object,manager,true);
        Log("[pickup-check] %s %p %.2f m from the hand (reach %.2f m, radius %.2f m, %s): %s",cls,(void*)(uintptr_t)p.object,
            dist,CombatReachAllowance(p.radius/g_worldScale),p.radius/g_worldScale,g_combatPositionSource,
            eligible?"eligible":g_combatPickupGate);
        g_combatPickupGate=saved;
    }
    if(logged)return;
    // Nothing within 1.5 m: name the nearest tracked gun if it is within 4 m (a reach that fell short),
    // still quiet for ledge grabs far from any gun.
    float nearest=1e9f;const CombatPickupEntry* best=nullptr;
    for(const auto& p:g_combatPickups){
        if(!p.object)continue;
        const float d=VecLength({p.position.x-hp.worldPosition.x,p.position.y-hp.worldPosition.y,p.position.z-hp.worldPosition.z})/g_worldScale;
        if(d<nearest){nearest=d;best=&p;}
    }
    if(!best||nearest>4.0f)return;
    char cls[64]="?";CombatPickupGunClass(best->object,cls,sizeof(cls),nullptr);
    Log("[combat-spatial] %s squeeze took nothing: nearest tracked %s %p is %.2f m from the hand at (%.0f %.0f %.0f), hand at (%.0f %.0f %.0f), gate=%s",
        hand==0?"LEFT":"RIGHT",cls,(void*)(uintptr_t)best->object,nearest,best->position.x,best->position.y,best->position.z,
        hp.worldPosition.x,hp.worldPosition.y,hp.worldPosition.z,g_combatPickupGate);
}
static bool CombatPickSelected(uintptr_t pawn,int hand,uint32_t target,uint32_t manager,uint32_t world,bool catching=false)
{
    MEVR_Vec3 position{};
    if(!CombatPickupAlive(target,world,&position)||!CombatPickupEligible(pawn,target,manager,true)) return false;
    char cls[64]="?";CombatPickupGunClass(target,cls,sizeof(cls),nullptr);
    g_combatPendingPickupHand=hand;g_combatPendingPickupFrame=g_frames;
    g_combatPickupOverrideManager=manager;g_combatPickupOverride=target;g_combatPickupOverrideHits=0;
    if(g_touchCleared)CombatSetTouchPickup(pawn,true);   // in case the game's pickup checks it
    const bool invoked=CombatInvoke(manager,CPickup);
    if(g_touchCleared)CombatSetTouchPickup(pawn,false);
    g_combatPickupOverrideManager=0;g_combatPickupOverride=0;
    if(!invoked) g_combatPendingPickupHand=-1;
    g_combatReachTarget[0]=g_combatReachTarget[1]=0;CombatCancelCatch();CombatPublishHighlight(false);
    InterlockedExchange(&g_combatHandNearPickup,0);
    InterlockedExchange(&g_combatYPickupReady,0);
    if(invoked&&!g_standardControllerActive) HapticSend(hand,0.25f*g_hapticStrength,0.025f);
    if(invoked) InterlockedExchange(&g_combatYQuietUntil,(LONG)GetTickCount64()+800);
    uint32_t weapon=0;SafeU32(pawn+g_offWeapon,&weapon);
    Log("[combat-spatial] %s hand %s %s %p invoked=%d lookupOverrides=%u resultingWeapon=%p",hand==0?"LEFT":"RIGHT",
        catching?"caught":"took",cls,(void*)(uintptr_t)target,
        invoked?1:0,g_combatPickupOverrideHits,(void*)(uintptr_t)weapon);
    return invoked;
}
static void CombatScanPickupsRange(uint32_t world,uint32_t start,uint32_t end)
{
    uint32_t data=0,count=0;
    if(!SafeU32(g_gobjAddr,&data)||!SafeU32(g_gobjAddr+4,&count)||!count||count>2000000) return;
    if(end>count)end=count;
    uint32_t objects[1024]{};
    for(uint32_t cur=start;cur<end;){
        const uint32_t n=(std::min)(end-cur,(uint32_t)1024);
        if(!SafeRead(data+cur*4,objects,n*4))break;
        cur+=n;
        for(uint32_t i=0;i<n;++i){uint32_t cls=0;MEVR_Vec3 position{};
            if(objects[i]>0x10000&&SafeU32(objects[i]+kUObjectClassOff,&cls)&&cls==g_combatPickupType &&
                CombatPickupAlive(objects[i],world,&position,nullptr,false)) CombatRegisterPickup(objects[i]);
        }
    }
}
static void CombatScanPickups(uint32_t world)
{
    uint32_t data=0,count=0;
    if(!SafeU32(g_gobjAddr,&data)||!SafeU32(g_gobjAddr+4,&count)||!count||count>2000000) return;
    if(g_combatPickupCursor>=count)g_combatPickupCursor=0;
    const uint32_t n=(std::min)(count-g_combatPickupCursor,(uint32_t)8192);
    CombatScanPickupsRange(world,g_combatPickupCursor,g_combatPickupCursor+n);
    g_combatPickupCursor+=n;
}
static void CombatScanPickupsAll(uint32_t world)
{
    static double s_lastAll=0;
    const double now=NowMs();
    if(now-s_lastAll<250.0)return;
    s_lastAll=now;
    uint32_t data=0,count=0;
    if(!SafeU32(g_gobjAddr,&data)||!SafeU32(g_gobjAddr+4,&count)||!count||count>2000000) return;
    CombatScanPickupsRange(world,0,count);
    g_combatPickupCursor=0;
}
// Refresh positions (field reads only) and pick each free hand's reach target.
// Positions (field reads only), speeds and the flying flag. Every kRefreshMs, and on a squeeze.
static void CombatRefreshPositions(uint32_t world)
{
    const double now=NowMs();
    g_combatAnyFlying=false;
    for(int i=0;i<128;++i){
        auto& p=g_combatPickups[i];
        if(!p.object)continue;
        MEVR_Vec3 position{},extent{};float radius=0;
        if(!CombatPickupAlive(p.object,world,&position,&radius,false,&extent)){p=CombatPickupEntry{};continue;}
        if(p.sampled>0&&now>p.sampled){
            const float dt=(float)((now-p.sampled)*0.001);
            p.speed=VecLength({position.x-p.position.x,position.y-p.position.y,position.z-p.position.z})/g_worldScale/dt;
        }
        p.previous=p.sampled>0?p.position:position;p.position=position;p.radius=radius;p.extent=extent;p.sampled=now;
        if(p.speed>1.0f)g_combatAnyFlying=true;
    }
}
// Which gun is under each hand: arithmetic on the cached positions, every frame. The game is asked
// about eligibility only for a hand's target, when it changes, every kEligibleMs, or (force) now.
static void CombatSelectReach(uintptr_t pawn,uint32_t manager,const P13PoseSnapshot& pose,const int mode[2],int force=-1)
{
    const double now=NowMs();
    float best[2]={9,9};uint32_t target[2]{};int index[2]={-1,-1};
    const float inv=1.0f/g_worldScale;
    for(int i=0;i<128;++i){
        const auto& p=g_combatPickups[i];
        if(!p.object||p.sampled<=0)continue;
        for(int h=0;h<2;++h){
            const auto& hp=h==0?pose.left:pose.right;
            if(!mode[h]||!hp.worldValid)continue;
            const float dx=(hp.worldPosition.x-p.position.x)*inv,dy=(hp.worldPosition.y-p.position.y)*inv,
                        dz=(hp.worldPosition.z-p.position.z)*inv;
            const float score=CombatGrabScore(CombatBoxGap(dx,dy,dz,p.extent.x*inv,p.extent.y*inv,p.extent.z*inv),
                                              sqrtf(dx*dx+dy*dy+dz*dz));
            if(score<0||score>=best[h])continue;
            best[h]=score;target[h]=p.object;index[h]=i;
        }
    }
    LONG inReach=0;
    for(int h=0;h<2;++h){
        if(index[h]>=0){
            auto& p=g_combatPickups[index[h]];
            if(h==force||p.object!=g_combatReachTarget[h]||now-p.eligibleAt>=kCombatEligibleMs||p.eligibleMode!=mode[h]){
                p.eligible=mode[h]==2?DualPickupEligible(pawn,p.object):CombatPickupEligible(pawn,p.object,manager,true,mode[h]==3);
                p.eligibleAt=now;p.eligibleMode=mode[h];
            }
            if(!p.eligible)target[h]=0;
        }
        if(target[h]&&target[h]!=g_combatReachTarget[h]&&!g_standardControllerActive)
            HapticSend(h,0.10f*g_hapticStrength,0.012f);   // a tick as the hand comes onto a gun
        g_combatReachTarget[h]=target[h];
        if(target[h])inReach|=1L<<h;
    }
    InterlockedExchange(&g_combatHandNearPickup,inReach);
    // Highlight the gun under whichever hand is closest to one.
    int show=-1;
    for(int h=0;h<2;++h) if(target[h]&&index[h]>=0&&index[h]<128&&(show<0||best[h]<best[show]))show=h;
    const int shown=show>=0?index[show]:-1;
    if(shown>=0&&shown<128)CombatPublishHighlight(true,g_combatPickups[shown].position,g_combatPickups[shown].radius);
    else CombatPublishHighlight(false);
}
static void CombatRefreshReach(uintptr_t pawn,uint32_t manager,uint32_t world,const P13PoseSnapshot& pose,const int mode[2],
                               int force=-1)
{
    CombatRefreshPositions(world);
    CombatSelectReach(pawn,manager,pose,mode,force);
}
static int CombatHandMode(uintptr_t pawn,uint32_t weapon,int hand)
{
    if(!weapon)return 1;
    if(DualCanTake(pawn,weapon,hand))return 2;
    // The free hand of an empty gun (not one on its fore-end or holding a second pistol).
    int32_t ammo=1;
    if(hand!=CombatHoldingHand()&&DualWieldHand()<0&&!(InterlockedCompareExchange(&g_gunGripMask,0,0)&(1L<<hand))&&
        g_gunAmmoOff>=0&&SafeRead(weapon+g_gunAmmoOff,&ammo,sizeof(ammo))&&ammo==0)return 3;
    return 0;
}
static void CombatTryPickup(uintptr_t pawn,int hand,uintptr_t)
{
    uint32_t weapon=0;SafeU32(pawn+g_offWeapon,&weapon);
    const int handMode=CombatHandMode(pawn,weapon,hand);
    if(!handMode)return;
    if(CombatJustDropped(hand)){
        Log("[combat-spatial] %s squeeze ignored: that hand let go of a gun %.0f ms ago",hand==0?"LEFT":"RIGHT",
            NowMs()-g_combatGripDropAt);
        return;
    }
    uint32_t manager=0,world=0;P13PoseSnapshot pose{};uintptr_t move=0;
    if(!CombatSpatialContext(pawn,&manager,&world,&pose,&move)){
        static double lastLog=0;
        if(NowMs()-lastLog>1000.0){lastLog=NowMs();
            Log("[combat-spatial] %s squeeze: pickup unavailable (%s)",hand==0?"LEFT":"RIGHT",g_combatPickupGate);}
        return;
    }
    CombatSeedNearby(manager);
    // Fresh positions and a fresh eligibility answer for this hand: a cached one never decides it.
    const int mode[2]={hand==0?handMode:0,hand==1?handMode:0};
    CombatRefreshReach(pawn,manager,world,pose,mode,hand);
    if(!g_combatReachTarget[hand]){
        // Catch brand-new enemy drops immediately instead of waiting for the background cursor.
        CombatScanPickupsAll(world);
        CombatRefreshReach(pawn,manager,world,pose,mode,hand);
    }
    const uint32_t target=g_combatReachTarget[hand];
    if(!target&&!strcmp(g_combatPickupGate,"ready"))g_combatPickupGate="no gun under the hand";
    MEVR_Vec3 position{},extent{};
    if(target&&CombatPickupAlive(target,world,&position,nullptr,false,&extent)&&
        CombatGunVisible(pawn,pose.sampledHead.position,position,extent)){
        if(handMode==2){if(DualTryTake(pawn,hand,target,manager,world))return;}
        else if(handMode==3){
            // Drop the empty gun where it is, then take the new one as soon as the slot is free.
            g_combatRelease=CombatRequest{};
            CombatTryDrop(pawn,weapon);
            if(g_combatDropWhy){Log("[combat-spatial] %s hand: could not drop the empty gun to swap (%s)",
                hand==0?"LEFT":"RIGHT",g_combatDropWhy);return;}
            g_combatSwap={hand,target,NowMs()+750.0};
            uint32_t now=0;
            if(SafeU32(pawn+g_offWeapon,&now)&&!now&&CombatPickSelected(pawn,hand,target,manager,world))g_combatSwap=CombatSwap{};
            else Log("[combat-spatial] %s hand swapping the empty gun for %p - taking it once it is dropped",
                hand==0?"LEFT":"RIGHT",(void*)(uintptr_t)target);
            return;
        }
        else if(CombatPickSelected(pawn,hand,target,manager,world))return;
    }
    CombatReportPickup(pawn,hand,pose,manager,handMode);
}
// ---- Y with empty hands (2026-12-04: "i couldnt hit y to pick up weapons") ----
// Y still goes to the game first: its own disarm, or its own pickup. The game's pickup only looks a
// short way in front of the pawn, while in VR a dropped or thrown gun lands anywhere around the
// player. So if, kYPickupWaitMs after the press, the player still holds nothing and no move has
// started, the mod takes the nearest gun lying within kYPickupReachM of the body (horizontally) that
// the game would hand over and the eyes can see, into the hand nearer to it.
static const LONG  kYPickupWaitMs=150;
static const float kYPickupReachM=1.6f;
static void CombatYPickupTick(uintptr_t pawn,uint32_t weapon)
{
    static uint32_t prevWeapon=0;
    const bool hadWeapon=prevWeapon!=0;
    prevWeapon=weapon;
    const bool immediate=InterlockedExchange(&g_combatYPickupImmediate,0)!=0;
    if(!immediate){
        const LONG at=InterlockedCompareExchange(&g_combatYPickupAt,0,0);
        if(!at)return;
        const LONG age=(LONG)GetTickCount64()-at;
        if(!weapon&&age>=0&&age<kYPickupWaitMs)return;
        InterlockedCompareExchange(&g_combatYPickupAt,0,at);
        if(weapon&&age>=0&&age<=1000){
            if(hadWeapon)Log("[combat-spatial] Y with a gun in hand went to the game: it throws the gun away");
            else InterlockedExchange(&g_combatYQuietUntil,(LONG)GetTickCount64()+800);
        }
        if(weapon||age>1000||!g_combatSpatialReady)return;   // armed (Y is the game's), or a stale press
    } else if(weapon||!g_combatSpatialReady)return;
    uint32_t manager=0,world=0;P13PoseSnapshot pose{};uintptr_t move=0;
    if(!CombatSpatialContext(pawn,&manager,&world,&pose,&move)){
        Log("[combat-spatial] Y pickup: unavailable (%s)",g_combatPickupGate);return;
    }
    MEVR_Vec3 body{};
    if(!SafeRead(pawn+g_offActorLocation,&body,sizeof(body))||!FiniteVec(body))return;
    CombatSeedNearby(manager);
    CombatScanPickupsAll(world);
    CombatRefreshPositions(world);
    const float inv=1.0f/g_worldScale;
    int order[128];float dist[128]{};int n=0;
    for(int i=0;i<128;++i){
        const auto& p=g_combatPickups[i];
        if(!p.object||p.sampled<=0)continue;
        const float dx=(p.position.x-body.x)*inv,dy=(p.position.y-body.y)*inv,dz=(p.position.z-body.z)*inv;
        const float horizontal=sqrtf(dx*dx+dy*dy);
        if(horizontal>kYPickupReachM||fabsf(dz)>1.5f)continue;
        dist[i]=horizontal;order[n++]=i;
    }
    std::sort(order,order+n,[&](int a,int b){return dist[a]<dist[b];});
    const char* firstWhy=nullptr;char firstCls[64]="";float firstDist=0;
    for(int k=0;k<n;++k){
        const uint32_t object=g_combatPickups[order[k]].object;
        MEVR_Vec3 position{},extent{};
        const bool ok=CombatPickupEligible(pawn,object,manager,true)&&
            CombatPickupAlive(object,world,&position,nullptr,false,&extent)&&
            CombatGunVisible(pawn,pose.sampledHead.position,position,extent);
        char cls[64]="?";CombatPickupGunClass(object,cls,sizeof(cls),nullptr);
        if(!ok){if(!firstWhy){firstWhy=g_combatPickupGate;strcpy_s(firstCls,cls);firstDist=dist[order[k]];}continue;}
        // Put Y-picked guns in the player's configured default hand (right by default).
        const int hand=g_defaultGunHand==0?0:1;
        Log("[combat-spatial] Y pickup: %s %p %.2f m from the player -> %s hand",
            cls,(void*)(uintptr_t)object,dist[order[k]],hand==0?"LEFT":"RIGHT");
        CombatPickSelected(pawn,hand,object,manager,world);
        return;
    }
    if(firstWhy)Log("[combat-spatial] Y pickup: nothing taken - nearest %s %.2f m from the player: %s (%d within %.1f m)",
        firstCls,firstDist,firstWhy,n,kYPickupReachM);
    else {
        // The nearest tracked gun at any distance, to tell "too far" from "not tracked".
        float nearest=1e9f;char cls[64]="none";MEVR_Vec3 pos{};
        for(const auto& p:g_combatPickups){
            if(!p.object||p.sampled<=0)continue;
            const float d=VecLength({p.position.x-body.x,p.position.y-body.y,p.position.z-body.z})*inv;
            if(d<nearest){nearest=d;pos=p.position;CombatPickupGunClass(p.object,cls,sizeof(cls),nullptr);}
        }
        if(nearest<1e8f)Log("[combat-spatial] Y pickup: no gun within %.1f m of the player - nearest tracked %s %.1f m away at (%.0f %.0f %.0f), player at (%.0f %.0f %.0f)",
            kYPickupReachM,cls,nearest,pos.x,pos.y,pos.z,body.x,body.y,body.z);
        else Log("[combat-spatial] Y pickup: no gun within %.1f m of the player - no gun tracked at all",kYPickupReachM);
    }
}
static void CombatBeginCatch(int hand){if(g_combatSpatialReady&&hand>=0&&hand<=1)g_combatCatching[hand]=true;}
static void CombatUpdatePickupDebug(uintptr_t pawn,uint32_t weapon)
{
    static double next=0;
    if(!g_pickupDebug||NowMs()<next)return;next=NowMs()+100;
    PickupDebugSnapshot debug{};debug.until=NowMs()+350;
    P13PoseSnapshot pose{};ReadP13PoseSnapshot(&pose);
    debug.headValid=ReadPickupView(pawn,&pose.sampledHead);
    debug.head=pose.sampledHead;
    const bool fresh=pose.presentFrame<=g_frames&&g_frames-pose.presentFrame<=3;
    debug.hand[0]=pose.left.worldPosition;debug.hand[1]=pose.right.worldPosition;
    debug.handValid[0]=fresh&&pose.left.worldValid;debug.handValid[1]=fresh&&pose.right.worldValid;
    _snprintf_s(debug.status,sizeof(debug.status),_TRUNCATE,"%s",weapon?"ARMED":g_combatPickupGate);
    for(const auto& p:g_combatPickups){
        if(!p.object||debug.count>=8)continue;
        const bool target=p.object==g_combatReachTarget[0]||p.object==g_combatReachTarget[1];
        debug.targets[debug.count++]={p.position,target?D3DCOLOR_XRGB(20,120,255):p.speed>1.0f?D3DCOLOR_XRGB(255,230,20):D3DCOLOR_XRGB(255,80,30)};
    }
    _snprintf_s(debug.detail,sizeof(debug.detail),_TRUNCATE,"N=%u  TARGET L %p R %p",debug.count,
        (void*)(uintptr_t)g_combatReachTarget[0],(void*)(uintptr_t)g_combatReachTarget[1]);
    PublishPickupDebug(debug);
}
static void CombatUpdateYPickupReady(uintptr_t pawn,uint32_t weapon)
{
    if(!g_combatSpatialReady||weapon||!g_combatContextOk){InterlockedExchange(&g_combatYPickupReady,0);return;}
    MEVR_Vec3 body{};
    if(!SafeRead(pawn+g_offActorLocation,&body,sizeof(body))||!FiniteVec(body)){InterlockedExchange(&g_combatYPickupReady,0);return;}
    const float inv=1.0f/g_worldScale;
    LONG ready=0;
    for(const auto& p:g_combatPickups){
        if(!p.object||p.sampled<=0)continue;
        const float dx=(p.position.x-body.x)*inv,dy=(p.position.y-body.y)*inv,dz=(p.position.z-body.z)*inv;
        if(sqrtf(dx*dx+dy*dy)<=kYPickupReachM&&fabsf(dz)<=1.5f){ready=1;break;}
    }
    InterlockedExchange(&g_combatYPickupReady,ready);
}
static void CombatSpatialTick(uintptr_t pawn,uint32_t weapon)
{
    CombatUpdatePickupDebug(pawn,weapon);
    const int held=(int)InterlockedCompareExchange(&g_combatHeldMask,0,0);
    int mode[2];
    for(int h=0;h<2;++h){
        mode[h]=CombatHandMode(pawn,weapon,h);
        if(!(held&(1<<h))||!(held&(4<<h)))g_combatCatching[h]=false;   // catching = grip held since it closed
    }
    if(!g_combatSpatialReady||(!mode[0]&&!mode[1])){
        if(g_combatReachTarget[0]||g_combatReachTarget[1]){
            g_combatReachTarget[0]=g_combatReachTarget[1]=0;InterlockedExchange(&g_combatHandNearPickup,0);
        }
        InterlockedExchange(&g_combatYPickupReady,0);
        CombatCancelCatch();CombatPublishHighlight(false);return;
    }
    const double now=NowMs();
    // Finish a swap: the empty gun has left the inventory, take the new one.
    if(g_combatSwap.target){
        uint32_t manager=0,world=0;
        if(now>g_combatSwap.until){
            Log("[combat-spatial] swap for %p abandoned: the empty gun did not leave the inventory",(void*)(uintptr_t)g_combatSwap.target);
            g_combatSwap=CombatSwap{};
        } else if(!weapon&&CombatReadField(pawn,CInvManager,&manager,4)&&CombatReadField(pawn,CWorld,&world,4)){
            const CombatSwap swap=g_combatSwap;g_combatSwap=CombatSwap{};
            if(!CombatPickSelected(pawn,swap.hand,swap.target,manager,world))
                Log("[combat-spatial] swap for %p failed after the drop (%s)",(void*)(uintptr_t)swap.target,g_combatPickupGate);
            return;
        }
    }
    // Catches go into the inventory, so only an empty-handed player catches.
    const bool catching=!weapon&&(g_combatCatching[0]||g_combatCatching[1]);
    const bool catchFrame=catching&&g_combatAnyFlying;
    if(now<g_combatNextRefresh&&!catchFrame){
        // Between refreshes: re-pick the gun under each hand from cached positions (no game calls
        // unless a hand comes onto a new gun), so the highlight, rumble and in-reach bit follow the
        // hand frame by frame.
        P13PoseSnapshot pose{};
        if(g_combatContextOk&&ReadP13PoseSnapshot(&pose))CombatSelectReach(pawn,g_combatContextManager,pose,mode);
        return;
    }
    uint32_t manager=0,world=0;P13PoseSnapshot pose{};uintptr_t move=0;
    g_combatContextOk=CombatSpatialContext(pawn,&manager,&world,&pose,&move);
    g_combatContextManager=manager;
    if(!g_combatContextOk){
        g_combatReachTarget[0]=g_combatReachTarget[1]=0;InterlockedExchange(&g_combatHandNearPickup,0);
        InterlockedExchange(&g_combatYPickupReady,0);
        CombatPublishHighlight(false);g_combatNextRefresh=now+kCombatPickupRefreshMs;return;
    }
    if(world!=g_combatPickupWorld){CombatSpatialReset();g_combatPickupWorld=world;}
    if(catchFrame){
        // Only pickups in flight, and only their positions, every frame: a toss crosses the hand
        // between refreshes, so the test is against the path since the last sample.
        for(auto& p:g_combatPickups){
            if(!p.object||p.speed<=1.0f)continue;
            MEVR_Vec3 position{};
            if(!CombatPickupAlive(p.object,world,&position,nullptr,false))continue;
            const float a[3]={p.position.x,p.position.y,p.position.z},b[3]={position.x,position.y,position.z};
            for(int h=0;h<2;++h){
                const auto& hp=h==0?pose.left:pose.right;
                if(mode[h]!=1||!g_combatCatching[h]||!hp.worldValid||CombatJustDropped(h))continue;
                const float point[3]={hp.worldPosition.x,hp.worldPosition.y,hp.worldPosition.z};
                if(CombatSegmentDistanceSquared(point,a,b)>0.25f*0.25f*g_worldScale*g_worldScale)continue;
                if(CombatPickupVisible(pawn,hp.worldPosition,position)&&CombatPickSelected(pawn,h,p.object,manager,world,true))return;
            }
        }
        if(now<g_combatNextRefresh)return;
    }
    g_combatNextRefresh=now+kCombatPickupRefreshMs;
    if(now>=g_combatNextScan){CombatSeedNearby(manager);CombatScanPickups(world);g_combatNextScan=now+50;}
    CombatRefreshReach(pawn,manager,world,pose,mode);
    CombatUpdateYPickupReady(pawn,weapon);
}
