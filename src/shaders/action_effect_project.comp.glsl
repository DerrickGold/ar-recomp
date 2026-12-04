#version 450
#extension GL_GOOGLE_include_directive : require
layout(local_size_x = 64) in;


struct Primitive { uvec4 meta; vec4 origin; vec4 clip; vec4 points[6]; vec4 colors[3]; vec4 extra; };
layout(std430,set=0,binding=0) readonly buffer Primitives { Primitive values[]; } primitives;
layout(std430,set=0,binding=1) readonly buffer Motion { ivec4 values[]; } motion;
layout(std430,set=0,binding=2) readonly buffer Shadows { uint values[]; } shadows;
layout(std430,set=0,binding=3) readonly buffer Lighting { float values[]; } lighting;
// Screen-space output, consumed directly by action_effect_draw.vert.glsl.
layout(std430,set=1,binding=0) writeonly buffer Vertices { vec4 values[]; } vertices;

#include "action_effect_context.glsl"

#include "action_effect_projection.glsl"
#define RAINBOW_INLINE
#define RAINBOW_VEC3 vec3
#define RAINBOW_VEC4 vec4
#define RAINBOW_V3 vec3
#define RAINBOW_V4 vec4
#define RAINBOW_EXP exp
#define RAINBOW_SQRT sqrt
#define RAINBOW_MAX max
#include "../render/mist_rainbow_math.inc"
#undef RAINBOW_INLINE
#undef RAINBOW_VEC3
#undef RAINBOW_VEC4
#undef RAINBOW_V3
#undef RAINBOW_V4
#undef RAINBOW_EXP
#undef RAINBOW_SQRT
#undef RAINBOW_MAX
// Colour for a rainbow corner already projected to pixel.
vec4 rainbow_color(Primitive p,int corner,vec2 pixel) {
    vec2 ndc=(pixel-settings.viewport.xy)/settings.viewport.zw*2-1;
    vec3 ray=RainbowViewDirection(ndc.x,-ndc.y,
        vec3(settings.matrix[0][0],settings.matrix[1][0],settings.matrix[2][0]),
        vec3(settings.matrix[0][1],settings.matrix[1][1],settings.matrix[2][1]),
        vec3(settings.matrix[0][3],settings.matrix[1][3],settings.matrix[2][3]));
    vec3 rgb=vec3(0);
    for(int j=0;j<4;++j)if(p.colors[corner][j]>0) {
        vec3 sun=vec3(p.points[3][j],p.points[4][j],p.points[5][j]);
        rgb+=p.colors[corner][j]*RainbowSpectrum(dot(ray,sun));
    }
    vec4 color=RainbowFinish(rgb.r,rgb.g,rgb.b);
    color.rgb*=p.extra.x;
    return color;
}
struct ClipVertex { vec2 point; vec4 color; vec2 uv; };
float distance_to(vec2 p,vec4 b,int edge) {
    if(edge==0)return p.x-b.x;
    if(edge==1)return b.z-p.x;
    if(edge==2)return p.y-b.y;
    return b.w-p.y;
}
ClipVertex intersection(ClipVertex a,ClipVertex b,vec4 bounds,int edge) {
    if(a.point.x>b.point.x || (a.point.x==b.point.x && a.point.y>b.point.y)) {
        ClipVertex swap=a;a=b;b=swap;
    }
    float da=distance_to(a.point,bounds,edge),db=distance_to(b.point,bounds,edge);
    float t=da/(da-db);
    ClipVertex r=ClipVertex(a.point+(b.point-a.point)*t,a.color+(b.color-a.color)*t,a.uv+(b.uv-a.uv)*t);
    if(edge==0)r.point.x=bounds.x;
    if(edge==1)r.point.x=bounds.z;
    if(edge==2)r.point.y=bounds.y;
    if(edge==3)r.point.y=bounds.w;
    return r;
}
void push_vertex(inout ClipVertex list[8],inout int count,ClipVertex v) {
    if(count>0 && all(equal(list[count-1].point,v.point)))return;
    if(count<8)list[count++]=v;
}
float coverage(vec2 point) {
    vec3 frame=vec3(uintBitsToFloat(shadows.values[0]),uintBitsToFloat(shadows.values[1]),uintBitsToFloat(shadows.values[2]));
    if(frame.z<=0)return 0;
    vec2 q=(point-frame.xy)/frame.z-.5;
    // Written so a NaN point fails too: uvec2(NaN) would index anywhere.
    if(!(all(greaterThanEqual(q,vec2(0)))&&q.x<399&&q.y<175))return 0;
    uvec2 ij=uvec2(q);vec2 f=q-vec2(ij);uint at=4+ij.y*400+ij.x;
    vec4 p=vec4(min(shadows.values[at],255u),min(shadows.values[at+1],255u),
                min(shadows.values[at+400],255u),min(shadows.values[at+401],255u));
    return mix(mix(p.x,p.y,f.x),mix(p.z,p.w,f.x),f.y)/255;
}
float shadow_visibility(vec2 light,vec2 point,float strength) {
    float blocked=coverage(light+(point-light)*.74)+coverage(light+(point-light)*.85)+coverage(light+(point-light)*.96);
    return 1-.86*strength*blocked/3;
}
// The destination strip depends only on the uniforms, so main() resolves it
// once instead of every emitted vertex resolving it again.
SkyBand destination_band;
vec2 destination_point(vec2 point) {
    if(settings.clock.w!=0) {
        // Weather is projected in output space first, then rasterized into
        // the destination sky strip before its shared blur. Apply this to
        // clipped triangles as well as particles and fixed-size primitives.
        SkyBand band=destination_band;
        if(any(greaterThanEqual(band.bounds.xy,band.bounds.zw)) || band.rows.y<=band.rows.x)
            return vec2(0);
        vec2 q=(point-settings.viewport.xy)/settings.viewport.zw;
        q.y=(q.y-band.rows.x)/(band.rows.y-band.rows.x);
        return mix(band.bounds.xy,band.bounds.zw,q)+settings.sky_meta.zw;
    }
    return point;
}
void emit_vertex(uint at,vec2 point,vec4 color) {
    vertices.values[at*2]=vec4(destination_point(point),0,0);
    vertices.values[at*2+1]=color;
}
void emit_mask_vertex(uint at,vec2 point,vec4 color,vec2 uv) {
    vertices.values[at*2]=vec4(destination_point(point),uv);
    vertices.values[at*2+1]=color;
}
bool local_source_visible(Primitive p, vec4 bounds, vec2 point) {
    uint flags=uint(p.origin.z);
    if((flags&4u)==0u && (any(lessThan(point,p.clip.xy)) || any(greaterThan(point,p.clip.zw))))return false;
    if((flags&5u)==0u) {
        EffectPlane plane=settings.planes[p.meta.y];
        if(plane.sky.z!=0) {
            if(any(lessThan(point,bounds.xy)) || any(greaterThan(point,bounds.zw)))return false;
        } else {
            // The drawable source includes guard columns outside the original
            // UV mapping. Match the reference's capture-pixel bounds; changing
            // the mapping itself would shift/stretch lights on the scenery.
            precise vec2 source=p.origin.xy+point+effect_motion(int(p.meta.y));
            if(any(lessThan(source,plane.bounds.xy)) || source.x>plane.bounds.z ||
               (source.y>plane.bounds.w && plane.fold.x==0 && (flags&32u)==0u))return false;
        }
    }
    return true;
}
// Every projection in this stage goes through the one project_request call
// in main()'s request loop. Mali drivers (G72, r14p0) inline each call of
// project_effect together with its sky-band loops: with one call per primitive
// kind and point, compiling this stage took ~1.8 GB and 23 s on a 2.8 GB
// tablet, and Android killed the game. Adreno 730 (S22) also projected a
// second call site differently from the first, discolouring rainbows. Add new
// projections as requests of that loop, never as another call.
const uint kProjectSource=0u; // absolute source point, no visibility test
const uint kProjectLocal=1u;  // primitive-local point, visible in its clip and plane
const uint kProjectVolume=2u; // local, interpolating physical depth when flag 64 is set

