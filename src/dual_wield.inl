// Included at the end of combat_interaction.inl. Everything here runs on the game thread except
// DualWieldHand() (d3d9.cpp), which the pad thread reads.
//
// ---- dual-wield pistols (2026-12-03) ----
// "i want the ability to dual wield pistols". The game's inventory holds one light weapon
// (TdInventoryManager: slot 1 light, slot 2 heavy), so the second pistol is a real TdWeapon spawned
// outside it, owned and instigated by the player:
//   - taking: holding a pistol, squeeze the other hand on a pistol lying within reach
//     (combat_spatial.inl, hand mode 2). The pickup is destroyed - DroppedPickup.Destroyed also
//     destroys the weapon object it carried - and a fresh weapon of its class gets its ammunition.
//   - holding: the game attaches it like any weapon (AttachWeaponComponentsToPlayer: shadow parent,
//     light environment, muzzle flash), then its first-person mesh is moved from WeaponSocket to the
//     off hand's bone, at the place the redirect would put a gun in that hand
//     (DualPublishOffHandRel). From then on the engine carries it with the tracked hand; nothing
//     runs per frame for it.
//   - firing: that hand's trigger. FireAmmunition runs on the second pistol with TdPawn.MyWeapon
//     pointed at it for that one synchronous call - the pawn routes WeaponFired (flash, shell,
//     sound) through MyWeapon - and the muzzle/aim hooks (combat.inl) use its muzzle socket.
//   - dropping: let go of its grip. DropFromEx throws it like the main gun, with the hand's velocity.
//   - the main gun leaving (dropped, disarmed) promotes the second pistol: it is dropped in place and
//     the same hand takes it into the inventory at once.
struct DualOffRel { Mat3 rot{}; float t[3]{}; int offHand=-1; long frame=-1000; };
static DualOffRel g_dualOffRel;
struct DualState {
    uintptr_t pawn=0; uint32_t weapon=0,cls=0,world=0; int hand=-1; char name[64]{};
    double nextFire=0,flashOffAt=0,nextAttachCheck=0,promoteSince=0;
    Mat3 attachedRot{}; float attachedT[3]{}; bool emptyLogged=false; unsigned shots=0;
};
static DualState g_dual;
static uintptr_t g_dualFiringWeapon=0;   // set only for the duration of the second pistol's fire call
static bool g_dualReady=false;
static int32_t g_dualNameLeftHand=-1,g_dualNameRightHand=-1,g_dualNameWeaponSocket=-1,g_dualNameRightWeapon=-1;

// Background thread (CombatMetadataThread): FName indices for the bones and socket used below.
static void DualWieldMetadata()
{
    uint32_t data=0,count=0;
    if(!g_gnamesAddr||!SafeU32(g_gnamesAddr,&data)||!SafeU32(g_gnamesAddr+4,&count)||!count||count>4000000)return;
    struct Want{const char* text;int32_t* out;} want[]={{"LeftHand",&g_dualNameLeftHand},
        {"RightHand",&g_dualNameRightHand},{"WeaponSocket",&g_dualNameWeaponSocket},{"RightWeapon",&g_dualNameRightWeapon}};
    char name[32];
    for(uint32_t i=0;i<count;++i){
        if(!NameOf(i,name,sizeof(name)))continue;
        for(auto& w:want) if(*w.out<0&&!_stricmp(name,w.text)) *w.out=(int32_t)i;
    }
}

