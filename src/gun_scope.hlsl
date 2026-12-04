// gun_scope.hlsl - source of gun_scope_shaders.h (the Barrett M95 VR scope lens pass).
// Rebuild the header with tools/build-scope-shaders.ps1 after editing; the DLL never compiles
// shaders at runtime.
//
// The lens is drawn as a TELESCOPE, not a picture glued to the screen: every pixel on the lens
// is looked up along the direction the eye really sees through it (relative to the optical axis),
// narrowed by the magnification. Head roll and rifle cant therefore leave the image level with
// the world, exactly as a real scope does; only the reticle turns with the rifle.

cbuffer ScopeCB : register(b0)
{
    float2 lensCenter;   // screen uv of the ocular lens centre
    float2 lensRadius;   // ocular lens radius in screen uv (x, y)
    float2 aimUV;        // screen uv of the optical axis (its direction at infinity)
    float2 parallax;     // eye offset from the axis, normalised by the eye box (screen axes)
    float  zoom;         // < 0: objective camera through texMap; > 0: magnify the eye image by this
    float  visibility;   // 0..1 how well the eye sits behind the eyepiece
    float  cosRoll;      // reticle orientation: the rifle's roll as drawn on screen
    float  sinRoll;
    float4 texMap;       // objective camera: tex = 0.5 + (dot(texMap.xy, a), dot(texMap.zw, a)), a = uv - aimUV
};

Texture2D    EyeTex      : register(t0);
SamplerState LinearClamp : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

// One full-screen triangle from SV_VertexID; no vertex buffer.
VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    const float2 t = float2((id << 1) & 2, id & 2);
    o.pos = float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv  = t;
    return o;
}

// The objective camera renders scene-linear HDR; tone map it like the eye image (ACES fit).
float3 ScopeTonemap(float3 c)
{
    const float3 x = max(c, 0.0) * 1.15;
    const float3 m = min((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 1.0);
    return pow(m, 1.0 / 2.2);
}

float Inside01(float2 t)
{
    return (t.x >= 0.002 && t.y >= 0.002 && t.x <= 0.998 && t.y <= 0.998) ? 1.0 : 0.0;
}

float4 PSMain(VSOut i) : SV_Target
{
    const float2 rad = max(lensRadius, 1e-4);
    const float2 n   = (i.uv - lensCenter) / rad;     // lens units, screen axes
    const float  r   = length(n);
    if (r > 1.08) discard;

    const float vis  = saturate(visibility);
    const float ring = smoothstep(0.95, 0.99, r) * (1.0 - smoothstep(1.03, 1.08, r));
    if (r > 0.99) return float4(0.02, 0.02, 0.025, ring * vis * 0.96);   // the tube's black rim

    const float2 a = i.uv - aimUV;                    // screen offset from the optical axis
    float3 col;
    if (zoom < 0.0) {
        const float2 t = 0.5 + float2(dot(texMap.xy, a), dot(texMap.zw, a));
        col = Inside01(t) * ScopeTonemap(EyeTex.SampleLevel(LinearClamp, saturate(t), 0).rgb);
    } else {
        const float2 t = aimUV + a / max(zoom, 1.0);
        col = Inside01(t) * EyeTex.SampleLevel(LinearClamp, saturate(t), 0).rgb;
    }
    col *= float3(0.97, 1.01, 0.99);                  // faint coating tint

    // Reticle: centred on the optical axis (it sits in the focal plane), turning with the rifle.
    const float2 q  = a / rad;
    const float  rx = dot(q, float2(cosRoll, sinRoll));
    const float  ry = q.y * cosRoll - q.x * sinRoll;
    const float  ax = abs(rx), ay = abs(ry);
    const float tickX = (abs(ax - 0.16) <= 0.006 ? 1.0 : 0.0) + (abs(ax - 0.32) <= 0.006 ? 1.0 : 0.0) +
                        (abs(ax - 0.48) <= 0.006 ? 1.0 : 0.0);
    const float tickY = (abs(ay - 0.16) <= 0.006 ? 1.0 : 0.0) + (abs(ay - 0.32) <= 0.006 ? 1.0 : 0.0) +
                        (abs(ay - 0.48) <= 0.006 ? 1.0 : 0.0);
    float ret = (ay <= 0.0055 ? 1.0 : 0.0) + (ax <= 0.0055 ? 1.0 : 0.0)          // fine cross
              + (ax >= 0.48 ? 1.0 : 0.0) * (ay <= 0.02 ? 1.0 : 0.0)              // heavy posts
              + (ay >= 0.48 ? 1.0 : 0.0) * (ax <= 0.02 ? 1.0 : 0.0)
              + tickX * (ay <= 0.024 ? 1.0 : 0.0)                                  // mil ticks
              + tickY * (ax <= 0.024 ? 1.0 : 0.0);
    ret = min(ret, 1.0) * 0.94;
    col = lerp(col, 0.01, ret);

    const float dotW = (1.0 - smoothstep(0.008, 0.018, length(q))) * 0.88;     // lit centre dot
    col = lerp(col, float3(0.95, 0.12, 0.08), dotW);

    // Exit pupil: an eye off the axis sees the scope shadow close in from that side.
    const float pe    = length(n - parallax * 0.55);
    const float pupil = 1.0 - smoothstep(0.68, 1.0, pe);
    const float edge  = (1.0 - smoothstep(0.86, 0.99, r)) * 0.75 + 0.25;
    col *= pupil * edge;

    const float body = 1.0 - smoothstep(0.94, 0.995, r);
    return float4(col, saturate(body * vis + ring * vis * 0.96));
}
