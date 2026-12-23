// Lighting for a depth image, designed for a GPU behind a slow link: one small depth and
// color image goes in, one small lighting image comes out, everything else stays here.
//
// The depth grid is the same triangle mesh lighting.h builds on the CPU. In (x, y, 1/z)
// space planes stay planes and rays stay lines, so a min/max pyramid over 1/z is an
// implicit BVH that needs no building on the CPU and no upload.
cbuffer Config : register(b0) { uint2 size; uint level; uint frame; uint2 cells; uint rayCount; uint pad; };
Texture2D<float> depthIn : register(t0);      // min(z, 1-z): works for normal and reversed depth
Texture2D<float4> colorIn : register(t1);
Texture2D<float2> pyramid : register(t2);     // min and max of 1/distance per cell
Texture2D<float> inverseZ : register(t3);
Texture2D<float2> finer : register(t4);
Texture2D<float4> lightIn : register(t5);
Texture2D<float4> normalIn : register(t6);
static const uint TOP=5;
static const float SPAN=.78;

float3 pointAt(int2 q,float w){
    return float3((2*q.x+1-(int)size.x)*SPAN/size.x,((int)size.y-2*q.y-1)*SPAN/size.x,1)/w;
}
bool whole(float a,float b,float c){float lo=min(a,min(b,c)),hi=max(a,max(b,c));return lo>0&&hi<lo*1.20;}

RWTexture2D<float> inverseOut : register(u0);
[numthreads(8,8,1)] void invert(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=size))return;
    float x=depthIn[id.xy];inverseOut[id.xy]=x>0?(.0001+.9999*x)/.1:0;
}
RWTexture2D<float2> boundsOut : register(u0);
[numthreads(8,8,1)] void leaves(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=cells))return;
    float2 o=float2(1e30,-1e30);
    if(all(id.xy+1<size)){
        float a=inverseZ[id.xy],b=inverseZ[id.xy+uint2(1,0)],c=inverseZ[id.xy+uint2(0,1)],d=inverseZ[id.xy+1];
        if(whole(a,b,c)){o.x=min(o.x,min(a,min(b,c)));o.y=max(o.y,max(a,max(b,c)));}
        if(whole(d,b,c)){o.x=min(o.x,min(d,min(b,c)));o.y=max(o.y,max(d,max(b,c)));}
    }
    boundsOut[id.xy]=o;
}
[numthreads(8,8,1)] void reduce(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=max(cells>>level,1)))return;
    uint2 q=id.xy*2;float2 a=finer[q],b=finer[q+uint2(1,0)],c=finer[q+uint2(0,1)],d=finer[q+1];
    boundsOut[id.xy]=float2(min(min(a.x,b.x),min(c.x,d.x)),max(max(a.y,b.y),max(c.y,d.y)));
}