static bool DualWieldValidate()
{
    bool ok=g_combatInteractionReady&&g_combatSpatialReady&&g_gunAmmoOff>=0&&g_offMesh1p>0&&
        g_combatMesh1p>=0&&g_combatMuzzleName>=0&&g_combatFields[CPickupInstigator].offset>=0&&g_offWeapon>=0;
    for(int i=CMyWeapon;i<CAutoDrop;++i) if(g_combatFields[i].offset<0){
        Log("[dual] missing field %s::%s",g_combatFields[i].owner,g_combatFields[i].name);ok=false;
    }
    for(int i=CSpawn;i<CPlaySound;++i) if(!g_combatFunctions[i].fn){
        Log("[dual] missing function %s::%s",g_combatFunctions[i].owner,g_combatFunctions[i].name);ok=false;
    }
    if(g_dualNameLeftHand<0||g_dualNameRightHand<0||g_dualNameWeaponSocket<0||g_dualNameRightWeapon<0){
        Log("[dual] missing names: LeftHand %d RightHand %d WeaponSocket %d RightWeapon %d",g_dualNameLeftHand,
            g_dualNameRightHand,g_dualNameWeaponSocket,g_dualNameRightWeapon);ok=false;
    }
    if(ok){
        struct Param{int fn;const char *name,*kind;uint32_t offset;};
        const Param params[]={
            {CSpawn,"SpawnClass","ClassProperty",0},{CSpawn,"SpawnOwner","ObjectProperty",4},
            {CSpawn,"SpawnTag","NameProperty",8},{CSpawn,"SpawnLocation","StructProperty",16},
            {CSpawn,"SpawnRotation","StructProperty",28},{CSpawn,"ActorTemplate","ObjectProperty",40},
            {CSpawn,"bNoCollisionFail","BoolProperty",44},{CSpawn,"ReturnValue","ObjectProperty",48},
            {CPickedUpBy,"P","ObjectProperty",0},{CAttachToPlayer,"bIsFirstPerson","BoolProperty",0},
            {CAttachComponent,"BoneName","NameProperty",4},{CAttachComponent,"RelativeLocation","StructProperty",12},
            {CAttachComponent,"RelativeRotation","StructProperty",24},{CAttachComponent,"RelativeScale","StructProperty",36},
            {CGetSocket,"InSocketName","NameProperty",0},{CGetSocket,"ReturnValue","ObjectProperty",8}
        };
        for(const auto& p:params) ok=CombatParameter(g_combatFunctions[p.fn].fn,p.name,p.kind,p.offset)&&ok;
        // A component-typed parameter: UE3 declares these as ComponentProperty.
        ok=CombatParameter(g_combatFunctions[CAttachComponent].fn,"Component","ComponentProperty",0)&&ok;
        ok=CombatParameter(g_combatFunctions[CDetachComponent].fn,"Component","ComponentProperty",0)&&ok;
    }
    Log("[dual] second pistol in the off hand: %s",ok?"ready":"DISABLED: metadata/ABI validation failed");
    return ok;
}

// UE3 FRotationMatrix (rows are the X/Y/Z axes, row-vector convention) and FMatrix::Rotator().
static Mat3 DualRotatorToMat3(const int32_t r[3])
{
    const float k=3.14159265358979323846f/32768.0f;
    const float sp=sinf(r[0]*k),cp=cosf(r[0]*k),sy=sinf(r[1]*k),cy=cosf(r[1]*k),sr=sinf(r[2]*k),cr=cosf(r[2]*k);
    Mat3 m{};
    m.m[0][0]=cp*cy; m.m[0][1]=cp*sy; m.m[0][2]=sp;
    m.m[1][0]=sr*sp*cy-cr*sy; m.m[1][1]=sr*sp*sy+cr*cy; m.m[1][2]=-sr*cp;
    m.m[2][0]=-(cr*sp*cy+sr*sy); m.m[2][1]=cy*sr-cr*sp*sy; m.m[2][2]=cr*cp;
    return m;
}
static void DualMat3ToRotator(const Mat3& m,int32_t out[3])
{
    const float k=32768.0f/3.14159265358979323846f;
    const float* x=m.m[0];const float* y=m.m[1];const float* z=m.m[2];
    out[0]=(int32_t)lroundf(atan2f(x[2],sqrtf(x[0]*x[0]+x[1]*x[1]))*k);
    out[1]=(int32_t)lroundf(atan2f(x[1],x[0])*k);
    out[2]=0;
    const Mat3 noRoll=DualRotatorToMat3(out);
    const float* sy=noRoll.m[1];
    out[2]=(int32_t)lroundf(atan2f(z[0]*sy[0]+z[1]*sy[1]+z[2]*sy[2],y[0]*sy[0]+y[1]*sy[1]+y[2]*sy[2])*k);
}

