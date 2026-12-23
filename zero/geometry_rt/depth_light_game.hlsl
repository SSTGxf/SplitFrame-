// Runs on the game's GPU: shrink depth and color before the link, blend the light after it.
Texture2D<float4> scene : register(t0);
Texture2D<float4> light : register(t1);
Texture2D<float4> smallColor : register(t2);
Texture2D<float> depthNow : register(t3);
Texture2D<float> smallDepth : register(t4);
float4 vs(uint id:SV_VertexID):SV_Position{return float4(id==2?3:-1,id==1?3:-1,0,1);}
struct Small { float depth:SV_Target0; float4 color:SV_Target1; };
cbuffer Shrink : register(b0) { uint2 small; uint2 pad; };
Small shrink(float4 p:SV_Position){
    uint w,h;scene.GetDimensions(w,h);
    uint2 q=(2*uint2(p.xy)+1)*uint2(w,h)/(2*small);
    float z=depthNow.Load(int3(q,0));
    Small o;o.depth=z>0&&z<1?min(z,1-z):0;o.color=scene.Load(int3(q,0));return o;
}
float distanceOf(float x){return .1/(.0001+.9999*x);}
float4 blend(float4 p:SV_Position):SV_Target{
    uint w,h;scene.GetDimensions(w,h);float4 src=scene.Load(int3(int2(p.xy),0));
    float z=depthNow.Load(int3(int2(p.xy),0));if(!(z>0&&z<1))return src;
    float here=distanceOf(min(z,1-z));
    uint gw,gh;light.GetDimensions(gw,gh);
    float2 uv=p.xy*float2(gw,gh)/float2(w,h)-.5;int2 base=int2(floor(uv));float2 f=uv-base;
    float3 sum=0;
    // Mismatched surfaces lose their share instead of borrowing a neighbour's light.
    [unroll] for(int i=0;i<4;++i){
        int2 k=int2(i&1,i>>1);int3 q=int3(clamp(base+k,int2(0,0),int2(gw,gh)-1),0);
        float4 v=light.Load(q);float x=smallDepth.Load(q);if(v.a<.5||x<=0)continue;
        float3 change=src.rgb-smallColor.Load(q).rgb;float2 share=lerp(1-f,f,float2(k));
        float trust=(1-smoothstep(.012,.075,abs(distanceOf(x)-here)/here))*(1-smoothstep(.03,.12,dot(change,change)));
        sum+=(v.rgb-.5)*1.2*(share.x*share.y*trust);
    }
    return float4(saturate(src.rgb+clamp(sum*(src.rgb+.05),-.14,.14)),src.a);
}
