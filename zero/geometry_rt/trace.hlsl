// Generic world-space ray query, independent of game or courtyard materials.
struct Node { float3 lo; uint skip; float3 hi; uint leaf; };
struct Face { float3 a; uint material; float3 e; float pad; float3 f; float pad2; };
struct Ray { float3 o; float pad; float3 d; float pad2; };
struct Hit { float distance; uint id; uint material; uint pad; };
StructuredBuffer<Node> nodes:register(t0);
StructuredBuffer<Face> faces:register(t1);
StructuredBuffer<Ray> rays:register(t2);
RWStructuredBuffer<Hit> hits:register(u0);
cbuffer Config:register(b0) {uint nodeCount;uint rayCount;uint2 pad;};
[numthreads(64,1,1)]
void main(uint3 tid:SV_DispatchThreadID) {
    if(tid.x>=rayCount)return;
    Ray ray=rays[tid.x];Hit h;h.distance=10000;h.id=0xffffffff;h.material=0xffffffff;h.pad=0;
    float3 d=ray.d;
    float3 inv=float3(abs(d.x)<1e-20?(d.x<0?-1e20:1e20):1/d.x,abs(d.y)<1e-20?(d.y<0?-1e20:1e20):1/d.y,abs(d.z)<1e-20?(d.z<0?-1e20:1e20):1/d.z);
    uint i=0;
    [loop] while(i<nodeCount) {
        Node n=nodes[i];
        float3 a=(n.lo-ray.o)*inv,b=(n.hi-ray.o)*inv,l=min(a,b),u=max(a,b);
        if(max(max(l.x,l.y),max(l.z,0))>min(min(u.x,u.y),min(u.z,h.distance))){i=n.skip;continue;}
        ++i;
        if(!n.leaf)continue;
        uint first=n.leaf>>4,end=first+(n.leaf&15);
        [loop] for(uint j=first;j<end;j++){
            Face f=faces[j];float3 p=cross(d,f.f);float det=dot(f.e,p);
            if(abs(det)<1e-9)continue;
            float3 s=ray.o-f.a,q=cross(s,f.e);
            float u1=dot(s,p)/det,v=dot(d,q)/det,t=dot(f.f,q)/det;
            if(u1>=-1e-6&&v>=-1e-6&&u1+v<=1.000001&&t>.0003&&t<h.distance){h.distance=t;h.id=j;h.material=f.material;}
        }
    }
    hits[tid.x]=h;
}