// CombatRedirectWeaponBone, every redirected frame: where a gun sits relative to the OTHER hand's
// bone, using the same hold, calibration delta and position trim the redirect applies to a gun in
// that hand (left: virtual right hand = adjust * LeftHand; right: RightHand itself).
static void DualPublishOffHandRel(int hand,const Mat3& relative,const float local[3],const Mat3& adjust,const Mat3& restRight)
{
    const int off=1-hand;
    if(off<0||off>1)return;
    const float s=g_worldScale/1000.0f;
    const float trim[3]={g_gunPositionMm[off][0]*s,g_gunPositionMm[off][1]*s,g_gunPositionMm[off][2]*s};
    DualOffRel rel{};
    if(off==0){
        rel.rot=Mat3Multiply(relative,adjust);
        const Mat3 controller=Mat3Multiply(Mat3Transpose(restRight),adjust);
        for(int j=0;j<3;++j)for(int i=0;i<3;++i)rel.t[j]+=local[i]*adjust.m[i][j]+trim[i]*controller.m[i][j];
    }else{
        rel.rot=relative;
        const Mat3 controller=Mat3Transpose(restRight);
        for(int j=0;j<3;++j){rel.t[j]=local[j];for(int i=0;i<3;++i)rel.t[j]+=trim[i]*controller.m[i][j];}
    }
    if(!FiniteVec({rel.t[0],rel.t[1],rel.t[2]}))return;
    rel.offHand=off;rel.frame=g_frames;
    g_dualOffRel=rel;
}

static bool DualIsOneHandedGun(G::GunClass c)
{
    return c==G::GunClass::Pistol || c==G::GunClass::Smg;
}
static bool DualIsPistolClass(uint32_t cls,char* name,size_t size)
{
    return cls&&ReadObjName(cls,name,size)&&DualIsOneHandedGun(G::Classify(name));
}
static void DualForget(const char* why)
{
    if(g_dual.weapon)Log("[dual] second pistol %p forgotten: %s",(void*)(uintptr_t)g_dual.weapon,why);
    g_dual=DualState{};
    InterlockedExchange(&g_dualHand,-1);
}
static bool DualCanTake(uintptr_t pawn,uint32_t primary,int hand)
{
    if(!g_dualReady||!g_dualWield||g_dual.weapon||!primary||pawn!=g_playerPawn||hand<0||hand>1||
        hand==CombatHoldingHand()||!PistolCalibrationActive())return false;
    return DualIsOneHandedGun(GunClassOf(primary));
}
// The same game checks as an inventory pickup, minus the free slot (the gun never enters it).
static bool DualPickupEligible(uintptr_t pawn,uint32_t object)
{
    uint32_t cls=0,state[2]{0xCDCDCDCD,0xCDCDCDCD};char name[96]{};int32_t ammo=0;bool allowed=false;
    g_combatPickupGate="pawn inventory disabled";
    // Cleared by the mod's own after-drop hold-off: that is for the game's touch pickup, not the hands.
    if(!CombatBoolField(pawn,CCanPickupInventory,&allowed)||(!allowed&&!g_touchCleared))return false;
    g_combatPickupGate="not a pistol (second gun)";
    if(!CombatReadField(object,CPickupClass,&cls,4)||!DualIsPistolClass(cls,name,sizeof(name)))return false;
    g_combatPickupGate="state query failed";
    if(!CombatInvoke(object,CState,state)||!NameOf(state[0],name,sizeof(name)))return false;
    g_combatPickupGate="pickup state/cooldown";
    if(_stricmp(name,"Pickup"))return false;
    g_combatPickupGate="empty ammunition";
    if(!CombatInvoke(object,CAmmo,&ammo)||ammo<=0)return false;
    g_combatPickupGate="eligible";
    return true;
}

