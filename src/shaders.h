#pragma once
inline constexpr char kShaders[] = R"HLSL(
cbuffer Config : register(b0) { uint width; uint height; uint mode; uint quality; uint blockSize; uint3 padding; };
Texture2D<float4> prevImage : register(t0);
Texture2D<float4> nextImage : register(t1);
Texture2D<float4> motionIn : register(t2);
Texture2D<float4> historyImage : register(t5);
RWTexture2D<float4> motionOut : register(u0);
RWTexture2D<float4> imageOut : register(u1);

int2 bounded(int2 p) {
    return clamp(p, int2(0,0), int2(int(width)-1,int(height)-1));
}
float4 tagged(float3 c,int2 p) {
    if(padding.x!=0 && p.x<min(width,64u) && p.y<min(height,24u)){
        if(padding.x==1)return float4(0,1,0,1);
        if(padding.x==2)return float4(0.65,0,1,1);
        if(padding.x==3)return float4(1,1,0,1);
    }
    return float4(c,1);
}
// 0 midpoint, 1/2 thirds, 3/4 outer quarters (4x uses 3,0,4).
float phaseTime(){
    return padding.z==1?1.0/3.0:padding.z==2?2.0/3.0:padding.z==3?0.25:padding.z==4?0.75:0.5;
}
float luminance(float3 c) { return dot(c, float3(0.2126,0.7152,0.0722)); }
float cost(int2 origin, int2 d, int stride) {
    float err = 0;
    [unroll] for(int y=0;y<4;y++)
    [unroll] for(int x=0;x<4;x++) {
        int2 p = origin + int2(x*stride+stride/2,y*stride+stride/2);
        float a = luminance(prevImage.Load(int3(bounded(p-d),0)).rgb);
        float b = luminance(nextImage.Load(int3(bounded(p+d),0)).rgb);
        err += abs(a-b);
    }
    return err/16.0;
}
[numthreads(8,8,1)]
void Estimate(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (width+blockSize-1)/blockSize || id.y >= (height+blockSize-1)/blockSize) return;
    int2 origin = int2(id.xy)*int(blockSize);
    int2 best = int2(0,0);
    float residual = cost(origin,best,int(blockSize)/4);
    float score = residual;
    // Fermi-oriented fast path: skip the search for essentially stationary blocks.
    if(quality==0 && residual<0.001){motionOut[id.xy]=float4(0,0,residual,1);return;}
    int radius=quality==0?8:quality==1?12:16;
    int step=quality==2?2:4;
    [loop] for(int dy=-radius;dy<=radius;dy+=step)
    [loop] for(int dx=-radius;dx<=radius;dx+=step) {
        int2 d = int2(dx,dy);
        if(dx==0&&dy==0)continue; // already evaluated above
        float r = cost(origin,d,int(blockSize)/4);
        float s = r + 0.0002 * float(abs(dx)+abs(dy));
        if (s < score) { score=s; residual=r; best=d; }
    }
    if((padding.y&2u)!=0 && residual>=0.001){
        int2 center=best;
        [loop] for(int dy=-2;dy<=2;dy+=2)
        [loop] for(int dx=-2;dx<=2;dx+=2){
            int2 d=center+int2(dx,dy);
            if(any(abs(d)>radius))continue;
            float r=cost(origin,d,int(blockSize)/4);
            // Stabilize near-ties when refining a coarse match.
            float s=r+0.0002*float(abs(d.x)+abs(d.y))+0.0001*float(abs(dx)+abs(dy));
            if(s<score){score=s;residual=r;best=d;}
        }
    }
    motionOut[id.xy] = float4(float2(best),residual,1.0);
}
// Fixed 32-pixel performance blocks, 32 threads/group (one NVIDIA warp).
// Preserve the generic candidate order, residual and penalty; no quality relaxation.
[numthreads(8,4,1)]
void EstimateFast(uint3 id : SV_DispatchThreadID) {
    if(id.x >= (width+31)/32 || id.y >= (height+31)/32)return;
    int2 origin=int2(id.xy)*32;
    int2 best=int2(0,0);
    float residual=cost(origin,best,8);
    float score=residual;
    if(residual<0.001){motionOut[id.xy]=float4(0,0,residual,1);return;}
    [loop] for(int dy=-8;dy<=8;dy+=4)
    [loop] for(int dx=-8;dx<=8;dx+=4){
        if(dx==0&&dy==0)continue;
        int2 d=int2(dx,dy);
        float r=cost(origin,d,8);
        float candidate=r+0.0002*float(abs(dx)+abs(dy));
        if(candidate<score){score=candidate;residual=r;best=d;}
    }
    motionOut[id.xy]=float4(float2(best),residual,1.0);
}
// 1 motion block per group, 25 candidates evaluated in parallel; only the
// 11x11 four-pixel lattice used by the original estimator is cached.
groupshared float tileA[121],tileB[121],candidateCost[25];
[numthreads(32,1,1)]
void EstimateCache(uint3 group:SV_GroupID,uint3 lane:SV_GroupThreadID){
    if(group.x>=(width+31)/32||group.y>=(height+31)/32)return;
    int2 origin=int2(group.xy)*32;
    for(uint i=lane.x;i<121;i+=32){
        int2 p=origin+int2(int(i%11)*4-4,int(i/11)*4-4);
        tileA[i]=luminance(prevImage.Load(int3(bounded(p),0)).rgb);
        tileB[i]=luminance(nextImage.Load(int3(bounded(p),0)).rgb);
    }
    GroupMemoryBarrierWithGroupSync();
    if(lane.x<25){
        int2 d=int2(int(lane.x%5)-2,int(lane.x/5)-2);
        float err=0;
        [unroll]for(int y=0;y<4;y++)[unroll]for(int x=0;x<4;x++){
            int2 p=int2(2+x*2,2+y*2);
            int2 a=p-d,b=p+d;
            err+=abs(tileA[a.y*11+a.x]-tileB[b.y*11+b.x]);
        }
        candidateCost[lane.x]=err/16.0;
    }
    GroupMemoryBarrierWithGroupSync();
    if(lane.x==0){
        int2 best=int2(0,0);float residual=candidateCost[12],score=residual;
        if(residual>=0.001){
            [loop]for(int i=0;i<25;++i){
                if(i==12)continue;int2 d=int2(i%5-2,i/5-2)*4;
                float r=candidateCost[i],s=r+0.0002*float(abs(d.x)+abs(d.y));
                if(s<score){score=s;residual=r;best=d;}
            }
        }
        motionOut[group.xy]=float4(float2(best),residual,1);
    }
}
float matchCost(int2 a,int2 b){
    float e=0;
    e+=abs(luminance(prevImage.Load(int3(bounded(a),0)).rgb)-luminance(nextImage.Load(int3(bounded(b),0)).rgb));
    e+=abs(luminance(prevImage.Load(int3(bounded(a+int2(-2,0)),0)).rgb)-luminance(nextImage.Load(int3(bounded(b+int2(-2,0)),0)).rgb));
    e+=abs(luminance(prevImage.Load(int3(bounded(a+int2(2,0)),0)).rgb)-luminance(nextImage.Load(int3(bounded(b+int2(2,0)),0)).rgb));
    e+=abs(luminance(prevImage.Load(int3(bounded(a+int2(0,-2)),0)).rgb)-luminance(nextImage.Load(int3(bounded(b+int2(0,-2)),0)).rgb));
    e+=abs(luminance(prevImage.Load(int3(bounded(a+int2(0,2)),0)).rgb)-luminance(nextImage.Load(int3(bounded(b+int2(0,2)),0)).rgb));
    return e;
}
// Object edges cross motion blocks. Where neighbouring blocks disagree, let each pixel
// take the vector that matches best around it. Uniform areas cost three extra loads.
float4 edgeVector(int2 p,int2 blockId,float4 own,float t){
    int size=int(blockSize);int2 inside=p-blockId*size;
    int2 side=int2(inside.x<size/2?-1:1,inside.y<size/2?-1:1);
    int2 last=int2((int(width)+size-1)/size,(int(height)+size-1)/size)-1;
    float4 near0=motionIn.Load(int3(clamp(blockId+int2(side.x,0),int2(0,0),last),0));
    float4 near1=motionIn.Load(int3(clamp(blockId+int2(0,side.y),int2(0,0),last),0));
    float4 near2=motionIn.Load(int3(clamp(blockId+side,int2(0,0),last),0));
    [branch] if(all(near0.xy==own.xy)&&all(near1.xy==own.xy)&&all(near2.xy==own.xy))return own;
    float4 options[4]={own,near0,near1,near2};
    float4 best=own;float lowest=1e9;
    [loop] for(int k=0;k<4;++k){
        if(options[k].z>=0.12)continue;
        float2 d=options[k].xy;
        float e=matchCost(p-int2(round(d*(2.0*t))),p+int2(round(d*(2.0*(1.0-t)))))+(k==0?0.0:0.01);
        if(e<lowest){lowest=e;best=options[k];}
    }
    return best;
}
[numthreads(16,8,1)]
void Interpolate(uint3 id : SV_DispatchThreadID) {
    if (id.x>=width || id.y>=height) return;
    int2 p=int2(id.xy);
    [branch] if (mode==1) {
        // Supported block sizes are 16 and 32. Avoid per-pixel integer division.
        int2 blockId=(blockSize==32)?(p>>5):(p>>4);
        float4 m=motionIn.Load(int3(blockId,0));
        float t=phaseTime();
        [branch] if((padding.y&16u)!=0)m=edgeVector(p,blockId,m,t);
        [branch] if (m.z<0.12) {
            int2 d=int2(m.xy);
            // Phase zero retains the exact 2x integer motion path.
            int2 da=d,db=d;
            if(padding.z!=0){
                da=int2(round(float2(d)*(2.0*t)));
                db=int2(round(float2(d)*(2.0*(1.0-t))));
            }
            float4 a=prevImage.Load(int3(bounded(p-da),0));
            float4 b=nextImage.Load(int3(bounded(p+db),0));
            // Near the border only one frame contains the pixel. Do not blend in a stretched edge.
            int2 pa=p-da,pb=p+db;bool lostA=any(pa!=bounded(pa)),lostB=any(pb!=bounded(pb));
            // A moving pixel must not borrow from the weapon or HUD that covers its source.
            [branch] if(blockSize==16&&dot(m.xy,m.xy)>64){
                float2 atA=motionIn.Load(int3(bounded(pa)>>4,0)).xy,atB=motionIn.Load(int3(bounded(pb)>>4,0)).xy;
                float limit=0.25*dot(m.xy,m.xy);
                bool hideA=dot(atA,atA)<limit&&dot(atA-m.xy,atA-m.xy)>limit,hideB=dot(atB,atB)<limit&&dot(atB-m.xy,atB-m.xy)>limit;
                if(!(lostA||hideA)||!(lostB||hideB)){lostA=lostA||hideA;lostB=lostB||hideB;}
                else {imageOut[id.xy]=tagged(nextImage.Load(int3(p,0)).rgb,p);return;}
            }
            [branch] if(lostA!=lostB){imageOut[id.xy]=tagged(lostA?b.rgb:a.rgb,p);return;}
            // Optional conservative occlusion heuristic, not an optical-flow visibility proof.
            if((padding.y&4u)!=0){
                float3 channelDelta=abs(a.rgb-b.rgb);
                float disagreement=max(abs(luminance(a.rgb)-luminance(b.rgb)),
                    0.60*max(channelDelta.r,max(channelDelta.g,channelDelta.b)));
                // Preserve stationary high-contrast detail inside a moving block.
                // Three samples must agree at the original pixel.
                if((padding.y&8u)!=0 && any(d!=0)){
                    float3 fixedNow=nextImage.Load(int3(p,0)).rgb;
                    float3 fixedPrev=prevImage.Load(int3(p,0)).rgb;
                    float3 fixedOld=historyImage.Load(int3(p,0)).rgb;
                    float3 variation=max(abs(fixedNow-fixedPrev),abs(fixedOld-fixedPrev));
                    float3 rightPixel=nextImage.Load(int3(bounded(p+int2(1,0)),0)).rgb;
                    float3 belowPixel=nextImage.Load(int3(bounded(p+int2(0,1)),0)).rgb;
                    float contrast=max(abs(luminance(rightPixel)-luminance(fixedNow)),
                                       abs(luminance(belowPixel)-luminance(fixedNow)));
                    if(all(variation<0.009)&&contrast>0.18){
                        imageOut[id.xy]=tagged(fixedNow,p);return;
                    }
                }
                if((padding.y&8u)!=0){
                    float3 older=historyImage.Load(int3(bounded(p-da-2*d),0)).rgb;
                    disagreement=max(disagreement,0.5*abs(luminance(older)-luminance(a.rgb)));
                }
                if(disagreement>lerp(0.25,0.15,saturate(m.z/0.12))){float3 chosen=t<0.5?a.rgb:b.rgb;imageOut[id.xy]=tagged(chosen,p);return;}
            }
            imageOut[id.xy]=tagged(lerp(a,b,t).rgb,p);
            return;
        }
        // Optional temporal fallback. This is blending, not motion reconstruction.
        if((padding.y&1u)!=0){
            float3 a=prevImage.Load(int3(p,0)).rgb;
            float3 b=nextImage.Load(int3(p,0)).rgb;
            imageOut[id.xy]=tagged(lerp(a,b,t),p);
            return;
        }
    }
    // A low-confidence first-third frame should not jump ahead to the next endpoint.
    // Midpoint and second-third retain the conservative next-endpoint fallback.
    if(mode==1 && (padding.z==1||padding.z==3)){imageOut[id.xy]=tagged(prevImage.Load(int3(p,0)).rgb,p);return;}
    imageOut[id.xy]=tagged(nextImage.Load(int3(p,0)).rgb,p);
}

