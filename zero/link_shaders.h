#pragma once
// Shared by both GPUs. Traversal, materials and sky follow ZERO RT's rt_gpu.hlsl.
inline constexpr char kCommon[]=R"HLSL(
struct Node { float3 lo; uint skip; float3 hi; uint leaf; };
struct Face { float3 a; uint material; float3 e; float pad; float3 f; float pad2; float3 n; float pad3; };
StructuredBuffer<Node> nodes : register(t0);
StructuredBuffer<Face> faces : register(t1);
cbuffer Camera : register(b0) {
    float3 eye; uint width; float3 forward; uint height; float3 right; float scale;
    float3 up; uint mode; float3 sun; uint endNode; uint2 traceSize; uint2 spare;
};
static const uint MISS=0xffffffff;
static const float3 colors[8]={
    float3(.68,.48,.31),float3(.72,.195,.088),float3(.95,.79,.59),float3(.32,.14,.05),
    float3(.012,.20,.22),float3(.09,.108,.13),float3(.028,.047,.056),float3(.85,.40,.083)
};
bool shiny(uint m){return m==4||m==5||m==7;}
float3 rayAt(float2 xy,float2 size){
    float s=1.05/size.y;
    return normalize(forward+right*((xy.x-.5*size.x)*s)+up*((.5*size.y-xy.y)*s));
}
float3 normalAt(uint m,float3 p,float3 n,float3 ray){
    if(m==5)n=normalize(p-float3(0,1.53,2.1));
    if(dot(n,ray)>0)n=-n;
    if(m==4)n=normalize(float3(.012*sin(17*p.x+3*p.z),1,.018*cos(26*p.z+5*p.x)+.009*sin(60*p.z)));
    return n;
}
float3 baseAt(uint m,float3 p){
    float3 c=colors[m];
    if(m==0&&min(abs(p.x-round(p.x)),abs(p.z-round(p.z)))<.006)c*=.62;
    return c;
}
float3 lit(float3 base,float3 n,float direct){
    float3 ambient=lerp(float3(.43,.23,.16),float3(.27,.42,.59),n.y*.5+.5);
    return base*(ambient+float3(2.5,2.12,1.58)*direct);
}
float3 sky(float3 d){
    if(d.y<-.012)return lerp(float3(.09,.42,.49),float3(.50,.86,.89),saturate(1+6*d.y))+.02*sin(4/d.y+23*d.x);
    if(d.y<.15){
        float ridge=.045+.035*sin(13*d.x+5*d.z)+.012*sin(37*d.z-24*d.x)+.005*sin(91*d.x);
        if(d.y<ridge)return lerp(float3(.55,.74,.79),float3(.28,.47,.59),saturate(9*d.y));
    }
    return lerp(float3(1.50,1.30,1.02),float3(.04,.30,.67),saturate(1-exp(-5*max(0,d.y))));
}
)HLSL";

// Runs on the tracing GPU. Returns sun visibility in alpha and the reflected color in RGB.
inline constexpr char kTrace[]=R"HLSL(
RWTexture2D<unorm float4> lighting : register(u0);
uint traceRay(float3 origin,float3 dir,bool shadow,out float closest){
    float3 inverse=1.0/(abs(dir)<1e-20?1e-20:dir);
    closest=10000.0;uint id=MISS,i=0;
    [loop] while(i<endNode){
        // Reconverge lanes at a leaf before testing triangles.
        uint leaf=0;
        [loop] while(i<endNode&&leaf==0){
            Node box=nodes[i];
            float3 a=(box.lo-origin)*inverse,b=(box.hi-origin)*inverse,l=min(a,b),h=max(a,b);
            bool hit=max(max(l.x,l.y),max(l.z,0))<=min(min(h.x,h.y),min(h.z,closest));
            leaf=hit?box.leaf:0;i=hit?i+1:box.skip;
        }
        if(!leaf)break;
        uint first=leaf>>4,end=first+(leaf&15);
        [loop] for(uint j=first;j<end;j++){
            Face face=faces[j];
            float3 p=cross(dir,face.f);float det=dot(face.e,p);
            float3 s=origin-face.a,q=cross(s,face.e);
            float3 uvt=float3(dot(s,p),dot(dir,q),dot(face.f,q))/det;
            if(abs(det)>1e-9&&min(uvt.x,uvt.y)>=-1e-6&&uvt.x+uvt.y<=1.000001&&uvt.z>.0003&&uvt.z<closest){
                closest=uvt.z;id=j;if(shadow)return id;
            }
        }
    }
    return id;
}
[numthreads(8,16,1)]
void main(uint3 tid:SV_DispatchThreadID){
    if(tid.x>=traceSize.x||tid.y>=traceSize.y)return;
    float t;float3 ray=rayAt(float2(tid.xy)+.5,float2(traceSize)),origin=eye;
    uint id=traceRay(origin,ray,false,t);
    if(id==MISS){lighting[tid.xy]=float4(0,0,0,1);return;}
    float3 p=origin+ray*t;uint m=faces[id].material;float3 n=normalAt(m,p,faces[id].n,ray);
    origin=p+n*.002;float visible=1,direct=max(0,dot(n,sun));
    if(direct>0&&traceRay(origin,sun,true,t)!=MISS)visible=0;
    float3 seen=0;
    if(shiny(m)){
        ray=reflect(ray,n);id=traceRay(origin,ray,false,t);
        if(id==MISS)seen=sky(ray);
        else{
            p=origin+ray*t;m=faces[id].material;n=normalAt(m,p,faces[id].n,ray);
            direct=max(0,dot(n,sun));if(direct>0&&traceRay(p+n*.002,sun,true,t)!=MISS)direct=0;
            seen=lit(baseAt(m,p),n,direct);
        }
    }
    lighting[tid.xy]=float4(sqrt(saturate(seen*.25)),visible);
}
)HLSL";