// Move the second pistol's first-person mesh from WeaponSocket to the hand bone.
static bool DualAttach(uintptr_t pawn,const char** why)
{
    *why="no fresh off-hand hold from the redirect";
    if(g_dualOffRel.offHand!=g_dual.hand||g_frames-g_dualOffRel.frame>30)return false;
    uint32_t pawnMesh=0,gunMesh=0;
    *why="meshes";
    if(!SafeU32(pawn+g_offMesh1p,&pawnMesh)||!LooksLikeRigObject(pawnMesh,"TdSkeletalMeshComponent")||
        !SafeU32(g_dual.weapon+g_combatMesh1p,&gunMesh)||!LooksLikeRigObject(gunMesh,"TdSkeletalMeshComponent"))return false;
    // The main gun hangs off WeaponSocket: socket transform * RightWeapon. Keep that socket offset.
    struct{uint32_t name[2];uint32_t result;} socket{{(uint32_t)g_dualNameWeaponSocket,0},0};
    uint32_t bone[2]{};MEVR_Vec3 socketLoc{};int32_t socketRot[3]{};
    *why="WeaponSocket lookup";
    if(!CombatInvoke(pawnMesh,CGetSocket,&socket)||!LooksLikeRigObject(socket.result,"SkeletalMeshSocket")||
        !CombatReadField(socket.result,CSocketBone,bone,8)||!CombatReadField(socket.result,CSocketLoc,&socketLoc,12)||
        !CombatReadField(socket.result,CSocketRot,socketRot,12)||!FiniteVec(socketLoc))return false;
    static bool socketLogged=false;
    if(!socketLogged){
        char boneName[64]="?";NameOf(bone[0],boneName,sizeof(boneName));socketLogged=true;
        Log("[dual] WeaponSocket is on bone %s, offset (%.2f %.2f %.2f) rotation (%d %d %d)%s",boneName,
            socketLoc.x,socketLoc.y,socketLoc.z,socketRot[0],socketRot[1],socketRot[2],
            (int32_t)bone[0]==g_dualNameRightWeapon?"":" - NOT RightWeapon: the second pistol may sit off the hand");
    }
    const Mat3 rs=DualRotatorToMat3(socketRot);
    const DualOffRel rel=g_dualOffRel;
    const Mat3 rot=Mat3Multiply(rs,rel.rot);
    float t[3];
    for(int j=0;j<3;++j)t[j]=socketLoc.x*rel.rot.m[0][j]+socketLoc.y*rel.rot.m[1][j]+socketLoc.z*rel.rot.m[2][j]+rel.t[j];
    struct Attach{uint32_t component,bone[2];MEVR_Vec3 location;int32_t rotation[3];MEVR_Vec3 scale;} a{};
    static_assert(sizeof(Attach)==48,"AttachComponent ABI");
    a.component=gunMesh;a.bone[0]=(uint32_t)(g_dual.hand==0?g_dualNameLeftHand:g_dualNameRightHand);
    a.location={t[0],t[1],t[2]};DualMat3ToRotator(rot,a.rotation);a.scale={1,1,1};
    *why="DetachComponent/AttachComponent";
    if(!CombatInvoke(pawnMesh,CDetachComponent,&gunMesh)||!CombatInvoke(pawnMesh,CAttachComponent,&a))return false;
    g_dual.attachedRot=rel.rot;memcpy(g_dual.attachedT,rel.t,sizeof(rel.t));
    Log("[dual] second pistol on the %s hand bone at (%.2f %.2f %.2f) rotation (%d %d %d)",g_dual.hand==0?"LEFT":"RIGHT",
        a.location.x,a.location.y,a.location.z,a.rotation[0],a.rotation[1],a.rotation[2]);
    *why=nullptr;
    return true;
}

