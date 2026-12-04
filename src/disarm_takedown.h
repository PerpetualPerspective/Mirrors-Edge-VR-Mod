#pragma once
// VR takedown sequencer (2026-12-01): the VR equivalent of the game's own paired disarm animations.
// Pure logic, no game memory - tools/test-disarm-takedown.cpp tests it.
//
// The enemy plays his half of the game's disarm (move 36, SnatchFwd/SnatchBack...). The player
// stays in free VR control: Faith's arm actions are done with the player's real hands, and each
// step of the flat choreography becomes a beat. The world is in slow motion (worldSlow); the enemy
// plays each beat from real-time speed (beatRate) and slows steadily (constant deceleration) to a
// near-freeze at its END, just before the moment the player's action is due (the frame before the
// knee lands, before the finishing blow...), so he gets to that frame quickly. Acting early counts
// and he simply plays on (no jump). Nothing continues without the player: a beat completes by
// itself only after a minute at its freeze.
// (2026-12-02, fifth test: "it shouldnt punch then go last frame i just want it to go to the last
// frame pretty quick in real time LIKE IT WAS BEFORE". Replaces a slow-motion approach - 8 s real
// per anim second, "i had to wait" - and a jump to the freeze frame on an early punch.)
// (2026-12-02, third test: a punch at anim 0.38-0.59 s completed the M95 strike beat, whose hold is
// 1.00, and he then crawled to the stomp at 0.25x for 2-2.6 s - "i punched him but the beat didnt
// contuine, it waited then continued"; with early punches dropped until the freeze: "i was punching,
// but it didnt work? ... i had to wait" - "just transition the animation quickly to the frame".)
// (2026-12-02 headset tests: the enemy ran his reaction at real time (rate 1, dilation 4) at the
// start of every beat, which read as real-time movement whatever the curve; an 8 s auto-advance
// moved on without the player. "Not normal world speed: normal slow-down speed to freeze.")
//
// Time: the world is in slow motion (worldSlow) for the whole takedown; the disarmed enemy runs
// his reaction at enemyRate (real-time anim rate, 1.0 = authored speed), at most beatRate.
// enemyDilation = enemyRate / worldScale is what his CustomTimeDilation must be,
// since the engine multiplies the two.
//
// Beat timings come from the game's own animations, measured offline with
// tools/sim/snatch_preview.py (see docs/VR_DISARM_TAKEDOWN_2026-12-01.md).
#include <cmath>
#include <cstdint>