// Runs on the display GPU: ordinary rasterization, then lighting at full resolution.
inline constexpr char kDraw[]=R"HLSL(
struct Vertex { float4 clip:SV_Position; float3 world:P; nointerpolation uint face:F; };
Vertex sceneVS(uint id:SV_VertexID){
    Face f=faces[id/3];uint k=id%3;float3 p=f.a+(k==1?f.e:k==2?f.f:0);
    float3 v=p-eye;float z=dot(v,forward);const float n=.05,r=200;
    Vertex o;o.world=p;o.face=id/3;
    o.clip=float4(dot(v,right)/(.525*float(width)/float(height)),dot(v,up)/.525,(z-n)*r/(r-n),z);
    return o;
}
struct Surface { float4 position:SV_Target0; float4 normal:SV_Target1; };
Surface scenePS(Vertex i){
    Surface o;Face f=faces[i.face];
    o.position=float4(i.world,f.material+1);
    o.normal=float4(normalAt(f.material,i.world,f.n,normalize(i.world-eye)),0);return o;
}
Texture2D<float4> gPosition : register(t2);
Texture2D<float4> gNormal : register(t3);
Texture2D<float4> traced : register(t4);
float4 screenVS(uint id:SV_VertexID):SV_Position{return float4(id==1?3:-1,id==2?3:-1,0,1);}
// Low-resolution rays only blend onto the same surface.
float4 lightingAt(float2 pixel,float3 p,float3 n,uint m){
    float2 ratio=float2(traceSize)/float2(width,height),at=pixel*ratio-.5;int2 base=int2(floor(at));float2 f=at-base;
    float4 sum=0,nearest=0;float total=0,best=-1;
    [unroll] for(int k=0;k<4;k++){
        int2 q=clamp(base+int2(k&1,k>>1),0,int2(traceSize)-1);
        int2 full=clamp(int2((float2(q)+.5)/ratio),0,int2(width,height)-1);
        float4 there=gPosition.Load(int3(full,0)),l=traced.Load(int3(q,0));float3 tn=gNormal.Load(int3(full,0)).xyz;
        float b=((k&1)?f.x:1-f.x)*((k>>1)?f.y:1-f.y)+.001;
        float away=abs(dot(there.xyz-p,n))/(.004*length(p-eye)+.002);
        float w=b*(uint(there.w+.5)==m+1?1:0)*exp(-away*away)*pow(saturate(dot(tn,n)),16);
        sum+=w*l;total+=w;
        float score=(uint(there.w+.5)==m+1?1:0)-length(there.xyz-p);if(k==0||score>best){best=score;nearest=l;}
    }
    return total>.002?sum/total:nearest;
}
float4 screenPS(float4 at:SV_Position):SV_Target{
    float4 g=gPosition.Load(int3(at.xy,0));float3 ray=rayAt(at.xy,float2(width,height)),x;
    if(g.w<.5)x=sky(ray);
    else{
        uint m=uint(g.w+.5)-1;float3 n=gNormal.Load(int3(at.xy,0)).xyz;
        float4 l=mode==0?float4(sqrt(saturate(sky(reflect(ray,n))*.25)),1):lightingAt(at.xy,g.xyz,n,m);
        x=lit(baseAt(m,g.xyz),n,max(0,dot(n,sun))*l.a);
        if(shiny(m)){float f=1+dot(n,ray),w=m==5?.97:m==7?.45:.32+.63*f*f*f;x=lerp(x,l.rgb*l.rgb*4,w);}
    }
    x*=.72;return float4(sqrt(saturate(x*(2.51*x+.03)/(x*(2.43*x+.59)+.14))),1);
}
)HLSL";