static bool DualTryTake(uintptr_t pawn,int hand,uint32_t target,uint32_t manager,uint32_t world)
{
    uint32_t primary=0,cls=0;char name[64]{};int32_t ammo=0;
    if(!SafeU32(pawn+g_offWeapon,&primary)||!DualCanTake(pawn,primary,hand)||!DualPickupEligible(pawn,target)||
        !CombatReadField(target,CPickupClass,&cls,4)||!DualIsPistolClass(cls,name,sizeof(name))||
        !CombatInvoke(target,CAmmo,&ammo)||ammo<=0)return false;
    MEVR_Vec3 at{};SafeRead(pawn+g_offActorLocation,&at,sizeof(at));
    struct Spawn{uint32_t cls,owner,tag[2];MEVR_Vec3 location;int32_t rotation[3];uint32_t actorTemplate,noCollisionFail,result;} sp{};
    static_assert(sizeof(Spawn)==52,"Spawn ABI");
    sp.cls=cls;sp.owner=(uint32_t)pawn;sp.location=at;sp.noCollisionFail=1;
    uint32_t replicated=0;CombatReadField(pawn,CRepWeaponClass,&replicated,4);
    if(!CombatInvoke(pawn,CSpawn,&sp)||!LooksLikeRigObject(sp.result,"TdWeapon")){
        Log("[dual] could not spawn a second %s (Spawn returned %p)",name,(void*)(uintptr_t)sp.result);return false;
    }
    const uint32_t weapon=sp.result;
    WriteRigBytes(weapon+g_combatFields[CPickupInstigator].offset,&pawn,4);
    WriteRigBytes(weapon+g_combatFields[CWeaponInvManager].offset,&manager,4);
    WriteRigBytes(weapon+g_gunAmmoOff,&ammo,4);
    uint32_t firstPerson=1;
    const bool attachedToPlayer=CombatInvoke(weapon,CAttachToPlayer,&firstPerson);
    // That call names the weapon the pawn's replicated (third-person) class; the main gun keeps it.
    if(replicated)WriteRigBytes(pawn+g_combatFields[CRepWeaponClass].offset,&replicated,4);
    g_dual=DualState{};
    g_dual.pawn=pawn;g_dual.weapon=weapon;g_dual.world=world;g_dual.hand=hand;
    SafeU32(weapon+kUObjectClassOff,&g_dual.cls);strncpy_s(g_dual.name,name,_TRUNCATE);
    const char* why=attachedToPlayer?nullptr:"AttachWeaponComponentsToPlayer";
    if(!attachedToPlayer||!DualAttach(pawn,&why)){
        Log("[dual] second %s not attached (%s) - removed again",name,why);
        // Actor.Destroy is an indexed native this game's ProcessEvent skips; an expired LifeSpan
        // makes the engine destroy the spawned weapon on its next tick instead.
        const float expire=0.001f;WriteRigBytes(weapon+g_combatFields[CLifeSpan].offset,&expire,4);
        if(replicated)WriteRigBytes(pawn+g_combatFields[CRepWeaponClass].offset,&replicated,4);
        g_dual=DualState{};return false;
    }
    // DroppedPickup.PickedUpBy(P) is script that calls Destroy() from bytecode: the game's own way
    // of consuming a picked-up gun (TdPickup.GiveTo). Actor.Destroy itself cannot run from here.
    uint32_t taker=(uint32_t)pawn;
    const bool consumed=CombatInvoke(target,CPickedUpBy,&taker);
    bool gone=false;const uint32_t destroyed=consumed&&CombatBoolField(target,CDeleted,&gone)&&gone?1u:0u;
    for(auto& p:g_combatPickups)if(p.object==target)p=CombatPickupEntry{};
    g_combatReachTarget[0]=g_combatReachTarget[1]=0;InterlockedExchange(&g_combatHandNearPickup,0);
    CombatPublishHighlight(false);
    g_dual.nextAttachCheck=NowMs()+1000.0;
    InterlockedExchange(&g_dualHand,hand);
    if(!g_standardControllerActive)HapticSend(hand,0.25f*g_hapticStrength,0.025f);
    Log("[dual] %s hand took a second %s %p from pickup %p (ammo %d, pickup destroyed=%u); its trigger fires it, its grip release throws it",
        hand==0?"LEFT":"RIGHT",name,(void*)(uintptr_t)weapon,(void*)(uintptr_t)target,ammo,destroyed);
    return true;
}

static void DualFire(uintptr_t pawn,uint32_t primary)
{
    if(!g_dual.weapon||pawn!=g_dual.pawn)return;
    uint8_t anim=0;
    // The same moments the main gun is in the hand's control: no shots mid-vault or mid-reload.
    if(!SafeRead(pawn+g_offWeaponAnimState,&anim,1)||!PistolAllowsHandControl(pawn,primary,anim))return;
    const double now=NowMs();
    if(now<g_dual.nextFire)return;
    int32_t ammo=0;
    if(!SafeRead(g_dual.weapon+g_gunAmmoOff,&ammo,4))return;
    if(ammo<=0){
        CombatDryClick(pawn,g_dual.weapon,g_dual.hand);   // the game's empty-trigger click
        if(!g_dual.emptyLogged)Log("[dual] second %s is empty",g_dual.name);
        g_dual.emptyLogged=true;g_dual.nextFire=now+150.0;return;
    }
    uint32_t myWeapon=0;
    const int myOff=g_combatFields[CMyWeapon].offset;
    if(!CombatReadField(pawn,CMyWeapon,&myWeapon,4))return;
    // TdPawn.FlashLocationUpdated -> MyWeapon.FlashLocationUpdated -> WeaponFired: the flash, shell
    // and fire animation belong to whichever weapon MyWeapon names during this call.
    if(!WriteRigBytes(pawn+myOff,&g_dual.weapon,4))return;
    g_dualFiringWeapon=g_dual.weapon;
    const bool fired=CombatInvoke(g_dual.weapon,CFireAmmo);
    g_dualFiringWeapon=0;
    WriteRigBytes(pawn+myOff,&myWeapon,4);
    float interval=0.15f;
    struct{uint32_t data,count,max;} fireInterval{};
    float first=0;
    if(CombatReadField(g_dual.weapon,CFireInterval,&fireInterval,12)&&fireInterval.count&&fireInterval.count<16&&
        SafeRead(fireInterval.data,&first,4)&&std::isfinite(first))interval=(std::max)(0.06f,(std::min)(1.0f,first));
    g_dual.nextFire=now+interval*1000.0;g_dual.flashOffAt=now+90.0;
    int32_t after=ammo;SafeRead(g_dual.weapon+g_gunAmmoOff,&after,4);
    if(!g_standardControllerActive)HapticSend(g_dual.hand,0.55f*g_hapticStrength*(g_gunHapticPct/100.0f),0.035f);
    if(++g_dual.shots<=3||g_dual.shots%20==0)
        Log("[dual] shot #%u from the second %s: fired=%d ammo %d -> %d",g_dual.shots,g_dual.name,fired?1:0,ammo,after);
}