namespace mevr {

struct TdVec { float x, y, z; };

enum class TdAction : uint8_t { Grip, Pull, PullDown, Strike };
enum class TdTarget : uint8_t { Gun, Head };
enum class TdHand : uint8_t { Any, First, Other };   // First = the hand of the first successful grip

// Hand color coding (0x00RRGGBB), shared between 3D world-space cues and the HUD banner:
//   Left hand  = Cyan       (0x46D2FF)
//   Right hand = Amber-Gold (0xFFB030)
//   Either     = Ice White  (0xE0F2FF), or Punch Red-Orange (0xFF5538) for an either-hand strike
//   In-range   = Bright Green (0x60FF90) on the 3D cue once the required hand is close
static constexpr uint32_t kTdColorLeft   = 0x46D2FFu;
static constexpr uint32_t kTdColorRight  = 0xFFB030u;
static constexpr uint32_t kTdColorEither = 0xE0F2FFu;
static constexpr uint32_t kTdColorStrike = 0xFF5538u;
static constexpr uint32_t kTdColorReady  = 0x60FF90u;

struct TdCuePrompt {
    uint32_t rgb = kTdColorEither;
    int      hand = -1;     // 0 left, 1 right, -1 either
    bool     keepsGun = false;
    char     text[64]{};
};

// Formats the specific action + hand prompt and chooses its color for a takedown beat.
// `otherHandTakesGun` is true when a later beat hands the gun to `TdHand::Other` (e.g. SWAT
// SnatchBack: Beat 0 grabs the head with any hand, Beat 2 grabs the gun with the other hand),
// so Beat 0 tells the player to use their off-hand if they want the gun in their dominant hand.
inline TdCuePrompt TdBuildCuePrompt(TdAction action, TdTarget target, int cueHand,
                                    bool otherHandTakesGun = false)
{
    TdCuePrompt p;
    p.hand = cueHand;
    p.keepsGun = (target == TdTarget::Gun && action == TdAction::Grip);
    if (cueHand == 0) p.rgb = kTdColorLeft;
    else if (cueHand == 1) p.rgb = kTdColorRight;
    else p.rgb = (action == TdAction::Strike) ? kTdColorStrike : kTdColorEither;

    const char* prefix = cueHand == 0 ? "LEFT: " : cueHand == 1 ? "RIGHT: " : "";
    const char* body = "";
    switch (action) {
        case TdAction::Grip:
            if (target == TdTarget::Gun)
                body = cueHand >= 0 ? "GRAB GUN" : "GRAB GUN (THAT HAND KEEPS IT)";
            else
                body = (cueHand < 0 && otherHandTakesGun)
                    ? "GRAB HEAD WITH OFF-HAND (OTHER KEEPS GUN)"
                    : "GRAB HEAD";
            break;
        case TdAction::Pull:
            body = "PULL GUN TO YOU";
            break;
        case TdAction::PullDown:
            body = "PULL HEAD DOWN";
            break;
        case TdAction::Strike:
            body = (target == TdTarget::Head) ? "PUNCH HEAD" : "STRIKE GUN ARM";
            break;
    }
    int n = 0;
    for (int i = 0; prefix[i] && n < 63; ++i) p.text[n++] = prefix[i];
    for (int i = 0; body[i] && n < 63; ++i) p.text[n++] = body[i];
    p.text[n] = '\0';
    return p;
}

// Things that happen in the game's animation at a set time; the game layer reacts to them
// (Faith's leg strike, impact sound/haptics, moving the gun into the player's hand...).
enum : uint32_t {
    kTdKnee = 1u << 0, kTdStomp = 1u << 1, kTdElbow = 1u << 2, kTdHandover = 1u << 3,
    kTdCollapse = 1u << 4, kTdButt = 1u << 5, kTdKick = 1u << 6,
};

struct TdBeat {
    float    holdAt;        // enemy anim time (s) where the beat's near-freeze sits
    TdAction action;
    TdTarget target;
    TdHand   hand;
    float    amountCm;      // Pull / PullDown distance
};
struct TdMarker { float at; uint32_t kind; };

struct TdVariant {
    const char* anim;       // the enemy's move-36 animation name
    float       length;     // the enemy half's length (s); the game kills him when it ends
    int         beatCount;
    TdBeat      beats[4];
    int         markerCount;
    TdMarker    markers[6];
};

// SWAT sniper, Barrett M95 (AS_AI_Assault_TwoHanded_M95 + AS_C1P_TwoHanded_M95).
// From the front: her palm on the rifle 0.13 - knee to the belly 0.33 - rifle leaves his hands 0.37 -
// folded 0.77 - stomp on his head 1.03 - collapse 1.23 - end 1.43.
// VR: grip the rifle (held just before her palm lands); yank it toward you (the knee lands);
// strike his head with the free hand or the taken rifle (Faith's stomp lands).
static constexpr TdVariant kTdSnatchFwdM95 = {
    "SnatchFwd", 1.43f,
    3, { { 0.10f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.30f, TdAction::Pull,   TdTarget::Gun,  TdHand::First, 12.0f },
         { 1.00f, TdAction::Strike, TdTarget::Head, TdHand::Any,    0.0f } },
    5, { { 0.33f, kTdKnee }, { 0.37f, kTdHandover }, { 1.03f, kTdStomp }, { 1.23f, kTdCollapse }, { 1.43f, 0u } },
};
// From behind: left arm round his head/neck 0.27-0.77 - he sinks 0.77 - right hand on the rifle
// 0.83 - elbow pull-down 0.90 - on the floor 1.27 - end 1.50 (the rifle never leaves his hand in
// his animation; it is handed over when her palm leaves it, 1.13).
// VR: grip his head; pull it down; grab the rifle with the other hand.
static constexpr TdVariant kTdSnatchBackM95 = {
    "SnatchBack", 1.50f,
    3, { { 0.25f, TdAction::Grip,     TdTarget::Head, TdHand::Any,   0.0f },
         { 0.74f, TdAction::PullDown, TdTarget::Head, TdHand::First, 15.0f },
         { 0.81f, TdAction::Grip,     TdTarget::Gun,  TdHand::Other, 0.0f } },
    4, { { 0.90f, kTdElbow }, { 1.00f, kTdCollapse }, { 1.13f, kTdHandover }, { 1.50f, 0u } },
};

// The other enemy sets (.analysis/disarm-research/snatch-variants.md; times in his animation's
// clock). Each hold sits just before the blow it sets up, so the near-freeze ends the beat. No
// hold is earlier than 0.10: the game blends into his reaction over its first 0.1 s.

// Patrol cop, pistol (AS_AI_PatrolCop_OneHanded + AS_C1P_OneHanded_Common), from the front:
// her R hand on his pistol hand 0.07 - knee to his gun arm 0.40 - pistol leaves him 0.43 - her L
// arm round his head 0.90-1.80 - KNEE TO HIS HEAD 1.77 - collapse 2.10 - end 2.53.
// VR: grip the pistol; yank it (knee to the arm); grab his head with the other hand; pull it
// down onto her knee.
static constexpr TdVariant kTdSnatchFwdPatrol = {
    "SnatchFwd", 2.53f,
    4, { { 0.10f, TdAction::Grip,     TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.37f, TdAction::Pull,     TdTarget::Gun,  TdHand::First, 12.0f },
         { 0.88f, TdAction::Grip,     TdTarget::Head, TdHand::Other,  0.0f },
         { 1.74f, TdAction::PullDown, TdTarget::Head, TdHand::Other, 15.0f } },
    5, { { 0.40f, kTdKnee }, { 0.43f, kTdHandover }, { 1.77f, kTdKnee }, { 2.10f, kTdCollapse }, { 2.53f, 0u } },
};
// Fwd2: her R hand catches the pistol hand 0.10 - L forearm to his chest 0.40 - his arm dragged
// over her knee 0.50 - thrown, upside down 0.70-0.93 - pistol free 0.83 - on his back 1.03 - end 1.80.
// VR: grip the pistol; strike his gun arm with the other forearm; drag the gun arm across you
// (the throw).
static constexpr TdVariant kTdSnatchFwd2Patrol = {
    "SnatchFwd2", 1.80f,
    3, { { 0.10f, TdAction::Grip,   TdTarget::Gun, TdHand::Any,    0.0f },
         { 0.37f, TdAction::Strike, TdTarget::Gun, TdHand::Other,  0.0f },
         { 0.48f, TdAction::Pull,   TdTarget::Gun, TdHand::First, 12.0f } },
    4, { { 0.40f, kTdElbow }, { 0.83f, kTdHandover }, { 1.03f, kTdCollapse }, { 1.80f, 0u } },
};
// Fwd3: L forearm parry 0.10 - L ELBOW to his upper arm 0.33 - head pulled down 0.87-1.10 - KNEE TO
// HIS HEAD 1.17 - kneels 1.37 - face down 2.07 - end 2.10 (the pistol never leaves his hand in the
// animation; the game swaps it by inventory).
// VR: grip the pistol; elbow/strike his gun arm with the other arm; grab his head; pull it onto
// her knee.
static constexpr TdVariant kTdSnatchFwd3Patrol = {
    "SnatchFwd3", 2.10f,
    4, { { 0.10f, TdAction::Grip,     TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.30f, TdAction::Strike,   TdTarget::Gun,  TdHand::Other,  0.0f },
         { 0.85f, TdAction::Grip,     TdTarget::Head, TdHand::Other,  0.0f },
         { 1.14f, TdAction::PullDown, TdTarget::Head, TdHand::Other, 15.0f } },
    5, { { 0.33f, kTdElbow }, { 1.17f, kTdKnee }, { 1.37f, kTdHandover }, { 1.37f, kTdCollapse }, { 2.10f, 0u } },
};
// From behind: her R hand seizes his gun arm 0.50 (the gun target includes his gun arm) - her L hand takes the pistol 1.03 - KICK to the
// back of his thigh 1.57 - onto his knees - end 1.83.
// VR: grab his gun arm/pistol; pull the pistol away (the kick follows).
static constexpr TdVariant kTdSnatchBackPatrol = {
    "SnatchBack", 1.83f,
    2, { { 0.47f, TdAction::Grip, TdTarget::Gun, TdHand::Any,   0.0f },
         { 1.00f, TdAction::Pull, TdTarget::Gun, TdHand::First, 12.0f } },
    4, { { 1.03f, kTdHandover }, { 1.57f, kTdKick }, { 1.60f, kTdCollapse }, { 1.83f, 0u } },
};
// Patrol cop, Remington shotgun (AS_AI_PatrolCop_TwoHanded), from the front: KICK to his support
// hand 0.17 - gun flies 0.20 - her palms on it 0.80 - BUTT-STROKE to his head 1.07 - end 1.33.
// VR: grip the shotgun (her kick knocks it free); butt-stroke or strike his head.
static constexpr TdVariant kTdSnatchFwdShotgun = {
    "SnatchFwd", 1.33f,
    2, { { 0.14f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any,    0.0f },
         { 1.04f, TdAction::Strike, TdTarget::Head, TdHand::Any,    0.0f } },
    4, { { 0.17f, kTdKick }, { 0.20f, kTdHandover }, { 1.07f, kTdButt }, { 1.33f, 0u } },
};
// From behind: KICK to his support hand 0.33 - gun taken 0.63 - BUTT-STROKE 1.27 - pitches forward - end 1.83.
static constexpr TdVariant kTdSnatchBackShotgun = {
    "SnatchBack", 1.83f,
    3, { { 0.30f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.60f, TdAction::Pull,   TdTarget::Gun,  TdHand::First, 12.0f },
         { 1.24f, TdAction::Strike, TdTarget::Head, TdHand::Any,    0.0f } },
    5, { { 0.33f, kTdKick }, { 0.63f, kTdHandover }, { 1.27f, kTdButt }, { 1.35f, kTdCollapse }, { 1.83f, 0u } },
};
// Support (FN Minimi, AS_AI_Support_TwoHanded), from the front: KICK to his support hand 0.13 - head
// clinch 0.87-1.30 - KNEE TO HIS HEAD 1.33 (the hardest blow of any variant) - stock into his head
// 2.80 - gun free 2.90 - end 3.23.
static constexpr TdVariant kTdSnatchFwdSupport = {
    "SnatchFwd", 3.23f,
    4, { { 0.10f, TdAction::Grip,     TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.85f, TdAction::Grip,     TdTarget::Head, TdHand::Other,  0.0f },
         { 1.30f, TdAction::PullDown, TdTarget::Head, TdHand::Other, 15.0f },
         { 2.77f, TdAction::Strike,   TdTarget::Head, TdHand::Any,    0.0f } },
    6, { { 0.13f, kTdKick }, { 1.33f, kTdKnee }, { 2.80f, kTdButt }, { 2.90f, kTdHandover }, { 2.95f, kTdCollapse }, { 3.23f, 0u } },
};
// From behind: KICK to the back of his knee 0.83 - he kneels - KNEE to his upper back/head 1.77 -
// falls flat 2.47-2.70 - gun picked up 3.40-3.50 - end 4.67. The gun is handed over as he falls
// (2.50) rather than after a second of nothing.
static constexpr TdVariant kTdSnatchBackSupport = {
    "SnatchBack", 4.67f,
    3, { { 0.80f, TdAction::Grip,     TdTarget::Gun,  TdHand::Any,    0.0f },
         { 1.20f, TdAction::Grip,     TdTarget::Head, TdHand::Other,  0.0f },
         { 1.74f, TdAction::PullDown, TdTarget::Head, TdHand::Other, 15.0f } },
    5, { { 0.83f, kTdKick }, { 1.77f, kTdKnee }, { 2.47f, kTdCollapse }, { 2.50f, kTdHandover }, { 4.67f, 0u } },
};

// The other SWAT sets (AS_AI_Assault_TwoHanded + its _G36C/_MP5K/_Neostead children; times from
// .analysis/disarm-research/timelines_assault.md, Faith's half the best-pairing C1P set). Their
// SnatchBack is the M95's motion (45 frames, every bone within 1.4 cm): kTdSnatchBackM95.
// Assault rifle (base set; Faith G36C, same 70 frames), from the front: her L forearm blocks his
// support arm and her palm is on the rifle 0.10 - it leaves his hands 0.13 - KICK TO HIS HEAD 0.47 -
// second kick 0.83 - collapse 1.00 - knee on his head on the floor 1.33 - end 2.33.
// VR: grip the rifle; strike his head (the kick lands); strike his head again as he goes down.
static constexpr TdVariant kTdSnatchFwdRifle = {
    "SnatchFwd", 2.33f,
    3, { { 0.10f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any, 0.0f },
         { 0.44f, TdAction::Strike, TdTarget::Head, TdHand::Any, 0.0f },
         { 0.80f, TdAction::Strike, TdTarget::Head, TdHand::Any, 0.0f } },
    6, { { 0.13f, kTdHandover }, { 0.47f, kTdKick }, { 0.83f, kTdKick }, { 1.00f, kTdCollapse }, { 1.33f, kTdKnee }, { 2.33f, 0u } },
};
// G36C (Faith G36C): her palm on the rifle 0.10 - KICK TO HIS HEAD 0.47 - second kick 0.83 - the
// rifle leaves his hands and he collapses 1.00 - knee to his head 1.37 - end 2.10.
// VR: grip the rifle; strike his head; yank the rifle free.
static constexpr TdVariant kTdSnatchFwdG36C = {
    "SnatchFwd", 2.10f,
    3, { { 0.10f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.44f, TdAction::Strike, TdTarget::Head, TdHand::Any,    0.0f },
         { 0.97f, TdAction::Pull,   TdTarget::Gun,  TdHand::First, 12.0f } },
    5, { { 0.47f, kTdKick }, { 0.83f, kTdKick }, { 1.00f, kTdHandover }, { 1.00f, kTdCollapse }, { 2.10f, 0u } },
};
// MP5K (Faith MP5K): both her hands slam onto his gun hands 0.07 - she drives his own gun into his
// head 0.47 - it leaves his hands 0.57 - her L forearm pins his arm 1.10 - KNEE TO HIS HEAD 1.60 (12.7
// m/s) - kick to his chest 2.10 - end 2.20.
// VR: grip the gun; strike his head with it; grab his head; pull it down onto her knee.
static constexpr TdVariant kTdSnatchFwdMP5K = {
    "SnatchFwd", 2.20f,
    4, { { 0.10f, TdAction::Grip,     TdTarget::Gun,  TdHand::Any,    0.0f },
         { 0.44f, TdAction::Strike,   TdTarget::Head, TdHand::Any,    0.0f },
         { 1.08f, TdAction::Grip,     TdTarget::Head, TdHand::Other,  0.0f },
         { 1.57f, TdAction::PullDown, TdTarget::Head, TdHand::Other, 15.0f } },
    5, { { 0.47f, kTdButt }, { 0.57f, kTdHandover }, { 1.60f, kTdKnee }, { 2.10f, kTdKick }, { 2.20f, 0u } },
};
// Neostead (Faith Neostead, authored together): her palms on the shotgun and L elbow into his gun
// arm 0.07-0.10 - knees to his thigh 0.23 - L HAND TO HIS HEAD 0.57 - the gun leaves his hands 0.60 -
// collapse 1.77 - BUTT-STROKE TO HIS HEAD 1.80 - end 2.43.
// VR: grip the shotgun; strike his head with the other hand; butt-stroke or strike his head.
static constexpr TdVariant kTdSnatchFwdNeostead = {
    "SnatchFwd", 2.43f,
    3, { { 0.10f, TdAction::Grip,   TdTarget::Gun,  TdHand::Any,   0.0f },
         { 0.54f, TdAction::Strike, TdTarget::Head, TdHand::Other, 0.0f },
         { 1.62f, TdAction::Strike, TdTarget::Head, TdHand::Any,   0.0f } },
    6, { { 0.10f, kTdElbow }, { 0.23f, kTdKnee }, { 0.60f, kTdHandover }, { 1.77f, kTdCollapse }, { 1.80f, kTdButt }, { 2.43f, 0u } },
};

// Riot cop (AS_AI_RiotCop_OneHanded, Faith OneHanded_Common; disarmed from behind only). He starts
// crouched behind the shield and rises 0.55; from 0.7 his body follows the patrol cop's SnatchBack
// within 2 cm: her R hand seizes his gun arm 0.57 - L hand takes the pistol 1.03 - KICK to the back
// of his thigh 1.57 - end 1.67.
static constexpr TdVariant kTdSnatchBackRiot = {
    "SnatchBack", 1.67f,
    2, { { 0.62f, TdAction::Grip, TdTarget::Gun, TdHand::Any,   0.0f },
         { 1.00f, TdAction::Pull, TdTarget::Gun, TdHand::First, 12.0f } },
    4, { { 1.03f, kTdHandover }, { 1.57f, kTdKick }, { 1.60f, kTdCollapse }, { 1.67f, 0u } },
};
// Pursuit cop, taser (AS_AI_PursuitCop_OneHanded, Faith OneHanded_Taser - the only C1P half that
// pairs; disarmed from behind only): her L hand on his head 0.47 - HEAD PULLED DOWN 0.83 - R HAND
// BLOW TO HIS HEAD/NECK 1.37 (9.4 m/s) - her R hand on his taser hand 1.77 - elbow into his arm, the
// taser pressed into him 2.13-2.67 - he sags 3.07 - collapse 4.10-4.47 - end 4.53 (the taser never
// leaves his hand in his animation: the game swaps it; handed over when she holds it, 2.17).
// VR: grip his head; pull it down; strike his head with the other hand; grab the taser.
static constexpr TdVariant kTdSnatchBackPursuit = {
    "SnatchBack", 4.53f,
    4, { { 0.45f, TdAction::Grip,     TdTarget::Head, TdHand::Any,    0.0f },
         { 0.80f, TdAction::PullDown, TdTarget::Head, TdHand::First, 15.0f },
         { 1.34f, TdAction::Strike,   TdTarget::Head, TdHand::Other,  0.0f },
         { 1.74f, TdAction::Grip,     TdTarget::Gun,  TdHand::Other,  0.0f } },
    5, { { 0.83f, kTdElbow }, { 1.37f, kTdElbow }, { 2.17f, kTdHandover }, { 4.10f, kTdCollapse }, { 4.53f, 0u } },
};

// Which table for which enemy: his animation set (by name) and the move-36 animation. The mod starts
// his reaction itself, so it picks from this list (front: the Fwd* entries, behind: SnatchBack).
// SnatchFwd2 is kept above but not listed: in its throw his feet swing through the player's face at
// 6-11 m/s, which no shift can keep clear (offline sim, 2026-12-02). Riot and pursuit cops have no
// front animation (the game disarms them from behind only).
struct TdVariantEntry { const char* animSet; const TdVariant* v; };
static constexpr TdVariantEntry kTdVariants[] = {
    { "AS_AI_Assault_TwoHanded_M95", &kTdSnatchFwdM95 },  { "AS_AI_Assault_TwoHanded_M95", &kTdSnatchBackM95 },
    { "AS_AI_Assault_TwoHanded", &kTdSnatchFwdRifle },     { "AS_AI_Assault_TwoHanded", &kTdSnatchBackM95 },
    { "AS_AI_Assault_TwoHanded_G36C", &kTdSnatchFwdG36C }, { "AS_AI_Assault_TwoHanded_G36C", &kTdSnatchBackM95 },
    { "AS_AI_Assault_TwoHanded_MP5K", &kTdSnatchFwdMP5K }, { "AS_AI_Assault_TwoHanded_MP5K", &kTdSnatchBackM95 },
    { "AS_AI_Assault_TwoHanded_Neostead", &kTdSnatchFwdNeostead }, { "AS_AI_Assault_TwoHanded_Neostead", &kTdSnatchBackM95 },
    { "AS_AI_RiotCop_OneHanded", &kTdSnatchBackRiot },     { "AS_AI_PursuitCop_OneHanded", &kTdSnatchBackPursuit },
    { "AS_AI_PatrolCop_OneHanded", &kTdSnatchFwdPatrol },
    { "AS_AI_PatrolCop_OneHanded", &kTdSnatchFwd3Patrol }, { "AS_AI_PatrolCop_OneHanded", &kTdSnatchBackPatrol },
    { "AS_AI_PatrolCop_TwoHanded", &kTdSnatchFwdShotgun }, { "AS_AI_PatrolCop_TwoHanded", &kTdSnatchBackShotgun },
    { "AS_AI_Support_TwoHanded", &kTdSnatchFwdSupport },  { "AS_AI_Support_TwoHanded", &kTdSnatchBackSupport },
};

struct TdConfig {
    float worldSlow     = 0.25f;  // world speed during the takedown (slow motion)
    float beatRate      = 1.0f;   // his anim speed at the start of every beat and after the last one
                                  // (1 = real time, authored speed)
    float holdWorld     = 0.02f;  // world speed at a beat's near-freeze
    float easeShare     = 1.0f;   // share of each beat (ending at its hold point) over which time slows:
                                  // 1 = from the previous hold point. Constant deceleration from
                                  // beatRate: a beat of S anim seconds reaches its hold in
                                  // S * (1 + easeShare) / beatRate real seconds.
    float rampUpSec     = 0.06f;  // real seconds to come back to speed after an action
    float creepRate     = 0.015f; // slowest rate inside the ease window, so the hold point is reached
    float grabRadiusCm  = 28.0f;
    float strikeRadiusCm = 16.0f; // a hand, or the stock of a held long gun, closing to within this of the
                                  // target at speed is a strike: the 14 cm head sphere plus a little
    float strikeSpeedMs = 2.0f;
    float strikeRearmCm = 12.0f;  // a hand that struck must draw back this far past strikeRadiusCm first
    float gripOn        = 0.65f;
    float gripOff       = 0.30f;
    float beatAutoSec   = 60.0f;  // real seconds waiting at a freeze before the beat completes itself
                                  // (a last resort: the player drives every beat)
    float maxRangeCm    = 320.0f; // only before the first action: walking away cancels
    // Reach: in flat Faith lunges up to 1.3 m during these animations; in VR the player does not,
    // so he is slid toward the player until each cue target is within reachCm of the eye.
    float reachCm       = 60.0f;  // eye-to-target; a low target (kneeling head) is brought closer
                                  // horizontally to make up for the height, down to minGapCm
    float minGapCm      = 35.0f;  // ...but never closer than this (no clipping into the player)
    float maxShiftCm    = 105.0f;
    float shiftTauSec   = 0.35f;
    float maxShiftSpeedCmS = 110.0f;  // he is drawn in, not teleported
    float bodyGapCm     = 30.0f;  // his nearest body bone or gun point never comes closer than this
                                  // (horizontally) to the eye, at any time, cue or not
    float gapPushCmS    = 260.0f; // how fast he may be pushed back to keep that gap
};

enum class TdPhase { Idle, Reaction };

struct TdInput {
    bool        start = false;          // Y pressed while the weapon flashed
    const TdVariant* variant = nullptr; // chosen at start
    uintptr_t   target = 0;
    bool        targetAlive = false;
    // His point horizontally nearest the eye (shift applied), among: his torso and head bones
    // (pelvis, spine, neck, head, clavicles) more than 90 cm above the floor he stands on, his leg
    // bones more than 110 cm above it (legs in the air, as in a throw), and the gun while HE still
    // holds it (not once the player has gripped it). Not his arms and hands - they are meant to be
    // in the player's space - nor his feet, nor a body that has fallen at the player's feet.
    bool        nearValid = false;
    TdVec       nearPos{};
    // cm. The gun target is the line armPos -> gunPos -> gunEnd: his gun-side elbow (so seizing his
    // gun arm counts), the weapon bone, the muzzle. A zero armPos or gunEnd leaves that part out.
    TdVec       armPos{}, gunPos{}, gunEnd{};
    TdVec       headPos{}, playerPos{};   // playerPos = the eye
    bool        handValid[2] = { false, false };
    TdVec       handPos[2]{};
    float       handGrip[2] = { 0, 0 };
    float       handSpeedMs[2] = { 0, 0 };
    // Optional second strike point per hand: the butt of a long gun that hand holds (a rifle-butt
    // lands 20-40 cm behind the grip). Its own speed, since the stock swings faster than the hand.
    bool        stockValid[2] = { false, false };
    TdVec       stockPos[2]{};
    float       stockSpeedMs[2] = { 0, 0 };
    uint32_t    hitSeq = 0;             // physical fist hits (combat_body_hits.inl)
    int         lastHitHand = -1;
    bool        lastHitOnTarget = false;
    bool        animPosValid = false;   // the game's actual position in his reaction anim
    float       animPos = 0.0f;
    float       dtReal = 0.011f;
};

struct TdOutput {
    TdPhase  phase = TdPhase::Idle;
    int      beat = -1;                 // current beat (beatCount = playing out)
    bool     waiting = false;           // at the beat's near-freeze
    bool     controlTime = false;
    float    worldScale = 1.0f;
    float    enemyRate = 1.0f;          // real-time rate of his reaction anim
    float    enemyDilation = 1.0f;      // = enemyRate / worldScale: his CustomTimeDilation
    float    animPos = 0.0f;            // where his reaction anim should be
    bool     justStarted = false;
    bool     startReaction = false;     // start move 36 with variant->anim now
    bool     actionDone = false;        // the player completed a beat this update
    bool     autoAdvanced = false;      // ...by waiting too long
    uint32_t markers = 0;               // kTd* crossed this update
    int      gunHand = -1;              // hand that holds/will hold the gun
    int      firstHand = -1;
    bool     cueActive = false;
    TdVec    enemyShift{};              // cm, horizontal: where to move him from his starting spot
    TdTarget cueTarget = TdTarget::Gun;
    int      cueHand = -1;              // which hand the cue is for (-1 any)
    bool     haptic[2] = { false, false };
    bool     finished = false;          // his reaction played to the end: he is down
    bool     justEnded = false;         // finished or cancelled: restore time, clear cues
};

struct TdState {
    TdPhase phase = TdPhase::Idle;
    const TdVariant* v = nullptr;
    uintptr_t target = 0;
    int   beat = -1;
    float beatStart = 0.0f;             // anim time the current beat began (the last hold point)
    float animPos = 0.0f;
    float rate = 1.0f;                  // current enemy real-time rate (smoothed)
    float waitSec = 0.0f;               // real seconds spent at the current freeze
    int   firstHand = -1, gunHand = -1, headHand = -1;
    bool  gunHeld = false, headHeld = false;   // that hand has stayed closed since it gripped
    bool  opened[2] = { false, false };        // the hand was open at some point in this beat
    bool  strikeArmed[2] = { true, true };     // a hand that just struck must draw back before it strikes again
    TdTarget strikeTarget = TdTarget::Head;
    TdVec actionOrigin{};               // PullDown: hand position when it started
    // Strike: last frame's distance from each hand / stock to the target; -1 = none yet, so the
    // first frame of a beat (or after tracking returns) cannot count as closing in.
    float prevTargetDist[2] = { -1.0f, -1.0f };
    float prevStockDist[2]  = { -1.0f, -1.0f };
    float pullAccum = 0.0f;             // Pull: progress (cm toward the player)
    TdVec prevHand{};
    TdVec shift{};
    float sideX = 1.0f, sideY = 0.0f;   // horizontal direction from the player to him at the start
    bool  originSet = false;
    uint32_t beatHitSeq = 0;
    uint32_t firedMarkers = 0;

