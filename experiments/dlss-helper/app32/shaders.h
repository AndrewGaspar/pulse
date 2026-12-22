#pragma once

static const char* kVs = R"(
float4 px : register(c0);
struct V { float4 p : POSITION; float2 t : TEXCOORD0; };
V main(float4 p : POSITION, float2 t : TEXCOORD0) {
  V o;
  o.p = float4(p.x - px.x, p.y + px.y, 0.5, 1.0);  // D3D9 pixel centres
  o.t = t;
  return o;
}
)";

// --- Stage 1: a pattern that every transport step must carry bit for bit ---------------------------
// All values are small integers or quarters, exact in FP16.
#define PATTERN_HLSL R"(
float4 size : register(c0);   // width, height
float4 fr : register(c1);     // frame % 1024
float wrap(float v, float m) { return v - m * floor(v / m); }
float4 patColor(float2 xy, float n) {
  return float4(wrap(xy.x + 3.0 * xy.y + 7.0 * n, 1024.0), wrap(5.0 * xy.x + xy.y + n, 1024.0),
                wrap(xy.y + 11.0 * n, 512.0), wrap(xy.x + n, 256.0));
}
float patDepth(float2 xy, float n) { return wrap(7.0 * xy.x + 3.0 * xy.y + n, 4096.0); }  // times 1/4096
float2 patMotion(float2 xy, float n) {                                                    // times 1/4
  return float2(wrap(xy.x + n, 512.0) - 256.0, wrap(xy.y + 2.0 * n, 512.0) - 256.0);
}
)"

static const char* kPatternPs = PATTERN_HLSL R"(
struct O { float4 c : COLOR0; float4 d : COLOR1; float4 m : COLOR2; };
O main(float2 t : TEXCOORD0) {
  float2 xy = floor(t * size.xy);
  O o;
  o.c = patColor(xy, fr.x);
  o.d = patDepth(xy, fr.x) / 4096.0;
  o.m = float4(patMotion(xy, fr.x) / 4.0, 0.0, 0.0);
  return o;
}
)";

// Passes only the pixels that hold exactly the expected result; an occlusion query counts them.
static const char* kVerifyPs = PATTERN_HLSL R"(
sampler2D result : register(s0);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  float2 xy = floor(t * size.xy);
  float4 c = patColor(xy, fr.x);
  float d = patDepth(xy, fr.x);
  float2 m = patMotion(xy, fr.x);
  float4 want = float4(c.r + m.x, c.g + wrap(d, 512.0), c.b * 2.0 + m.y, fr.x);
  float4 diff = abs(tex2D(result, t) - want);
  clip(0.001 - (diff.x + diff.y + diff.z + diff.w));
  return float4(want.rgb / 1024.0, 1.0);
}
)";

// The helper's transformation done here, for the run without a helper.
static const char* kLocalPs = R"(
sampler2D color : register(s0);
sampler2D depth : register(s1);
sampler2D motion : register(s2);
float4 fr : register(c1);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  float4 c = tex2D(color, t);
  float d = tex2D(depth, t).r * 4096.0;
  float2 m = tex2D(motion, t).rg * 4.0;
  return float4(c.r + m.x, c.g + d - 512.0 * floor(d / 512.0), c.b * 2.0 + m.y, fr.x);
}
)";

static const char* kLoadPs = R"(
float4 k : register(c1);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  float4 v = float4(t, t.yx) + k;
  [unroll] for (int i = 0; i < 48; ++i) v = frac(v * v.yzwx * 3.7 + v.wxyz + 0.13);
  return v * 0.01;
}
)";

// --- Stages 3 and 4: an analytic scene, one sample per pixel, with exact depth and motion -----------
#define SCENE_HLSL R"(
float4 size : register(c0);      // width, height, jitter x, jitter y (pixels, y down)
float4 cam : register(c1);       // position, focal length in pixels
float4 right : register(c2);
float4 up : register(c3);
float4 fwd : register(c4);       // w: near plane
float4 pcam : register(c5);
float4 pright : register(c6);
float4 pup : register(c7);
float4 pfwd : register(c8);
float4 ball[4] : register(c10);  // centre, radius
float4 pball[4] : register(c14); // the same one frame ago
float4 opt : register(c18);      // x: output scale