// Throw the second pistol from where it is drawn. Returns the pickup it became (0 if none).
static uint32_t DualThrow(uintptr_t pawn,const CombatRequest* request)
{
    uint32_t gunMesh=0;float tm[16]{};
    if(!SafeU32(g_dual.weapon+g_combatMesh1p,&gunMesh)||!CombatReadField(gunMesh,CLocalToWorld,tm,sizeof(tm)))return 0;
    struct Drop{MEVR_Vec3 location,velocity;int32_t rotation[3];MEVR_Vec3 angular;} drop{};
    static_assert(sizeof(Drop)==48,"drop ABI");
    drop.location={tm[12],tm[13],tm[14]};
    Mat3 axes{};
    for(int i=0;i<3;++i){
        const float len=VecLength({tm[i*4],tm[i*4+1],tm[i*4+2]});
        if(!(len>1e-4f))return 0;
        for(int j=0;j<3;++j)axes.m[i][j]=tm[i*4+j]/len;
    }
    DualMat3ToRotator(axes,drop.rotation);
    MEVR_Vec3 player{};
    if(!FiniteVec(drop.location)||!SafeRead(pawn+g_offActorLocation,&player,sizeof(player))||
        VecLength({drop.location.x-player.x,drop.location.y-player.y,drop.location.z-player.z})>300)return 0;
    if(request&&request->motionValid&&NowMs()-request->time<150.0){
        drop.velocity=request->velocity;drop.angular=request->angular;
        MEVR_Vec3 locomotion{};
        if(CombatReadField(pawn,CActorVelocity,&locomotion,sizeof(locomotion))&&FiniteVec(locomotion)&&VecLength(locomotion)<2000){
            drop.velocity.x+=locomotion.x;drop.velocity.y+=locomotion.y;drop.velocity.z+=locomotion.z;
        }
    }
    uint32_t replicated=0;CombatReadField(pawn,CRepWeaponClass,&replicated,4);
    g_combatWatchingDrop=true;g_combatLastThrownPickup=0;
    const bool dropped=CombatInvoke(g_dual.weapon,CDropFrom,&drop);
    g_combatWatchingDrop=false;
    // DetachWeapon clears the replicated class; the main gun is still in the other hand.
    if(replicated)WriteRigBytes(pawn+g_combatFields[CRepWeaponClass].offset,&replicated,4);
    if(!dropped)return 0;
    CombatNoteGripDrop(g_dual.hand);
    BodyHitTrackThrown(g_combatLastThrownPickup);
    Log("[dual] second %s thrown from the %s hand at (%.1f %.1f %.1f), velocity (%.1f %.1f %.1f) -> pickup %p",
        g_dual.name,g_dual.hand==0?"LEFT":"RIGHT",drop.location.x,drop.location.y,drop.location.z,
        drop.velocity.x,drop.velocity.y,drop.velocity.z,(void*)(uintptr_t)g_combatLastThrownPickup);
    return g_combatLastThrownPickup?g_combatLastThrownPickup:1;
}
static void DualDrop(uintptr_t pawn,const CombatRequest& request)
{
    if(!g_dual.weapon||pawn!=g_dual.pawn)return;
    if(!DualThrow(pawn,&request)){Log("[dual] second %s could not be thrown - still held",g_dual.name);return;}
    g_dual=DualState{};InterlockedExchange(&g_dualHand,-1);
}

