#pragma once
inline constexpr char kShaders[] = R"HLSL(
cbuffer Config : register(b0) { uint width; uint height; uint mode; uint quality; };
Texture2D<float4> prevImage : register(t0);
Texture2D<float4> nextImage : register(t1);
Texture2D<float4> motionIn : register(t2);
RWTexture2D<float4> motionOut : register(u0);
RWTexture2D<float4> imageOut : register(u1);

int2 bounded(int2 p) {
    return clamp(p, int2(0,0), int2(int(width)-1,int(height)-1));
}
float luminance(float3 c) { return dot(c, float3(0.2126,0.7152,0.0722)); }
float cost(int2 origin, int2 d) {
    float err = 0;
    [unroll] for(int y=2;y<16;y+=4)
    [unroll] for(int x=2;x<16;x+=4) {
        int2 p = origin + int2(x,y);
        float a = luminance(prevImage.Load(int3(bounded(p-d),0)).rgb);
        float b = luminance(nextImage.Load(int3(bounded(p+d),0)).rgb);
        err += abs(a-b);
    }
    return err/16.0;
}
[numthreads(8,8,1)]
void Estimate(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (width+15)/16 || id.y >= (height+15)/16) return;
    int2 origin = int2(id.xy)*16;
    int2 best = int2(0,0);
    float residual = cost(origin,best);
    float score = residual;
    int radius=quality==0?8:quality==1?12:16;
    int step=quality==2?2:4;
    [loop] for(int dy=-radius;dy<=radius;dy+=step)
    [loop] for(int dx=-radius;dx<=radius;dx+=step) {
        int2 d = int2(dx,dy);
        float r = cost(origin,d);
        float s = r + 0.0002 * float(abs(dx)+abs(dy));
        if (s < score) { score=s; residual=r; best=d; }
    }
    motionOut[id.xy] = float4(float2(best),residual,1.0);
}
[numthreads(16,8,1)]
void Interpolate(uint3 id : SV_DispatchThreadID) {
    if (id.x>=width || id.y>=height) return;
    int2 p=int2(id.xy);
    float4 result=nextImage.Load(int3(p,0));
    if (mode==1) {
        float4 m=motionIn.Load(int3(p/16,0));
        if (m.z<0.12) {
            int2 d=int2(m.xy);
            float4 a=prevImage.Load(int3(bounded(p-d),0));
            float4 b=nextImage.Load(int3(bounded(p+d),0));
            result=lerp(a,b,0.5);
        }
    }
    imageOut[id.xy]=float4(result.rgb,1.0);
}
)HLSL";