struct Hit { float t; int2 color; float3 normal; };
bool trace(float3 o,float3 d,float reach,out Hit hit){
    hit.t=reach;hit.color=0;hit.normal=0;
    // Stop just before the eye plane, then project both ends onto the grid.
    float te=d.z<0?min(reach,(o.z-.05)/-d.z):reach;
    if(o.z<=.05||te<=0)return false;
    float3 e=o+d*te;float w0=1/o.z,w1=1/e.z,k=.5*size.x/SPAN;
    float2 a=float2(o.x*w0*k+.5*(size.x-1.0),.5*(size.y-1.0)-o.y*w0*k);
    float2 b=float2(e.x*w1*k+.5*(size.x-1.0),.5*(size.y-1.0)-e.y*w1*k)-a;
    float dw=w1-w0;
    float2 safe=float2(abs(b.x)<1e-7?(b.x<0?-1e-7:1e-7):b.x,abs(b.y)<1e-7?(b.y<0?-1e-7:1e-7):b.y);
    float2 s0=(0-a)/safe,s1=(float2(size)-1-a)/safe;
    float s=max(0,max(min(s0.x,s1.x),min(s0.y,s1.y))),last=min(1,min(max(s0.x,s1.x),max(s0.y,s1.y)));
    float2 forward=safe>0?1:0,nudge=(forward*2-1)*2e-4;
    uint l=2;
    [loop] for(uint i=0;i<160&&s<last;i++){
        float scale=float(1u<<l);
        int2 c=clamp(int2(floor((a+b*s+nudge)/scale)),0,int2(max(cells>>l,1))-1);
        float2 out2=((float2(c)+forward)*scale-a)/safe;
        float leave=min(last,max(min(out2.x,out2.y),s+1e-7));
        float wa=w0+dw*s,wb=w0+dw*leave;float2 bound=pyramid.Load(int3(c,l));
        bool touch=max(wa,wb)>=bound.x*.99999&&min(wa,wb)<=bound.y*1.00001;
        if(!touch){s=leave;l=min(l+1,TOP);continue;}
        if(l>0){l--;continue;}
        float A=inverseZ[c],B=inverseZ[c+int2(1,0)],C=inverseZ[c+int2(0,1)],D=inverseZ[c+int2(1,1)];
        float2 p=a+b*s-c,q=a+b*leave-c;float best=1e30;bool second=false;
        if(whole(A,B,C)){
            float f=wa-(A+(B-A)*p.x+(C-A)*p.y),g=wb-(A+(B-A)*q.x+(C-A)*q.y);
            if(f*g<=0&&f!=g){float r=saturate(f/(f-g));float2 at=lerp(p,q,r);if(at.x+at.y<=1.00001)best=lerp(s,leave,r);}
        }
        if(whole(D,B,C)){
            float f=wa-(D+(C-D)*(1-p.x)+(B-D)*(1-p.y)),g=wb-(D+(C-D)*(1-q.x)+(B-D)*(1-q.y));
            if(f*g<=0&&f!=g){float r=saturate(f/(f-g));float2 at=lerp(p,q,r);float h=lerp(s,leave,r);if(at.x+at.y>=.99999&&h<best){best=h;second=true;}}
        }
        if(best<1e29){
            float t=best*te*w1/(w0+dw*best);
            if(t>.0003){
                float3 x=pointAt(c+int2(1,0),B),y=pointAt(c+int2(0,1),C),z=second?pointAt(c+1,D):pointAt(c,A);
                hit.t=t;hit.color=second?c+1:c;hit.normal=normalize(cross(x-z,y-z));
                if(dot(hit.normal,d)>0)hit.normal=-hit.normal;
                return true;
            }
        }
        s=leave;l=1;
    }
    return false;
}

// Diagnostic entry used to check the tracer against ZERO's BVH.
struct TestRay { float3 o; float reach; float3 d; float pad; };
StructuredBuffer<TestRay> testRays : register(t7);
RWStructuredBuffer<float> testHits : register(u0);
[numthreads(64,1,1)] void probe(uint3 id:SV_DispatchThreadID){
    if(id.x>=rayCount)return;
    TestRay r=testRays[id.x];Hit h;testHits[id.x]=trace(r.o,r.d,r.reach,h)?h.t:-1;
}

