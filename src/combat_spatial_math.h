#pragma once
#include <cmath>

// Distances are metres. A small tolerance makes a thin pistol selectable without
// requiring pixel-perfect head aim. Fifteen degrees includes a pistol slightly
// below the center of the view while retaining the two-metre distance limit.
inline float CombatGazeScore(float forward,float sideSquared,float distance)
{
    if(!std::isfinite(forward) || !std::isfinite(sideSquared) || !std::isfinite(distance) ||
        forward<=0 || distance>2.0f || distance<0.05f || sideSquared<0) return -1;
    const float radius=forward*0.267949f>0.12f?forward*0.267949f:0.12f;
    if(sideSquared>radius*radius) return -1;
    return sideSquared/(distance*distance)+distance*0.002f;
}

inline float CombatSegmentDistanceSquared(const float point[3],const float from[3],const float to[3])
{
    float length=0,dot=0;
    for(int i=0;i<3;++i){const float d=to[i]-from[i];length+=d*d;dot+=(point[i]-from[i])*d;}
    float t=length>1e-8f?dot/length:0; t=t<0?0:(t>1?1:t);
    float result=0;
    for(int i=0;i<3;++i){const float d=point[i]-from[i]-(to[i]-from[i])*t;result+=d*d;}
    return result;
}

// Hand-reach pickup (2026-12-03). Distances are metres, from the tracked grip to the gun's
// visible centre. The allowance grows with the gun's size so a rifle can be taken by the stock
// or the barrel, not only at its middle; a pistol needs the hand on it. Returns -1 when out of
// reach, else 0..1 (smaller is closer, relative to that gun's allowance).
inline float CombatReachAllowance(float radius)
{
    const float r=std::isfinite(radius)?(radius<0?0:(radius>0.6f?0.6f:radius)):0;
    return 0.16f+0.5f*r;
}
inline float CombatReachScore(float distance,float radius)
{
    if(!std::isfinite(distance) || distance<0) return -1;
    const float allowance=CombatReachAllowance(radius);
    return distance>allowance ? -1 : distance/allowance;
}
// Hand-on-gun test against the gun's render box (2026-12-03): "a hand on the gun" anywhere along it,
// so a rifle is taken by the stock as readily as by the grip. gap = metres from the grip to the box
// (0 inside it); in reach within kCombatGrabGap. The score adds a small share of the distance to the
// box centre so, of two boxes the hand is inside, the gun it is nearer the middle of wins.
constexpr float kCombatGrabGap=0.12f;
inline float CombatBoxGap(float dx,float dy,float dz,float ex,float ey,float ez)
{
    auto axis=[](float d,float e){const float a=(d<0?-d:d)-(e>0?e:0);return a>0?a:0.0f;};
    const float x=axis(dx,ex),y=axis(dy,ey),z=axis(dz,ez);
    return std::sqrt(x*x+y*y+z*z);
}
inline float CombatGrabScore(float gap,float centre)
{
    if(!std::isfinite(gap)||gap<0||gap>kCombatGrabGap||!std::isfinite(centre)) return -1;
    return gap/kCombatGrabGap+0.1f*(centre<1?centre:1);
}
