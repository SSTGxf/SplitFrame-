#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <immintrin.h>
#include <stdexcept>
#include <vector>

namespace rt {
using std::min;
using std::max;
constexpr float eps=.0003f, farClip=10000.f, pi=3.14159265f;

struct V {
    float x=0,y=0,z=0;
    float operator[](int i) const { return i==0?x:i==1?y:z; }
    V operator+(V b) const {return {x+b.x,y+b.y,z+b.z};}
    V operator-(V b) const {return {x-b.x,y-b.y,z-b.z};}
    V operator*(V b) const {return {x*b.x,y*b.y,z*b.z};}
    V operator*(float s) const {return {x*s,y*s,z*s};}
};
inline float dot(V a,V b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
inline V cross(V a,V b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline V unit(V a) {return a*(1.f/sqrtf(max(1.e-24f,dot(a,a))));}
inline V mix(V a,V b,float t) {return a+(b-a)*t;}
inline float saturate(float x) {return std::clamp(x,0.f,1.f);}
struct Ray {
    V o,d,inv;
    static float reciprocal(float x) {return 1.f/copysignf(max(fabsf(x),1.e-20f),x);}
    Ray(V p,V v):o(p),d(v),inv{reciprocal(v.x),reciprocal(v.y),reciprocal(v.z)} {}
};
struct Hit {float t=farClip; int id=-1;};
struct Tri {V a,e,f,n,center; int material;};
struct Bounds {
    V lo{farClip,farClip,farClip},hi{-farClip,-farClip,-farClip};
    void add(V p) {
        lo={min(lo.x,p.x),min(lo.y,p.y),min(lo.z,p.z)};
        hi={max(hi.x,p.x),max(hi.y,p.y),max(hi.z,p.z)};
    }
    float area() const {V v=hi-lo;return v.x*v.y+v.z*(v.x+v.y);}
};

// SIMD across eight triangles for one ray. No assumptions about ray coherence.
struct Packet {
    __m256 ax,ay,az,ex,ey,ez,fx,fy,fz;
    explicit Packet(const Tri* t,int count) {
        alignas(32) float v[9][8]{};
        for(int i=0;i<count;i++) for(int j=0;j<3;j++) {
            v[j][i]=t[i].a[j];v[j+3][i]=t[i].e[j];v[j+6][i]=t[i].f[j];
        }
        ax=_mm256_load_ps(v[0]);ay=_mm256_load_ps(v[1]);az=_mm256_load_ps(v[2]);
        ex=_mm256_load_ps(v[3]);ey=_mm256_load_ps(v[4]);ez=_mm256_load_ps(v[5]);
        fx=_mm256_load_ps(v[6]);fy=_mm256_load_ps(v[7]);fz=_mm256_load_ps(v[8]);
    }
    static __m256 det(__m256 a,__m256 b,__m256 c,__m256 d) {
        return _mm256_fmsub_ps(a,b,_mm256_mul_ps(c,d));
    }
    static __m256 dot3(__m256 a,__m256 b,__m256 c,__m256 x,__m256 y,__m256 z) {
        return _mm256_fmadd_ps(a,x,_mm256_fmadd_ps(b,y,_mm256_mul_ps(c,z)));
    }
    template<bool any>
    bool intersect(const Ray& r,int base,Hit& result) const {
        auto dx=_mm256_set1_ps(r.d.x),dy=_mm256_set1_ps(r.d.y),dz=_mm256_set1_ps(r.d.z);
        auto px=det(dy,fz,dz,fy),py=det(dz,fx,dx,fz),pz=det(dx,fy,dy,fx);
        auto d=dot3(ex,ey,ez,px,py,pz);
        auto sign=_mm256_and_ps(d,_mm256_set1_ps(-0.f));
        auto mag=_mm256_xor_ps(d,sign);
        auto ok=_mm256_cmp_ps(mag,_mm256_set1_ps(1.e-9f),_CMP_GT_OQ);
        auto x=_mm256_sub_ps(_mm256_set1_ps(r.o.x),ax);
        auto y=_mm256_sub_ps(_mm256_set1_ps(r.o.y),ay);
        auto z=_mm256_sub_ps(_mm256_set1_ps(r.o.z),az);
        auto u=_mm256_xor_ps(dot3(x,y,z,px,py,pz),sign);
        auto qx=det(y,ez,z,ey),qy=det(z,ex,x,ez),qz=det(x,ey,y,ex);
        auto v=_mm256_xor_ps(dot3(dx,dy,dz,qx,qy,qz),sign);
        auto tolerance=_mm256_mul_ps(mag,_mm256_set1_ps(-1.e-6f));
        ok=_mm256_and_ps(ok,_mm256_cmp_ps(_mm256_min_ps(u,v),tolerance,_CMP_GE_OQ));
        ok=_mm256_and_ps(ok,_mm256_cmp_ps(_mm256_add_ps(u,v),_mm256_sub_ps(mag,tolerance),_CMP_LE_OQ));
        auto t=_mm256_xor_ps(dot3(fx,fy,fz,qx,qy,qz),sign);
        ok=_mm256_and_ps(ok,_mm256_cmp_ps(t,_mm256_mul_ps(mag,_mm256_set1_ps(eps)),_CMP_GT_OQ));
        ok=_mm256_and_ps(ok,_mm256_cmp_ps(t,_mm256_mul_ps(mag,_mm256_set1_ps(result.t)),_CMP_LT_OQ));
        unsigned mask=unsigned(_mm256_movemask_ps(ok));
        if constexpr(any) return mask!=0;
        if(!mask) return false;
        alignas(32) float ts[8],ds[8];
        _mm256_store_ps(ts,t);_mm256_store_ps(ds,mag);
        while(mask) {
            int lane=std::countr_zero(mask);
            float distance=ts[lane]/ds[lane];
            if(distance<result.t) result={distance,base+lane};
            mask&=mask-1;
        }
        return true;
    }
};

struct Node { Bounds box; int left=-1,right=-1,packet=-1,first=0; };
struct alignas(32) Wide {
    alignas(32) float bounds[6][8]{};
    int ids[8]{};
    unsigned active=0;
    unsigned pad[7]{};
    unsigned intersect(const Ray& ray,float limit,float* distances) const {
        auto lo=_mm256_setzero_ps(),hi=_mm256_set1_ps(limit);
        for(int k=0;k<3;k++) {
            auto o=_mm256_set1_ps(ray.o[k]),inv=_mm256_set1_ps(ray.inv[k]);
            auto a=_mm256_mul_ps(_mm256_sub_ps(_mm256_load_ps(bounds[2*k]),o),inv);
            auto b=_mm256_mul_ps(_mm256_sub_ps(_mm256_load_ps(bounds[2*k+1]),o),inv);
            lo=_mm256_max_ps(lo,_mm256_min_ps(a,b));
            hi=_mm256_min_ps(hi,_mm256_max_ps(a,b));
        }
        _mm256_store_ps(distances,lo);
        return active & unsigned(_mm256_movemask_ps(_mm256_cmp_ps(lo,hi,_CMP_LE_OQ)));
    }
};
struct World {
    std::vector<Wide> wide;
    int flatten(int root) {
        if(nodes[root].packet>=0) return ~root;
        int index=int(wide.size());
        wide.emplace_back();
        Wide group;
        int list[8]{root},size=1;
        while(size<8) {
            int best=-1;float score=-1;
            for(int i=0;i<size;i++) {
                const auto& n=nodes[list[i]];
                if(n.packet<0 && n.box.area()>score) {best=i;score=n.box.area();}
            }
            if(best<0) break;
            auto& n=nodes[list[best]];
            list[best]=n.left;list[size++]=n.right;
        }
        group.active=(1u<<size)-1;
        for(int i=0;i<size;i++) {
            const auto& n=nodes[list[i]];
            for(int j=0;j<3;j++) {
                group.bounds[2*j][i]=n.box.lo[j];
                group.bounds[2*j+1][i]=n.box.hi[j];
            }
            group.ids[i]=flatten(list[i]);
        }
        wide[index]=group;
        return index;
    }
    std::vector<Tri> tris;
    std::vector<Packet> packets;
    std::vector<Node> nodes;
    void triangle(V a,V b,V c,int mat) {
        V n=cross(b-a,c-a);
        if(dot(n,n)>1.e-14f) tris.push_back({a,b-a,c-a,unit(n),(a+b+c)*(1.f/3),mat});
    }
    int build(int start,int end,int level=0) {
        int id=int(nodes.size());
        Node node;
        Bounds centers;
        for(int i=start;i<end;i++) {
            auto& t=tris[i];
            node.box.add(t.a);node.box.add(t.a+t.e);node.box.add(t.a+t.f);
            centers.add(t.center);
        }
        V pad{.00002f,.00002f,.00002f};
        node.box.lo=node.box.lo-pad;node.box.hi=node.box.hi+pad;
        nodes.emplace_back();
        if(end-start<=8) {
            node.packet=int(packets.size());node.first=start;
            packets.emplace_back(tris.data()+start,end-start);
        } else {
            // Evaluate twelve bins along each axis using a surface-area cost.
            // Fall back to a median if a skewed scene exhausts the depth budget.
            int axis=-1,split=0;
            float best=1.e30f;
            auto bin=[&](const Tri& tri,int k) {
                return min(11,int(12*(tri.center[k]-centers.lo[k])/(centers.hi[k]-centers.lo[k])));
            };
            for(int k=0;k<3;k++) {
                if(centers.hi[k]-centers.lo[k]<1.e-6f) continue;
                Bounds boxes[12];int sizes[12]{};
                for(int i=start;i<end;i++) {
                    auto& tri=tris[i];int j=bin(tri,k);
                    sizes[j]++;
                    boxes[j].add(tri.a);boxes[j].add(tri.a+tri.e);boxes[j].add(tri.a+tri.f);
                }
                for(int cut=1;cut<12;cut++) {
                    Bounds l,r;
                    int count=0;
                    for(int j=0;j<12;j++) if(sizes[j]) {
                        auto& box=j<cut?l:r;
                        box.add(boxes[j].lo);box.add(boxes[j].hi);
                        if(j<cut) count+=sizes[j];
                    }
                    if(!count || count==end-start) continue;
                    float cost=l.area()*float((count+7)/8)+r.area()*float((end-start-count+7)/8);
                    if(cost<best) {best=cost;axis=k;split=cut;}
                }
            }
            int mid=start+(end-start)/2;
            if(axis>=0 && level<22)
                mid=int(std::partition(tris.begin()+start,tris.begin()+end,
                    [&](const Tri& t){return bin(t,axis)<split;})-tris.begin());
            node.left=build(start,mid,level+1);node.right=build(mid,end,level+1);
        }
        nodes[id]=node;
        if(level==0 && node.packet<0) flatten(id);
        return id;
    }
    template<bool any=false>
    Hit trace(const Ray& r,float limit=farClip) const {
        Hit hit{limit,-1};
        if(nodes.empty()) return hit;
        // At most seven siblings per level, bounded by the binary build depth.
        struct Entry {int id;float distance;};
        Entry stack[384];stack[0]={wide.empty()?-1:0,0};
        int top=1;
        while(top) {
            auto [id,near]=stack[--top];
            if(near>=hit.t) continue;
            if(id<0) {
                const Node& node=nodes[~id];
                if(packets[node.packet].intersect<any>(r,node.first,hit) && any) return {0,node.first};
                continue;
            }
            const auto& node=wide[id];
            alignas(32) float times[8];
            unsigned mask=node.intersect(r,hit.t,times);
            int start=top;
            while(mask) {
                int lane=std::countr_zero(mask);
                mask&=mask-1;
                int at=top++;
                while(at>start && stack[at-1].distance<times[lane]) {stack[at]=stack[at-1];--at;}
                stack[at]={node.ids[lane],times[lane]};
            }
        }
        return hit;
    }
};
}
