// SPDX-License-Identifier: GPL-2.0-or-later
float saturate(float x){return clamp(x,0.0,1.0);}
vec2 saturate(vec2 x){return clamp(x,0.0,1.0);}
vec3 saturate(vec3 x){return clamp(x,0.0,1.0);}
vec4 saturate(vec4 x){return clamp(x,0.0,1.0);}
float vs_rcp(float x){return x==0.0?uintBitsToFloat(0x7f800000u):1.0/x;}
float vs_rsq(float x){float a=abs(x);return a==0.0?uintBitsToFloat(0x7f800000u):inversesqrt(a);}
float vs_log(float x){float a=abs(x);return a==0.0?-uintBitsToFloat(0x7f800000u):log2(a);}
vec4 vs_expp(float x){float f=floor(x);return vec4(exp2(f),x-f,exp2(x),1.0);}
vec4 vs_logp(float x){float a=abs(x);if(a==0.0)return vec4(-uintBitsToFloat(0x7f800000u),1,-uintBitsToFloat(0x7f800000u),1);float e=floor(log2(a));return vec4(e,a/exp2(e),log2(a),1);}
vec4 vs_lit(vec4 s){vec4 d=vec4(1,0,0,1);if(s.x>0){d.y=s.x;d.z=s.y>0?pow(s.y,clamp(s.w,-128.0,128.0)):0;}return d;}
vec4 vs_nrm(vec4 v){float l=length(v.xyz);return l>0?v/l:v;}
vec3 reflect_eye(vec3 n,vec3 e){float nn=dot(n,n);return nn!=0?2*dot(n,e)/nn*n-e:-e;}
#ifdef NEO98_PIXEL_PROGRAM
layout(std140,binding=3) uniform PixelConstants {vec4 floats[32];ivec4 integers[16];uvec4 booleans[4];} pc;
uint shader_bool(uint i){return pc.booleans[i/4u][i%4u];}
#ifdef NEO98_SIXTEEN_SAMPLERS
// A shader with more than eight samplers has the two arrays of the descriptor
// set as one of sixteen, each place a flat texture or a volume: the GPUs of
// small computers take no more than sixteen images in one shader.
layout(binding=4) uniform sampler2DArray late_images[8];
layout(binding=0) uniform sampler3D early_volumes[8];
vec4 sample_image(uint stage,vec3 uv){
    switch(stage){
    case 0u:return texture(images[0],uv);
    case 1u:return texture(images[1],uv);
    case 2u:return texture(images[2],uv);
    case 3u:return texture(images[3],uv);
    case 4u:return texture(images[4],uv);
    case 5u:return texture(images[5],uv);
    case 6u:return texture(images[6],uv);
    case 7u:return texture(images[7],uv);
    case 8u:return texture(late_images[0],uv);
    case 9u:return texture(late_images[1],uv);
    case 10u:return texture(late_images[2],uv);
    case 11u:return texture(late_images[3],uv);
    case 12u:return texture(late_images[4],uv);
    case 13u:return texture(late_images[5],uv);
    case 14u:return texture(late_images[6],uv);
    case 15u:return texture(late_images[7],uv);
    }
    return vec4(0,0,0,1);
}
vec4 sample_volume(uint stage,vec3 uv){
    switch(stage){
    case 0u:return texture(early_volumes[0],uv);
    case 1u:return texture(early_volumes[1],uv);
    case 2u:return texture(early_volumes[2],uv);
    case 3u:return texture(early_volumes[3],uv);
    case 4u:return texture(early_volumes[4],uv);
    case 5u:return texture(early_volumes[5],uv);
    case 6u:return texture(early_volumes[6],uv);
    case 7u:return texture(early_volumes[7],uv);
    case 8u:return texture(volumes[0],uv);
    case 9u:return texture(volumes[1],uv);
    case 10u:return texture(volumes[2],uv);
    case 11u:return texture(volumes[3],uv);
    case 12u:return texture(volumes[4],uv);
    case 13u:return texture(volumes[5],uv);
    case 14u:return texture(volumes[6],uv);
    case 15u:return texture(volumes[7],uv);
    }
    return vec4(0,0,0,1);
}
#define SAMPLERS 16u
#else
#define sample_image(stage,uv) fetch_texture(int(stage),uv)
#define sample_volume(stage,uv) fetch_volume(int(stage),uv)
#define SAMPLERS 8u
#endif
vec4 shader_sample(uint stage,vec4 c,bool projected){
    if(stage>=SAMPLERS)return vec4(0,0,0,1);uint kind=u.stages[stage].z&255u;
    if(kind==0u)return vec4(0,0,0,1);
    vec3 uv=vec3(c.xy,0);uint p=u.stages[stage].w;
    if(projected&&p>0u&&p<=4u&&c[p-1u]!=0)uv.xy/=c[p-1u];
    if(kind==2u)uv=cube_coords(c.xyz);
    vec4 v=kind==3u?sample_volume(stage,c.xyz):sample_image(stage,uv);
    if((u.stages[stage].z&1024u)!=0u)v=(v*255-128)/127;
    else if((u.stages[stage].z&512u)!=0u)v.xy=(v.xy*255-128)/127;
    return v;
}
vec4 shader_sample2(uint stage,vec4 c,uint mode){
    if(stage>=SAMPLERS||(u.stages[stage].z&255u)==0u)return vec4(0,0,0,1);
    if(mode==0u||(u.stages[stage].z&255u)>=2u)return shader_sample(stage,c,false);
    vec4 v=vec4(0,0,0,1);vec3 uv=vec3(c.xy,0);
    switch(stage){
    case 0u:v=mode==1u?texture(images[0],uv,c.w):textureLod(images[0],uv,c.w);break;
    case 1u:v=mode==1u?texture(images[1],uv,c.w):textureLod(images[1],uv,c.w);break;
    case 2u:v=mode==1u?texture(images[2],uv,c.w):textureLod(images[2],uv,c.w);break;
    case 3u:v=mode==1u?texture(images[3],uv,c.w):textureLod(images[3],uv,c.w);break;
    case 4u:v=mode==1u?texture(images[4],uv,c.w):textureLod(images[4],uv,c.w);break;
    case 5u:v=mode==1u?texture(images[5],uv,c.w):textureLod(images[5],uv,c.w);break;
    case 6u:v=mode==1u?texture(images[6],uv,c.w):textureLod(images[6],uv,c.w);break;
    case 7u:v=mode==1u?texture(images[7],uv,c.w):textureLod(images[7],uv,c.w);break;
#ifdef NEO98_SIXTEEN_SAMPLERS
    case 8u:v=mode==1u?texture(late_images[0],uv,c.w):textureLod(late_images[0],uv,c.w);break;
    case 9u:v=mode==1u?texture(late_images[1],uv,c.w):textureLod(late_images[1],uv,c.w);break;
    case 10u:v=mode==1u?texture(late_images[2],uv,c.w):textureLod(late_images[2],uv,c.w);break;
    case 11u:v=mode==1u?texture(late_images[3],uv,c.w):textureLod(late_images[3],uv,c.w);break;
    case 12u:v=mode==1u?texture(late_images[4],uv,c.w):textureLod(late_images[4],uv,c.w);break;
    case 13u:v=mode==1u?texture(late_images[5],uv,c.w):textureLod(late_images[5],uv,c.w);break;
    case 14u:v=mode==1u?texture(late_images[6],uv,c.w):textureLod(late_images[6],uv,c.w);break;
    case 15u:v=mode==1u?texture(late_images[7],uv,c.w):textureLod(late_images[7],uv,c.w);break;
#endif
    }
    if((u.stages[stage].z&1024u)!=0u)v=(v*255-128)/127;
    else if((u.stages[stage].z&512u)!=0u)v.xy=(v.xy*255-128)/127;
    return v;
}
vec4 texbem(uint stage,vec4 coords,vec4 bump,bool luminance){vec4 m=u.bumps[stage];vec2 uv=coords.xy+vec2(bump.x*m.x+bump.y*m.z,bump.x*m.y+bump.y*m.w);vec4 v=shader_sample(stage,vec4(uv,0,1),false);if(luminance)v.rgb*=saturate(bump.z*u.luminance[stage].x+u.luminance[stage].y);return v;}
vec4 bem(uint stage,vec4 a,vec4 b){vec4 m=u.bumps[stage];return vec4(a.x+b.x*m.x+b.y*m.z,a.y+b.x*m.y+b.y*m.w,a.z,a.w);}
#else
uint shader_bool(uint i){return vc.booleans[i/4u][i%4u];}
#endif