// Interpolate physical mappings before perspective division, matching
// the CPU reference. Packet depth is stable across camera movement.
bool project_volume(Primitive p, vec2 point, out vec2 screen) {
    if(settings.planes[1].offset.w==0 || settings.planes[3].offset.w==0)return false;
    float depth=p.meta.x==10u?p.extra.y:p.points[5].w;
    precise vec4 uv=settings.planes[1].uv+(settings.planes[3].uv-settings.planes[1].uv)*depth;
    precise vec4 shape=settings.planes[1].shape+(settings.planes[3].shape-settings.planes[1].shape)*depth;
    precise vec2 offset=settings.planes[1].offset.xy+
        (settings.planes[3].offset.xy-settings.planes[1].offset.xy)*depth;
    precise vec2 source=p.origin.xy+point+effect_motion(1)+offset;
    precise vec2 st=((source+vec2(settings.capture.z,0))/settings.capture.xy-uv.xy)/(uv.zw-uv.xy);
    float t=clamp(st.y,0,1);
    precise float wx=(st.x-.5)*settings.capture.w;
    precise float wy=(.5-st.y)*settings.geometry.x+shape.w;
    precise float z=shape.x+shape.y*t+shape.z*t*t;
    precise vec4 clip=settings.matrix[0]*wx+settings.matrix[1]*wy+settings.matrix[2]*z+settings.matrix[3];
    if(clip.w<=.0001)return false;
    screen=settings.viewport.xy+vec2(clip.x/clip.w*.5+.5,1-(clip.y/clip.w*.5+.5))*settings.viewport.zw;
    return true;
}
bool project_request(Primitive p, vec4 bounds, uint mode, vec2 point, out vec2 screen) {
    if(mode!=kProjectSource) {
        if(!local_source_visible(p,bounds,point))return false;
        if(mode==kProjectVolume && (uint(p.origin.z)&64u)!=0u)return project_volume(p,point,screen);
        point=p.origin.xy+point;
    }
    return project_effect(int(p.meta.y),point,p.origin.y,(uint(p.origin.z)&2u)!=0u,screen);
}
// Local point, then one pixel right and one pixel down: the samples a
// fixed-size primitive measures its on-screen scale from.
vec2 scale_sample(vec2 local, uint step) {
    if(step==0u)return local;
    return local+(step==1u?vec2(1,0):vec2(0,1));
}
void main() {
    uint id=gl_GlobalInvocationID.x;
    if(id>=uint(settings.geometry.w))return;
    Primitive p=primitives.values[id];
    // The upload adapter optionally packs fixed-size primitives in order.
    // Its private meta.z encodes a marker, output base and vertex count;
    // unmodified source packets retain the reference fifteen-vertex layout.
    bool packed=(p.meta.z&0x80000000u)!=0u;
    uint base=packed?(p.meta.z&0x7fffffffu)>>4:id*15;
    uint count=packed?p.meta.z&15u:15u;
    if(settings.clock.w!=0)destination_band=sky_band(int(settings.sky_meta.y));
    for(uint i=0;i<count;i++)emit_vertex(base+i,vec2(0),vec4(0));
    int plane=int(p.meta.y);
    // Terrain-bound weather follows its source cloud's depth. Preserve the
    // rigid channel; do not choose a new scroll rate for each vertex row.
    if((uint(p.origin.z)&16u)!=0u)
        p.origin.x+=p.origin.w*motion_offset(0).x-effect_motion(plane).x;
    vec4 bounds=effect_bounds(plane,p.origin.xy,uint(p.origin.z),(p.meta.x==0u || p.meta.x==8u || p.meta.x==9u || p.meta.x==10u));
    bounds=vec4(max(bounds.xy,p.clip.xy),min(bounds.zw,p.clip.zw));
    if(any(greaterThanEqual(bounds.xy,bounds.zw)))return;
    if((uint(p.origin.z)&8u)!=0u) {
        float world=p.points[5].x,cell=p.points[5].y,step=p.points[5].z;
        float first=(floor((bounds.x+world)/step)-1)*step;
        if(cell<first || cell>=ceil(bounds.z+world))return;
    }
    uint kind=p.meta.x;
    bool triangle=kind==0u || kind==8u || kind==10u;
    // Triangles and rainbow corners project their source directly unless
    // they carry physical depth.
    bool depth=(uint(p.origin.z)&64u)!=0u;
    uint direct=depth?kProjectVolume:kProjectSource;
    bool shaded=p.meta.w!=0u && settings.clock.z>0;
    ClipVertex a[8];int n=0;
    if(triangle) {
        ClipVertex b[8];n=3;
        for(int j=0;j<3;j++) {
            a[j]=ClipVertex(p.points[j].xy,p.colors[j],kind==0u?p.points[j].zw:vec2(0));
            // Rainbow corners are coloured once projected: clip their
            // barycentric weights now and blend those colours afterwards.
            if(kind==10u)a[j].color=vec4(j==0?1:0,j==1?1:0,j==2?1:0,0);
            if(kind==8u) {
                float light=p.points[j].z>0?lighting.values[uint(p.points[j].z)-1]:0;
                a[j].color.a=min(p.extra.x,p.points[j].w+p.colors[j].a*light);
            }
        }
        bool clipping=false;
        for(int j=0;j<3;j++)clipping=clipping||any(lessThan(a[j].point,bounds.xy))||any(greaterThan(a[j].point,bounds.zw));
        for(int edge=0;clipping&&edge<4&&n>0;edge++) {
            int next=0;
            for(int j=0;j<n;j++) {
                ClipVertex x=a[j],y=a[(j+1)%n];
                bool xi=distance_to(x.point,bounds,edge)>=0,yi=distance_to(y.point,bounds,edge)>=0;
                if(xi!=yi)push_vertex(b,next,intersection(x,y,bounds,edge));
                if(yi)push_vertex(b,next,y);
            }
            if(next>1&&all(equal(b[0].point,b[next-1].point)))next--;
            n=next;for(int j=0;j<n;j++)a[j]=b[j];
        }
        if(n<3||n>7)return;
    }
    // Ribbons check every joint of their path (capped at 64, contiguous) and
    // then their own two ends, three scale samples each.
    uint path_first=uint(p.extra.z),path_end=uint(p.extra.z+p.extra.w);
    uint joints=kind==7u && path_end>path_first?path_end-path_first:0u;
    // The CPU caps paths at 64 joints within this batch. Never trust a corrupt
    // range: the GPU has no bounds checking, and a bad read loses the device.
    if(joints>64u || (joints>0u && path_end>uint(settings.geometry.w)))return;
    uint groups=(joints>0u?joints+1u:0u)+2u;
    uint rainbow=kind==10u?3u:0u;
    uint requests=0u;
    if(triangle)requests=rainbow+uint(n)+(shaded?1u:0u);
    else if(kind==1u || kind==3u || kind==6u)requests=4u;
    else if(kind==2u)requests=6u;
    else if(kind==4u || kind==9u)requests=3u;
    else if(kind==5u)requests=shaded?4u:3u;
    else if(kind==7u)requests=3u*groups;
    vec2 screen[8],light=vec2(0),samples[3],ends[2];
    vec4 corner_color[3]=vec4[3](vec4(0),vec4(0),vec4(0));
    float end_scale[2];
    bool lit=false;
    for(uint k=0u;k<requests;++k) {
        Primitive source=p;
        vec4 request_bounds=bounds;
        uint mode=kProjectLocal;
        vec2 point;
        bool required=true;
        vec4 color=vec4(0);
        if(triangle) {
            // Rainbow source corners (visible in the primitive clip only),
            // then n clipped corners, then the optional shadow light.
            vec2 local;
            if(k<rainbow) {
                required=false;
                request_bounds=p.clip;
                local=p.points[k].xy;
            } else {
                required=k-rainbow<uint(n);
                local=required?a[k-rainbow].point:p.extra.xy;
            }
            mode=direct;
            point=depth?local:p.origin.xy+local;
        } else if(kind==1u || kind==6u) {
            mode=kProjectVolume;
            point=k<3u?scale_sample(p.points[0].xy,k):p.points[1].xy;
        } else if(kind==2u || kind==3u) {
            point=p.points[k].xy;
        } else if(kind==4u) {
            point=scale_sample(p.points[0].xy,k);
        } else if(kind==5u) {
            // Centre and scale samples, then the optional shadow light.
            mode=kProjectSource;
            required=k<3u;
            point=required?scale_sample(p.origin.xy+p.points[0].xy,k):p.origin.xy+p.extra.xy;
        } else if(kind==7u) {
            uint group=k/3u;
            vec2 local;
            if(group<joints) {
                source=primitives.values[path_first+group];
                local=source.points[0].xy;
            } else if(group==joints && joints>0u) {
                source=primitives.values[path_end-1u];
                local=source.points[1].xy;
            } else local=p.points[group+2u-groups].xy;
            point=scale_sample(local,k%3u);
        } else {
            float x=clamp(p.points[k].x,bounds.x,bounds.z),wx=x+p.points[4].y;
            float phase=p.points[3].z,seed=p.points[3].w,slice=p.points[4].x;
            float billow=.73+.16*sin(wx*.053+phase+seed+slice)+.11*cos(wx*.097-phase+slice);
            float top=p.points[3].y*(.9-.15*slice)*billow;
            float y=clamp(p.points[3].x-top*(1-p.points[k].y*.5),bounds.y,bounds.w);
            float rise=clamp((p.points[3].x-y)/top,0,1);
            float edge=clamp(min(x-p.points[5].x,p.points[5].y-x)/12,0,1);
            color=p.colors[0];
            color.a=min(1,p.points[4].z*(.14+.08*billow)*(1-rise)*(1-rise)*edge);
            mode=kProjectSource;
            point=p.origin.xy+vec2(x,y);
        }
        vec2 projected;
        if(!project_request(source,request_bounds,mode,point,projected)) {
            if(required)return;
            continue;
        }
        if(k<rainbow) {
            corner_color[k]=rainbow_color(p,int(k),projected);
        } else if(!required) {
            light=projected;lit=true;
        } else if(kind==7u) {
            samples[k%3u]=projected;
            if(k%3u==2u) {
                vec2 sizes=vec2(length(samples[1]-samples[0]),length(samples[2]-samples[0]));
                if(!all(greaterThan(sizes,vec2(0))))return;
                uint group=k/3u;
                if(group+2u>=groups) {
                    ends[group+2u-groups]=samples[0];
                    end_scale[group+2u-groups]=max(.5,(sizes.x+sizes.y)*.5);
                }
            }
        } else if(kind==9u) {
            emit_vertex(base+k,projected,color);
        } else screen[k-rainbow]=projected;
    }
    if(triangle) {
        if(kind==10u)for(int j=0;j<n;j++)
            a[j].color=corner_color[0]*a[j].color.x+corner_color[1]*a[j].color.y+corner_color[2]*a[j].color.z;
        if(lit)for(int j=0;j<n;j++) {
            float visibility=shadow_visibility(light,screen[j],p.extra.z);
            if(p.meta.w==1u)a[j].color.rgb*=visibility;
            else a[j].color.a*=visibility;
        }
        for(int j=1;j<n-1;j++) {
            emit_mask_vertex(base+uint((j-1)*3),screen[0],a[0].color,a[0].uv);
            emit_mask_vertex(base+uint((j-1)*3+1),screen[j],a[j].color,a[j].uv);
            emit_mask_vertex(base+uint((j-1)*3+2),screen[j+1],a[j+1].color,a[j+1].uv);
        }
    } else if(kind==1u || kind==6u) {
        vec2 sizes=vec2(length(screen[1]-screen[0]),length(screen[2]-screen[0]));
        if(any(lessThanEqual(sizes,vec2(0))))return;
        float scale=max(.5,(sizes.x+sizes.y)*.5);
        vec2 heading=screen[0]-screen[3];float len=length(heading);
        heading=len<.001?vec2(0,-1):heading/len;
        float width=kind==6u?max(.4,p.extra.x*scale):p.extra.x*scale;
        float reach=kind==6u?width*p.extra.y:p.extra.y*scale;
        vec2 wide=vec2(-heading.y,heading.x)*width,longer=heading*reach;
        vec2 points[4]=vec2[4](screen[0]+longer,screen[0]+wide,screen[0]-longer,screen[0]-wide);
        const int ix[6]=int[6](0,1,2,0,2,3);
        for(uint j=0;j<6;j++)emit_vertex(base+j,points[ix[j]],p.colors[0]);
    } else if(kind==2u) {
        for(int j=1;j<5;j++) {
            emit_vertex(base+uint((j-1)*3),screen[0],p.colors[0]);
            emit_vertex(base+uint((j-1)*3+1),screen[j],p.colors[0]);
            emit_vertex(base+uint((j-1)*3+2),screen[j+1],p.colors[0]);
        }
        emit_vertex(base+12,screen[1],p.colors[1]);emit_vertex(base+13,screen[2],p.colors[1]);
        emit_vertex(base+14,screen[1]*.72+screen[5]*.28,p.colors[1]);
    } else if(kind==3u) {
        const int ix[6]=int[6](0,1,2,0,2,3);
        for(uint j=0;j<6;j++) {
            int at=ix[j];
            emit_vertex(base+j,screen[at],at<3?p.colors[at]:p.extra);
        }
    } else if(kind==4u || kind==5u) {
        vec2 centre=screen[0],sx=screen[1],sy=screen[2];
        vec2 lengths=vec2(length(sx-centre),length(sy-centre));
        if(any(lessThanEqual(lengths,vec2(0))))return;
        if(kind==5u) {
            vec2 radius=max(p.points[1].zw,p.points[1].xy*lengths);
            vec2 extent=vec2(dot(p.points[5].xy,radius),dot(p.points[5].zw,radius))/lengths;
            if(any(lessThan(p.points[0].xy+extent,bounds.xy)) ||
               any(greaterThan(p.points[0].xy-extent,bounds.zw)))return;
            for(uint j=0;j<3;j++) {
                vec4 c=p.points[2+j];
                vec2 point=centre+vec2(dot(c.xy,radius),dot(c.zw,radius));
                vec4 color=p.colors[j];
                if(lit) {
                    float visibility=shadow_visibility(light,point,p.extra.z);
                    if(p.meta.w==1u)color.rgb*=visibility;
                    else color.a*=visibility;
                }
                emit_vertex(base+j,point,color);
            }
        } else {
            if(any(lessThan(lengths,vec2(.001))))return;
            vec2 x=(sx-centre)/lengths.x,y=(sy-centre)/lengths.y;
            vec2 longer=p.extra.x*lengths*vec2(1,1.35);
            vec2 thin=max(vec2(.45),p.extra.x*.23*lengths);
            vec2 points[8]=vec2[8](centre+x*longer.x,centre+y*thin.y,
                centre-x*longer.x,centre-y*thin.y,centre+y*longer.y,
                centre+x*thin.x,centre-y*longer.y,centre-x*thin.x);
            const int ix[12]=int[12](0,1,2,0,2,3,4,5,6,4,6,7);
            for(uint j=0;j<12;j++)emit_vertex(base+j,points[ix[j]],p.colors[0]);
        }
    } else if(kind==7u) {
        vec2 direction=ends[1]-ends[0];float len=length(direction);if(len<.001)return;
        vec2 normal=vec2(-direction.y,direction.x)/len;
        vec2 points[4]=vec2[4](ends[0]+normal*(p.extra.x*end_scale[0]),ends[0]-normal*(p.extra.x*end_scale[0]),
            ends[1]-normal*(p.extra.y*end_scale[1]),ends[1]+normal*(p.extra.y*end_scale[1]));
        const int ix[6]=int[6](0,1,2,0,2,3);
        for(uint j=0;j<6;j++)emit_vertex(base+j,points[ix[j]],p.colors[0]);
    }
}