// Source GPU downsampling, before PCIe readback. Store BGRA bytes in an RGBA UAV.
SamplerState linearClamp : register(s0);
Texture2D<float4> scaleInput : register(t3);
RWTexture2D<float4> scaleOutput : register(u2);
[numthreads(16,8,1)]
void Downsample(uint3 id:SV_DispatchThreadID){
    if(id.x>=width||id.y>=height)return;
    float2 uv=(float2(id.xy)+0.5)/float2(width,height);
    float4 v=scaleInput.SampleLevel(linearClamp,uv,0);
    scaleOutput[id.xy]=float4(v.bgr,1);
}

// FG adapter post-processing. No source adapter transfers at the expanded resolution.
Texture2D<float4> postInput : register(t4);
RWTexture2D<float4> postOutput : register(u3);
float3 postSample(float2 p,int2 hi){
    return postInput.SampleLevel(linearClamp,(p+0.5)/float2(hi+1),0).rgb;
}
[numthreads(16,8,1)]
void PostProcess(uint3 id:SV_DispatchThreadID){
    if(id.x>=width||id.y>=height)return;
    uint iw,ih;postInput.GetDimensions(iw,ih);
    int2 hi=int2(iw,ih)-1;
    float2 p=(float2(id.xy)+0.5)*float2(iw,ih)/float2(width,height)-0.5;
    float3 c=postSample(p,hi);
    if(mode!=0){
        float3 a=postSample(p+float2(-1,0),hi),b=postSample(p+float2(1,0),hi);
        float3 u=postSample(p+float2(0,-1),hi),v=postSample(p+float2(0,1),hi);
        float3 lo=min(c,min(min(a,b),min(u,v))),high=max(c,max(max(a,b),max(u,v)));
        c=clamp(c+0.20*(c-(a+b+u+v)*0.25),lo,high);
    }
    postOutput[id.xy]=float4(saturate(c),1);
}
)HLSL";