float3 normalAt(int2 q,float w){
    // Use the nearer neighbour on each side so edges keep their own surface.
    float3 p=pointAt(q,w);int2 hi=int2(size)-1;
    float l=q.x>0?inverseZ[q-int2(1,0)]:0,r=q.x<hi.x?inverseZ[q+int2(1,0)]:0;
    float u=q.y>0?inverseZ[q-int2(0,1)]:0,d=q.y<hi.y?inverseZ[q+int2(0,1)]:0;
    float3 x=abs(l-w)<abs(r-w)&&l>0?p-pointAt(q-int2(1,0),l):r>0?pointAt(q+int2(1,0),r)-p:l>0?p-pointAt(q-int2(1,0),l):float3(1,0,0);
    float3 y=abs(u-w)<abs(d-w)&&u>0?p-pointAt(q-int2(0,1),u):d>0?pointAt(q+int2(0,1),d)-p:u>0?p-pointAt(q-int2(0,1),u):float3(0,-1,0);
    float3 n=normalize(cross(x,y));return dot(n,p)>0?-n:n;
}
RWTexture2D<float4> lightOut : register(u0);
RWTexture2D<float4> normalOut : register(u1);
static const float3 SUN=normalize(float3(-.55,.75,-.65));
// A 4x4 pattern fixed to the screen: the filter averages it out and nothing flickers.
float2 pattern(uint2 q,uint stream){
    uint k=(q.x&3)|((q.y&3)<<2);k=(k*7+stream*5)&15;
    return float2((k+.5)/16,frac((k*.6180340+stream*.7548777)+.25*((q.x^q.y)&1)));
}
float3 diffuse(float3 n,float2 r){
    float z=r.x*2-1,a=r.y*6.2831853,s=sqrt(max(0,1-z*z));return normalize(n+float3(s*cos(a),s*sin(a),z)*.999);
}
[numthreads(8,8,1)] void light(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=size))return;
    int2 q=id.xy;float w=inverseZ[q];
    if(w<=0){lightOut[q]=0;normalOut[q]=0;return;}
    float3 p=pointAt(q,w),n=normalAt(q,w),view=normalize(p),c=colorIn[q].rgb,start=p+n*(.004*p.z);
    float ndl=saturate(dot(n,SUN)),f=.12+.35*pow(1+clamp(dot(n,view),-1,0),5);
    float3 gain=0,mirror=0;
    // 0 sun, 1-2 occlusion, 3-4 bounced light, 5 reflection; the last three may bounce again.
    [loop] for(uint k=0;k<6;k++){
        float3 o=start,d;float reach=200*p.z;
        if(k==0){if(ndl<=0)continue;d=SUN;}
        else if(k<3){d=diffuse(n,pattern(q,k));reach=.35*p.z;}
        else if(k<5)d=diffuse(n,pattern(q,k+4));
        else d=reflect(view,n);
        float3 weight=1;
        [loop] for(uint bounce=0;bounce<2;bounce++){
            Hit h;if(!trace(o,d,reach,h))break;
            float3 there=colorIn[h.color].rgb;
            if(k==0){gain-=.28*ndl;break;}
            if(k<3){gain-=.16*(1-h.t/reach);break;}
            if(k<5)gain+=.165*there*weight;
            else mirror+=(there-(bounce==0?c:0))*f*weight;
            weight*=there*.36;float3 at=o+d*h.t;o=at+h.normal*(.004*at.z);
            d=k<5?diffuse(h.normal,pattern(q,k+8)):reflect(d,h.normal);
        }
    }
    // Relative to surface color, so full-resolution texture detail survives upscaling.
    lightOut[q]=float4(gain+mirror/(c+.05),1);normalOut[q]=float4(n,w);
}
RWTexture2D<unorm float4> resultOut : register(u0);
float4 filtered(int2 q,int stride){
    float4 centre=lightIn[q],guide=normalIn[q];if(centre.a<=0)return 0;
    float3 p=pointAt(q,guide.w);float3 sum=0;float total=0;
    [loop] for(int y=-2;y<=2;y++)[loop] for(int x=-2;x<=2;x++){
        int2 r=q+int2(x,y)*stride;if(any(r<0)||any(r>=int2(size)))continue;
        float4 v=lightIn[r],g=normalIn[r];if(v.a<=0)continue;
        float plane=abs(dot(pointAt(r,g.w)-p,guide.xyz))/(p.z*.01*stride);
        float k=exp(-plane*plane)*pow(saturate(dot(g.xyz,guide.xyz)),24)*(abs(x)==2?.5:1)*(abs(y)==2?.5:1);
        sum+=v.rgb*k;total+=k;
    }
    return float4(total>0?sum/total:centre.rgb,1);
}
[numthreads(8,8,1)] void smooth1(uint3 id:SV_DispatchThreadID){if(all(id.xy<size))lightOut[id.xy]=filtered(id.xy,1);}
[numthreads(8,8,1)] void smooth2(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=size))return;
    float4 v=filtered(id.xy,2);resultOut[id.xy]=v.a>0?float4(saturate(v.rgb/1.2+.5),1):float4(.5,.5,.5,0);
}