float3 shadeGround(float3 p, float dist) {
  float2 cell = floor(p.xz);
  float odd = frac((cell.x + cell.y) * 0.5) * 2.0;
  float3 c = lerp(float3(0.10, 0.12, 0.16), float3(0.42, 0.40, 0.36), odd);
  float2 g = frac(p.xz * 4.0);
  if (g.x < 0.06 || g.y < 0.06) c = float3(0.9, 0.75, 0.3);
  return lerp(float3(0.35, 0.5, 0.8), c, exp(-dist * 0.03));
}
float3 sky(float3 d) { return lerp(float3(0.35, 0.5, 0.8), float3(0.05, 0.12, 0.4), saturate(d.y * 2.5)); }

struct Hit { float t; float3 color; float3 prev; };

Hit trace(float2 pix) {
  float2 s = (pix - size.xy * 0.5) / cam.w;
  float3 d = normalize(fwd.xyz + right.xyz * s.x - up.xyz * s.y);
  Hit h;
  h.t = 100000.0;
  h.color = sky(d);
  float3 o = cam.xyz;
  h.prev = o + d * h.t;
  float tg = -o.y / min(d.y, -0.00001);
  if (d.y < -0.001 && tg < h.t) {
    h.t = tg;
    h.prev = o + d * tg;
    h.color = shadeGround(h.prev, tg);
  }
  // A fence of thin bars.
  float tf = (9.0 - o.z) / d.z;
  float3 pf = o + d * tf;
  if (tf > 0.0 && tf < h.t && pf.y > 0.0 && pf.y < 1.7 && (frac(pf.x * 3.0) < 0.07 || pf.y > 1.66)) {
    h.t = tf;
    h.prev = pf;
    h.color = float3(0.02, 0.02, 0.02) + 0.5 * (frac(pf.x * 3.0) < 0.02);
  }
  [unroll] for (int i = 0; i < 4; ++i) {
    float3 oc = o - ball[i].xyz;
    float b = dot(oc, d);
    float disc = b * b - dot(oc, oc) + ball[i].w * ball[i].w;
    float tb = -b - sqrt(max(disc, 0.0));
    if (disc > 0.0 && tb > 0.0 && tb < h.t) {
      float3 p = o + d * tb;
      float3 n = (p - ball[i].xyz) / ball[i].w;
      float3 l = float3(0.48, 0.77, -0.42);
      float stripe = frac(n.y * 9.0) < 0.5;
      float3 alb = lerp(float3(0.75, 0.12, 0.08), float3(0.9, 0.9, 0.85), stripe);
      alb = lerp(alb, alb.bgr, frac(i * 0.5) * 2.0);
      float spec = pow(saturate(dot(reflect(d, n), l)), 60.0);
      h.t = tb;
      h.color = alb * (0.12 + 0.88 * saturate(dot(n, l))) + 6.0 * spec;
      h.prev = p - ball[i].xyz + pball[i].xyz;
    }
  }
  return h;
}
)"

static const char* kScenePs = SCENE_HLSL R"(
struct O { float4 c : COLOR0; float4 d : COLOR1; float4 m : COLOR2; };
O main(float2 t : TEXCOORD0) {
  float2 pix = floor(t * size.xy) + 0.5;
  float2 at = pix - size.zw;  // the picture is moved by +jitter, so the sample sits at -jitter
  Hit h = trace(at);
  O o;
  o.c = float4(h.color, 1.0);
  float2 s = (at - size.xy * 0.5) / cam.w;
  float z = h.t / length(float3(s, 1.0));
  o.d = 1.0 - fwd.w / z;
  float3 q = h.prev - pcam.xyz;
  float qz = dot(q, pfwd.xyz);
  float2 was = float2(dot(q, pright.xyz), -dot(q, pup.xyz)) / qz * pcam.w + size.xy * 0.5;
  o.m = float4(was - at, 0.0, 0.0);
  return o;
}
)";

static const char* kSampleScenePs = SCENE_HLSL R"(
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  return float4(trace(floor(t * size.xy) + 0.5 - size.zw).color * opt.x, opt.x);
}
)";

static const char* kTonePs = R"(
sampler2D src : register(s0);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  float3 c = max(tex2D(src, t).rgb, 0.0);
  c = 1.25 * c / (1.0 + c);
  return float4(pow(saturate(c), 1.0 / 2.2), 1.0);
}
)";

// PQ (SMPTE ST 2084) with 1.0 at 203 nits, for HDR frame generation input.
static const char* kPqPs = R"(
sampler2D src : register(s0);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
  float3 c = saturate(max(tex2D(src, t).rgb, 0.0) * (203.0 / 10000.0));
  float3 p = pow(c, 0.1593017578125);
  return float4(pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375), 1.0);
}
)";

static const char* kCopyPs = R"(
sampler2D src : register(s0);
float4 main(float2 t : TEXCOORD0) : COLOR0 { return tex2D(src, t); }
)";
