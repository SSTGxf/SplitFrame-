Texture2D<float4> scene : register(t0);
Texture2D<float4> delta : register(t1);
Texture2D<float4> guide : register(t2);
Texture2D<float> depthNow : register(t3);
float4 vs(uint id:SV_VertexID):SV_Position {
    return float4(id==2?3:-1,id==1?3:-1,0,1);
}
float4 ps(float4 p:SV_Position):SV_Target {
    uint w,h;scene.GetDimensions(w,h);
    float4 src=scene.Load(int3(int2(p.xy),0));
    float z=depthNow.Load(int3(int2(p.xy),0));
    if(!(z>0 && z<1))return src;
    uint gw,gh;delta.GetDimensions(gw,gh);
    float2 uv=p.xy*float2(gw,gh)/float2(w,h)-.5;
    int2 origin=int2(floor(uv));
    float2 f=frac(uv);
    float3 sum=0;
    // Reject mismatched surfaces without renormalizing weak matches.
    [unroll] for(int i=0;i<4;++i){
        int2 offset=int2(i&1,i>>1);
        int3 q=int3(clamp(origin+offset,int2(0,0),int2(gw,gh)-1),0);
        float4 prev=guide.Load(q),v=delta.Load(q);
        float distanceNow=.1/(.0001+.9999*(prev.a>.5?z:1-z));
        float dz=abs(v.a-distanceNow)/distanceNow;
        float3 dc=src.rgb-prev.rgb;
        float2 weight=lerp(1-f,f,float2(offset));
        float confidence=(1-smoothstep(.012,.075,dz))*(1-smoothstep(.004,.065,dot(dc,dc)));
        sum+=v.rgb*(weight.x*weight.y*confidence);
    }
    return float4(saturate(src.rgb+clamp(sum,-.14,.14)),src.a);
}