static void DualTick(uintptr_t pawn,uint32_t primary)
{
    if(!g_dual.weapon)return;
    uint32_t cls=0,world=0;bool deleted=true;
    if(pawn!=g_dual.pawn){DualForget("player pawn changed");return;}
    if(!SafeU32(g_dual.weapon+kUObjectClassOff,&cls)||cls!=g_dual.cls||
        !CombatBoolField(g_dual.weapon,CDeleted,&deleted)||deleted){DualForget("weapon object gone");return;}
    if(CombatReadField(pawn,CWorld,&world,4)&&world!=g_dual.world){DualForget("world changed");return;}
    const double now=NowMs();
    if(g_dual.flashOffAt>0&&now>=g_dual.flashOffAt){CombatInvoke(g_dual.weapon,CStopMuzzle);g_dual.flashOffAt=0;}
    if(!g_dualWield){
        if(DualThrow(pawn,nullptr)){g_dual=DualState{};InterlockedExchange(&g_dualHand,-1);}
        return;
    }
    if(primary&&DualIsOneHandedGun(GunClassOf(primary))){
        g_dual.promoteSince=0;
        // Full-auto off-hand weapons (MP9 / SteyrTMP, Glock18c) keep firing at their native
        // FireInterval while the off-hand trigger is held, simultaneously with the primary gun.
        const bool dualAuto = G::Classify(g_dual.name)==G::GunClass::Smg ||
                              strstr(g_dual.name,"Glock18c")!=nullptr;
        if(dualAuto && InterlockedCompareExchange(&g_dualTriggerHeld,0,0)!=0) DualFire(pawn,primary);
        // A hold learned after the take (or a changed trim) moves the second pistol to match.
        if(now>=g_dual.nextAttachCheck){
            g_dual.nextAttachCheck=now+1000.0;
            const DualOffRel rel=g_dualOffRel;
            float moved=0,turned=0;
            for(int j=0;j<3;++j){
                moved=(std::max)(moved,fabsf(rel.t[j]-g_dual.attachedT[j]));
                for(int i=0;i<3;++i)turned=(std::max)(turned,fabsf(rel.rot.m[i][j]-g_dual.attachedRot.m[i][j]));
            }
            const char* why=nullptr;
            if(rel.offHand==g_dual.hand&&g_frames-rel.frame<=30&&(moved>1.0f||turned>0.03f)&&!DualAttach(pawn,&why))
                Log("[dual] re-attach failed: %s",why);
        }
        return;
    }
    // The main gun is gone (or no longer a pistol): the second pistol takes its place. Drop it where
    // it is and take it straight back into the inventory with the same hand.
    if(g_dual.promoteSince<=0)g_dual.promoteSince=now;
    uint32_t manager=0,ctxWorld=0;P13PoseSnapshot pose{};uintptr_t move=0;
    // Wait for the game to report the light slot free (the thrown main gun may still occupy it).
    struct Slot{uint32_t cls;uint8_t value;uint8_t pad[3];} slot{g_dual.cls,0,{}};
    const bool slotFree=!primary&&CombatSpatialContext(pawn,&manager,&ctxWorld,&pose,&move)&&
        CombatInvoke(manager,CFreeSlot,&slot)&&slot.value>0&&slot.value<=2;
    if(!slotFree){
        if(now-g_dual.promoteSince>3000.0){
            Log("[dual] main gun gone and the second %s could not take its place (%s) - dropping it",g_dual.name,
                primary?"another weapon is equipped":slot.value?g_combatPickupGate:"inventory slot still occupied");
            DualThrow(pawn,nullptr);g_dual=DualState{};InterlockedExchange(&g_dualHand,-1);
        }
        return;
    }
    const int hand=g_dual.hand;char name[64];strncpy_s(name,g_dual.name,_TRUNCATE);
    const uint32_t pickup=DualThrow(pawn,nullptr);
    g_dual=DualState{};InterlockedExchange(&g_dualHand,-1);
    const bool taken=pickup>1&&CombatPickSelected(pawn,hand,pickup,manager,ctxWorld,true);
    Log("[dual] main gun gone: second %s %s",name,taken?"moved into the inventory in the same hand":
        "dropped (the game would not take it into the inventory)");
}
static uint32_t DualWieldWeapon(){return g_dual.weapon;}