    void reset() { *this = TdState{}; }

    static float dist(TdVec a, TdVec b)
    {
        const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    static bool handAllowed(TdHand spec, int h, int first)
    {
        if (spec == TdHand::Any || first < 0) return true;
        return spec == TdHand::First ? h == first : h != first;
    }
    static bool isZero(TdVec a) { return a.x == 0.0f && a.y == 0.0f && a.z == 0.0f; }
    static TdVec closestOnSeg(TdVec a, TdVec b, TdVec p)
    {
        const float ex = b.x - a.x, ey = b.y - a.y, ez = b.z - a.z;
        const float len2 = ex * ex + ey * ey + ez * ez;
        float t = len2 > 1e-6f ? ((p.x - a.x) * ex + (p.y - a.y) * ey + (p.z - a.z) * ez) / len2 : 0.0f;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        return { a.x + ex * t, a.y + ey * t, a.z + ez * t };
    }
    // The point of the gun target (his gun arm and the whole gun) closest to p.
    static TdVec gunPoint(const TdInput& in, TdVec p)
    {
        TdVec best = in.gunPos;
        float bd = dist(best, p);
        if (!isZero(in.gunEnd)) { const TdVec c = closestOnSeg(in.gunPos, in.gunEnd, p); const float d = dist(c, p); if (d < bd) { bd = d; best = c; } }
        if (!isZero(in.armPos)) { const TdVec c = closestOnSeg(in.armPos, in.gunPos, p); const float d = dist(c, p); if (d < bd) { bd = d; best = c; } }
        return best;
    }
    static TdVec targetPos(const TdInput& in, TdTarget t, TdVec from)
    {
        return t == TdTarget::Gun ? gunPoint(in, from) : in.headPos;
    }
    int beatHand(TdHand spec) const
    {
        if (spec == TdHand::Other) return firstHand >= 0 ? 1 - firstHand : -1;
        return firstHand;   // First (Any is not used for Pull/PullDown)
    }

    // Ease: 1 before the window, 0 at the hold point. sqrt of the distance left is a constant
    // deceleration: the speed falls evenly in time and reaches zero exactly at the hold point.
    float ease(float holdAt, float easeWindow) const
    {
        if (easeWindow <= 0.0f) return animPos >= holdAt ? 0.0f : 1.0f;
        float s = (holdAt - animPos) / easeWindow;
        if (s <= 0.0f) return 0.0f;
        if (s >= 1.0f) return 1.0f;
        return std::sqrt(s);
    }

    // Did the player do the beat's action this update? Returns the hand that did it, or -1.
    int checkAction(const TdBeat& b, const TdInput& in, const TdConfig& cfg)
    {
        switch (b.action) {
        case TdAction::Grip: {
            int best = -1; float bestD = 1e9f;
            for (int h = 0; h < 2; ++h) {
                // A hand that has stayed closed since before this beat (a fist from the last
                // punch, a hand still on the gun) has to open and close again to grab.
                if (!in.handValid[h] || !handAllowed(b.hand, h, firstHand) || in.handGrip[h] < cfg.gripOn || !opened[h]) continue;
                if (b.target == TdTarget::Gun && gunHeld && h == gunHand) continue;
                if (b.target == TdTarget::Head && headHeld && h == headHand) continue;
                const float d = dist(in.handPos[h], targetPos(in, b.target, in.handPos[h]));
                if (d <= cfg.grabRadiusCm && d < bestD) { bestD = d; best = h; }
            }
            return best;
        }
        case TdAction::Pull:
        case TdAction::PullDown: {
            const int h = beatHand(b.hand);
            if (h < 0 || !in.handValid[h]) return -1;
            const TdVec hp = in.handPos[h];
            if (b.action == TdAction::Pull) {
                // The yank: the hand that holds the gun moves toward the player. Until the hand-over
                // his animation moves the gun, not her hand, so only the hand's own motion counts:
                // a still hand never pulls, whatever the gun does. It starts once the hand is on the
                // gun (or still closed since it gripped it); letting go starts it over.
                const bool holding = in.handGrip[h] >= cfg.gripOff;
                if (!originSet) {
                    if (!holding) return -1;
                    if (!(gunHeld && h == gunHand) && dist(hp, gunPoint(in, hp)) > cfg.grabRadiusCm) return -1;
                    pullAccum = 0.0f; prevHand = hp; originSet = true;
                    return -1;
                }
                if (!holding) { originSet = false; return -1; }
                pullAccum -= (hp.x - prevHand.x) * sideX + (hp.y - prevHand.y) * sideY;   // toward the player
                if (pullAccum < 0.0f) pullAccum = 0.0f;
                prevHand = hp;
                return pullAccum >= b.amountCm ? h : -1;
            }
            // PullDown: the hand gripping his head drops.
            if (!originSet) {
                if (in.handGrip[h] < cfg.gripOff) return -1;
                if (!(headHeld && h == headHand) && dist(hp, in.headPos) > cfg.grabRadiusCm) return -1;
                actionOrigin = hp; originSet = true;
                return -1;
            }
            if (in.handGrip[h] < cfg.gripOff) { originSet = false; return -1; }
            return actionOrigin.z - hp.z >= b.amountCm ? h : -1;
        }
        case TdAction::Strike: {
            // The hand holding his head is riding along with it, not striking.
            // A hand whose blow just completed the last beat counts again only after drawing back
            // (offline sim 2026-12-02: one punch's follow-through did two strike beats back to back).
            auto excluded = [&](int h) { return (headHeld && h == headHand) || !strikeArmed[h]; };
            if (in.lastHitOnTarget && in.hitSeq != beatHitSeq && in.lastHitHand >= 0 &&
                handAllowed(b.hand, in.lastHitHand, firstHand) && !excluded(in.lastHitHand)) return in.lastHitHand;
            // The held gun's stock swung into him (rifle-butt) or a hand the fist check excludes:
            // closing in on the target at speed and reaching it. Closing in needs last frame's
            // distance, so nothing counts on a beat's first frame or as tracking returns.
            auto closing = [&](TdVec pt, float speed, float& prev, bool allowed) {
                const float d = dist(pt, targetPos(in, b.target, pt));
                const bool ok = allowed && speed >= cfg.strikeSpeedMs && d <= cfg.strikeRadiusCm &&
                                prev >= 0.0f && d < prev;
                prev = d;
                return ok;
            };
            int hit = -1;
            for (int h = 0; h < 2; ++h) {
                if (!in.handValid[h]) { prevTargetDist[h] = prevStockDist[h] = -1.0f; continue; }
                const bool allowed = hit < 0 && handAllowed(b.hand, h, firstHand) && !excluded(h);
                if (closing(in.handPos[h], in.handSpeedMs[h], prevTargetDist[h], allowed)) hit = h;
                if (!in.stockValid[h]) { prevStockDist[h] = -1.0f; continue; }
                if (closing(in.stockPos[h], in.stockSpeedMs[h], prevStockDist[h], allowed && hit < 0)) hit = h;
            }
            return hit;
        }
        }
        return -1;
    }

    void beginBeat(int index, const TdInput& in, const TdConfig& cfg)
    {
        beat = index;
        beatStart = index > 0 && v && index - 1 < v->beatCount ? v->beats[index - 1].holdAt : 0.0f;
        waitSec = 0.0f;
        originSet = false;
        prevTargetDist[0] = prevTargetDist[1] = prevStockDist[0] = prevStockDist[1] = -1.0f;
        // A hand that is closed as the beat begins must open and close again to grab. The first
        // beat accepts a hand that is already closed (the player may grab as they press Y).
        for (int h = 0; h < 2; ++h)
            opened[h] = index == 0 || !in.handValid[h] || in.handGrip[h] < cfg.gripOff;
        beatHitSeq = in.hitSeq;
    }

    TdOutput update(const TdInput& in, const TdConfig& cfg)
    {
        TdOutput out{};
        const float dt = (in.dtReal > 0.0f && in.dtReal < 0.25f) ? in.dtReal : 0.011f;

        if (phase == TdPhase::Idle) {
            if (!in.start || !in.variant || !in.target || !in.targetAlive) return out;
            reset();
            v = in.variant;
            target = in.target;
            {
                const float dx = in.headPos.x - in.playerPos.x, dy = in.headPos.y - in.playerPos.y;
                const float dl = std::sqrt(dx * dx + dy * dy);
                if (dl > 1e-3f) { sideX = dx / dl; sideY = dy / dl; }
            }
            out.justStarted = true;
            phase = TdPhase::Reaction; out.startReaction = true;
            animPos = 0.0f;
            beginBeat(0, in, cfg);
        }

        const bool sameTarget = in.target == target;
        const bool noActionYet = firstHand < 0;
        if (!sameTarget || (!in.targetAlive && noActionYet) ||
            (noActionYet && dist(in.playerPos, in.headPos) > cfg.maxRangeCm)) {
            out.justEnded = true; out.controlTime = true; out.worldScale = 1.0f;
            out.enemyShift = shift;   // he stays where he was drawn to
            reset();
            return out;
        }
        if (!in.targetAlive) {
            // His reaction ended in his death (the game's own finish) or someone else killed him.
            out.finished = animPos >= v->length - 0.12f;
            out.justEnded = true; out.controlTime = true; out.worldScale = 1.0f;
            out.enemyShift = shift;   // he stays where he was drawn to
            reset();
            return out;
        }

        out.controlTime = true;
        float worldScale = cfg.worldSlow;
        float targetRate = cfg.beatRate;    // after the last beat his reaction plays out at real time

        // A physical hit by a hand whose blow already completed a strike is that same blow (its
        // follow-through; the hit event lands a frame or two after the reach did): absorbed, so it
        // cannot complete the next strike once the hand re-arms (sim, 2026-12-02: one punch did
        // beats 2 and 3 of the rifle table 0.2 s apart).
        if (in.hitSeq != beatHitSeq && in.lastHitHand >= 0 && in.lastHitHand < 2 && !strikeArmed[in.lastHitHand])
            beatHitSeq = in.hitSeq;
        // Hands: which were open during this beat, and whether the gun / head hand still holds on.
        for (int h = 0; h < 2; ++h) {
            if (!strikeArmed[h] && in.handValid[h] &&
                dist(in.handPos[h], targetPos(in, strikeTarget, in.handPos[h])) > cfg.strikeRadiusCm + cfg.strikeRearmCm)
                strikeArmed[h] = true;
            const bool open = !in.handValid[h] || in.handGrip[h] < cfg.gripOff;
            if (open) opened[h] = true;
            if (open && h == gunHand) gunHeld = false;
            if (open && h == headHand) headHeld = false;
        }

        if (phase == TdPhase::Reaction && !out.startReaction) {
            if (in.animPosValid && in.animPos >= 0.0f) animPos = in.animPos;
        }
        if (phase == TdPhase::Reaction) {
            float e = 1.0f;
            bool atHold = false;
            if (beat < v->beatCount) {
                const TdBeat& b = v->beats[beat];
                // The slow-down spans the beat, from the previous hold point to this one.
                const float span = b.holdAt - beatStart;
                e = ease(b.holdAt, span > 0.0f ? cfg.easeShare * span : 0.0f);
                atHold = animPos >= b.holdAt - 1e-5f;
                out.cueActive = true; out.cueTarget = b.target;
                out.cueHand = b.hand == TdHand::Any ? -1 : beatHand(b.hand);
                int h = checkAction(b, in, cfg);
                out.waiting = atHold;
                if (h < 0 && out.waiting) {
                    waitSec += dt;
                    if (waitSec > cfg.beatAutoSec) {
                        h = out.cueHand >= 0 ? out.cueHand : (firstHand >= 0 ? (b.hand == TdHand::Any && b.action == TdAction::Grip && b.target == TdTarget::Head ? 1 - firstHand : firstHand) : 1);
                        out.autoAdvanced = true;
                    }
                }
                if (h >= 0) {
                    if (firstHand < 0) firstHand = h;
                    if (b.action == TdAction::Grip) {
                        if (b.target == TdTarget::Gun) { gunHand = h; gunHeld = !out.autoAdvanced; }
                        else { headHand = h; headHeld = !out.autoAdvanced; }
                    }
                    if (b.action == TdAction::Strike) { strikeArmed[h] = false; strikeTarget = b.target; }
                    out.actionDone = true; out.haptic[h] = true;
                    beginBeat(beat + 1, in, cfg);
                    e = 1.0f;
                    atHold = false;
                    out.waiting = false;
                    // The cue moves on to the next beat straight away.
                    out.cueActive = beat < v->beatCount;
                    if (out.cueActive) {
                        out.cueTarget = v->beats[beat].target;
                        out.cueHand = v->beats[beat].hand == TdHand::Any ? -1 : beatHand(v->beats[beat].hand);
                    }
                }
            }
            // A small creep inside the window so the anim actually arrives at the hold point.
            targetRate = atHold ? 0.0f : (cfg.beatRate * e > cfg.creepRate ? cfg.beatRate * e : cfg.creepRate);
            worldScale = cfg.holdWorld + (cfg.worldSlow - cfg.holdWorld) * e;
            // Slowing down follows the ease exactly (so it lands on the hold point); speeding back
            // up after an action is smoothed a little.
            if (targetRate < rate) rate = targetRate;
            else rate += (targetRate - rate) * (cfg.rampUpSec > 1e-4f ? 1.0f - std::exp(-dt / cfg.rampUpSec) : 1.0f);
            float next = animPos + rate * dt;
            if (beat < v->beatCount && next > v->beats[beat].holdAt) next = v->beats[beat].holdAt;
            for (int i = 0; i < v->markerCount; ++i) {
                const uint32_t bit = 1u << i;
                if (!(firedMarkers & bit) && next >= v->markers[i].at) { firedMarkers |= bit; out.markers |= v->markers[i].kind; }
            }
            if (out.markers & (kTdKnee | kTdStomp | kTdElbow | kTdButt | kTdKick)) out.haptic[0] = out.haptic[1] = true;
            animPos = next;
            if (beat >= v->beatCount && animPos >= v->length) {
                // Played to the end: the game kills him now (the game layer backs that up).
                out.finished = true; out.justEnded = true; out.worldScale = 1.0f;
                out.gunHand = gunHand; out.firstHand = firstHand;
                out.enemyShift = shift;   // he stays where he was drawn to
                reset();
                return out;
            }
        }

        // Reach: slide him so the cue target sits within reachCm of the eye (horizontally), never
        // closer than minGapCm. Targets are measured where he is now, i.e. with the shift applied.
        // His own animation also carries him toward the player (lunges, the collapse), so the body
        // gap is enforced every frame, cue or not, and wins over the reach pull.
        {
            float sx = 0.0f, sy = 0.0f;
            if (out.cueActive) {
                // Pulling what the hand already holds needs no reach (the hand's own motion counts),
                // so he is only kept off the eye then, not drawn in.
                bool needReach = true;
                if (beat >= 0 && beat < v->beatCount) {
                    const TdAction a = v->beats[beat].action;
                    if (a == TdAction::Pull && gunHeld) needReach = false;
                    if (a == TdAction::PullDown && headHeld) needReach = false;
                }
                const TdVec t = targetPos(in, out.cueTarget, in.playerPos);
                const float dx = t.x - in.playerPos.x, dy = t.y - in.playerPos.y;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float dz = t.z - in.playerPos.z;
                const float r2 = cfg.reachCm * cfg.reachCm - dz * dz;
                const float reachH = r2 > cfg.minGapCm * cfg.minGapCm ? std::sqrt(r2) : cfg.minGapCm;
                TdVec want = shift;
                if (d > 1e-3f) {
                    const float excess = d > reachH && needReach ? d - reachH : d < cfg.minGapCm ? d - cfg.minGapCm : 0.0f;
                    want.x -= dx / d * excess;
                    want.y -= dy / d * excess;
                }
                const float wl = std::sqrt(want.x * want.x + want.y * want.y);
                if (wl > cfg.maxShiftCm) { want.x *= cfg.maxShiftCm / wl; want.y *= cfg.maxShiftCm / wl; }
                // Drawn in gently; pushed off the eye (the target closer than minGapCm) as fast as
                // the body gap.
                const bool tooClose = d < cfg.minGapCm;
                const float a = tooClose || cfg.shiftTauSec <= 1e-4f ? 1.0f : 1.0f - std::exp(-dt / cfg.shiftTauSec);
                sx = (want.x - shift.x) * a; sy = (want.y - shift.y) * a;
                const float step = std::sqrt(sx * sx + sy * sy),
                            maxStep = (tooClose ? cfg.gapPushCmS : cfg.maxShiftSpeedCmS) * dt;
                if (step > maxStep) { sx *= maxStep / step; sy *= maxStep / step; }
            }
            if (in.nearValid) {
                const float nx = in.nearPos.x + sx - in.playerPos.x, ny = in.nearPos.y + sy - in.playerPos.y;
                const float nd = std::sqrt(nx * nx + ny * ny);
                const float along = nx * sideX + ny * sideY;
                if (nd < cfg.bodyGapCm || along < 0.0f) {
                    // Push straight away from the player, or - if that point has got past the
                    // player's axis - back along the side he started on, so he is never pushed through.
                    float ux = nx, uy = ny, ul = nd;
                    float push = cfg.bodyGapCm - nd;
                    if (along < 1e-3f) { ux = sideX; uy = sideY; ul = 1.0f; push = cfg.bodyGapCm - along; }
                    const float maxPush = cfg.gapPushCmS * dt;
                    if (push > maxPush) push = maxPush;
                    sx += ux / ul * push; sy += uy / ul * push;
                }
            }
            shift.x += sx;
            shift.y += sy;
        }
        out.enemyShift = shift;
        out.phase = phase;
        out.beat = beat;
        out.worldScale = worldScale;
        out.enemyRate = rate;
        out.enemyDilation = worldScale > 1e-4f ? rate / worldScale : 0.0f;
        out.animPos = animPos;
        out.gunHand = gunHand;
        out.firstHand = firstHand;
        return out;
    }
};

} // namespace mevr
