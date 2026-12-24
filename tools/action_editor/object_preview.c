#include "object_preview.h"
#include "action/action_voxel.h"
#include "actraiser/actraiser_sprite_ownership.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { kWidth=640, kHeight=352, kArea=kWidth*kHeight };
bool EditorObjectPreview_Load(EditorObjectPreview *p,const uint8_t *bytes,size_t size,
    unsigned group,unsigned room,unsigned terrain) {
  if(!p)return false;
  DioramaObjectSnapshot next={0};
  if(!DioramaObjectSnapshot_Decode(bytes,size,&next))return false;
  if (next.view.map_group != group || next.view.map_number != room ||
      next.view.terrain_profile != terrain) {
    DioramaObjectSnapshot_Release(&next);
    return false;
  }
  const bool ok=EditorObjectPreview_Adopt(p,&next);
  DioramaObjectSnapshot_Release(&next);
  return ok;
}
bool EditorObjectPreview_Adopt(EditorObjectPreview *p,DioramaObjectSnapshot *next) {
  if(!p || !next || !next->storage)return false;
  uint32_t *working=p->pixels?p->pixels:calloc(8*kArea,sizeof(uint32_t));
  if(!working)return false;
  DioramaObjectSnapshot_Release(&p->snapshot);
  p->snapshot = *next;
  memset(next, 0, sizeof(*next));
  /* Version 1 captures preceded family facts on independent compositions.
   * Join only within this immutable frame, never retain the actor address as
   * the saved authoring selector. */
  for(unsigned i=0;i<p->snapshot.view.voxel_sprites.count;++i) {
    ActionVoxelSprite *prop=&p->snapshot.view.voxel_sprites.sprites[i];
    for(unsigned j=0;j<p->snapshot.view.actor_count;++j) {
      const ActionEffectActor *actor=&p->snapshot.view.actors[j];
      if(actor->address!=prop->owner || (prop->source && actor->source!=prop->source) ||
          (prop->generation && actor->generation!=prop->generation))continue;
      prop->source = actor->source;
      prop->parent_source = actor->parent_source;
      prop->animation = actor->animation;
      prop->generation = actor->generation;
      break;
    }
  }
  p->pixels = working;
  p->atlas_dirty = true;
  return true;
}
static bool UnlistedProp(const DioramaObjectSnapshotView *v,unsigned i) {
  const uint16_t owner=v->voxel_sprites.sprites[i].owner;
  for(unsigned j=0;j<v->actor_count;++j)if(v->actors[j].address==owner)return false;
  for(unsigned j=0;j<i;++j)if(v->voxel_sprites.sprites[j].owner==owner)return false;
  return true;
}
unsigned EditorObjectPreview_ItemCount(const EditorObjectPreview *p) {
  if(!p || !p->snapshot.storage)return 0;
  const DioramaObjectSnapshotView *v=&p->snapshot.view;
  unsigned count=v->actor_count;
  for(unsigned i=0;i<v->voxel_sprites.count;++i)if(UnlistedProp(v,i))++count;
  return count;
}
bool EditorObjectPreview_Item(const EditorObjectPreview *p,const DioramaScene *scene,
    unsigned index,EditorObjectPreviewItem *out) {
  if(!p || !out || index>=EditorObjectPreview_ItemCount(p))return false;
  const DioramaObjectSnapshotView *v=&p->snapshot.view;
  *out=(EditorObjectPreviewItem){.index=index,.visible=true,.width_scale=1};
  if(index<v->actor_count) {
    const ActionEffectActor *a=&v->actors[index];
    out->owner = a->address;
    out->source = a->source;
    out->parent = a->parent_source;
    out->animation = a->animation;
    out->priority = a->priority;
    out->visible = a->visible;
    out->player=a->player;
    const float radius=a->body_radius?a->body_radius:8;
    out->capture_x = a->x - v->world_x - radius;
    out->capture_y = a->y - v->world_y - radius;
    out->width = 2 * radius;
    out->height = fmaxf(2 * radius, a->feet_y - a->y + radius);
  } else {
    unsigned at=v->actor_count;
    for(unsigned i=0;i<v->voxel_sprites.count;++i)
      if(UnlistedProp(v,i) && at++==index){out->owner=v->voxel_sprites.sprites[i].owner;break;}
  }
  bool bounds=false;
  ActionVoxelSprite resolved={.source=out->source,.parent_source=out->parent,
      .animation=out->animation,.shape=kActionVoxelSpriteGenericShape};
  for(unsigned i=0;i<v->voxel_sprites.count;++i) {
    const ActionVoxelSprite *prop=&v->voxel_sprites.sprites[i];
    if(prop->owner!=out->owner)continue;
    if(!bounds) {
      resolved = *prop;
      out->owner_tag = prop->owner_tag;
      out->priority = prop->priority;
      out->capture_x = prop->x;
      out->capture_y = prop->y;
      out->width = prop->width;
      out->height = prop->height;
    } else {
      const float x0=fminf(out->capture_x,prop->x),y0=fminf(out->capture_y,prop->y);
      out->width=fmaxf(out->capture_x+out->width,prop->x+prop->width)-x0;
      out->height=fmaxf(out->capture_y+out->height,prop->y+prop->height)-y0;
      out->capture_x = x0;
      out->capture_y = y0;
    }
    bounds=true;
  }
  ActionVoxelSprite_Resolve(&resolved,scene?ActionVoxel_Edits(scene->voxel_geometry):NULL);
  out->source = resolved.source;
  out->parent = resolved.parent_source;
  out->animation = resolved.animation;
  out->shape = resolved.shape;
  out->mode = resolved.presentation_mode;
  const ActionVoxelGeometry *geometry=scene?scene->voxel_geometry:NULL;
  ActionVoxelSprite_Depth(&resolved,ActionVoxel_PlayRecess(geometry),ActionVoxel_Depth(geometry),
      &out->offset,&out->thickness);
  out->width_scale=resolved.width_scale;
  if (!(resolved.presentation_fields & kDioramaVoxelObject_Thickness) &&
      resolved.shape == kActRaiserSpriteProp_WallTorch &&
      resolved.presentation_mode != kDioramaVoxelObject_Extruded)
    out->thickness=0;
  const bool supported =
      scene && ActionVoxel_Active(scene->voxel_geometry, scene->map_group, scene->map_number);
  out->can_extrude=bounds && out->source && supported;
  out->active=bounds && supported && ActionVoxelSprite_IsModeled(&resolved);
  return true;
}
bool EditorObjectPreview_ItemPixel(const EditorObjectPreview *p,unsigned index,int x,int y) {
  EditorObjectPreviewItem item;
  if(!EditorObjectPreview_Item(p,NULL,index,&item))return false;
  const DioramaObjectSnapshotView *v=&p->snapshot.view;
  if(x<0 || y<0 || x>=v->width || y>=v->height)return false;
  for(unsigned i=0;i<v->voxel_sprites.count;++i) {
    const ActionVoxelSprite *prop=&v->voxel_sprites.sprites[i];
    if(prop->owner!=item.owner || !prop->owner_tag || !v->attributes[prop->priority])continue;
    const int px=x-(int)prop->x,py=y-(int)prop->y;
    if (px < 0 || py < 0 || px >= prop->width || py >= prop->height ||
        !(prop->rows[py] & (UINT64_C(1) << px)))
      continue;
    if (v->attributes[prop->priority][(size_t)y * v->attribute_pitch[prop->priority] + x] >> 24 ==
        prop->owner_tag)
      return true;
  }
  return false;
}
bool EditorObjectPreview_ItemInk(const EditorObjectPreview *p,unsigned index,int x,int y) {
  EditorObjectPreviewItem item;
  if(!EditorObjectPreview_Item(p,NULL,index,&item))return false;
  const DioramaObjectSnapshotView *v=&p->snapshot.view;
  for(unsigned i=0;i<v->voxel_sprites.count;++i) {
    const ActionVoxelSprite *prop=&v->voxel_sprites.sprites[i];
    const int px=x-(int)prop->x,py=y-(int)prop->y;
    if(prop->owner==item.owner && px>=0 && py>=0 && px<prop->width && py<prop->height &&
        (prop->rows[py]&(UINT64_C(1)<<px)))return true;
  }
  return false;
}
void EditorObjectPreview_Reset(EditorObjectPreview *p,ArRenderDevice *device) {
  if(!p)return;
  DioramaObjectSnapshot_Release(&p->snapshot);
  ArRenderDevice_DestroyTexture(device,p->atlas);
  free(p->pixels);
  memset(p, 0, sizeof(*p));
}
/* Shared projection math reports what this view can actually see, including
 * drawable OBJ apron columns. Require only that footprint, not every unused
 * guard pixel. Voxel play recess contracts UVs toward the capture centre;
 * including that centre also conservatively covers the contracted range. */
static bool Covered(const DioramaObjectSnapshotView *source,const DioramaCapture *capture,
    const DioramaView *view,const DioramaScene *scene,int origin_x,int origin_y) {
  for(unsigned band=0;band<4;++band) {
    ArRenderRectF footprint;
    if(!Diorama_ResolveCaptureFootprint(capture,view,scene,
        DioramaPlaneForObjectPriority(band),&footprint))continue;
    const float x0=fmaxf(-capture->obj_apron,fminf(capture->width*.5f,footprint.x));
    const float y0=fmaxf(0,fminf(capture->height*.5f,footprint.y));
    const float x1 = fminf(capture->width + capture->obj_apron,
                           fmaxf(capture->width * .5f, footprint.x + footprint.w));
    const float y1=fminf(capture->height,fmaxf(capture->height*.5f,footprint.y+footprint.h));
    if(x1<=x0 || y1<=y0)continue;
    const float left=origin_x+capture->obj_apron+x0,top=origin_y+y0;
    const float right=origin_x+capture->obj_apron+x1,bottom=origin_y+y1;
    if(left<source->world_x-0.01f || top<source->world_y-0.01f ||
        right>source->world_x+source->width+0.01f ||
        bottom>source->world_y+source->height+0.01f)return false;
  }
  return true;
}
static bool Texture(ArRenderDevice *device,ArRenderTexture *texture,int width,int height) {
  if(ArRenderTexture_IsValid(*texture))return true;
  const ArRenderTextureDesc desc={.width=width,.height=height,
    .format=kArRenderPixelFormat_Argb8888,.usage=kArRenderTextureUsage_Streaming,
    .filter=kArRenderFilter_Nearest,.blend=kArRenderBlendMode_Alpha};
  return ArRenderDevice_CreateTexture(device,&desc,texture);
}
bool EditorObjectPreview_Capture(EditorObjectPreview *p,ArRenderDevice *device,
    DioramaCapture *capture,const DioramaView *view,DioramaScene *scene,bool voxel,
    ArRenderTexture textures[kDioramaPlane_Count],const uint8_t *pixels[kDioramaPlane_Count],
    unsigned *uploads) {
  if(!p || !p->snapshot.storage || !p->pixels)return false;
  const DioramaObjectSnapshotView *source=&p->snapshot.view;
  if(source->map_group!=scene->map_group || source->map_number!=scene->map_number ||
      source->layer_section!=scene->layer_section)return false;
  const int width=capture->width+2*capture->obj_apron,height=capture->height;
  if(width<=0 || width>kWidth || height<=0 || height>kHeight)return false;
  const int origin_x=capture->bg1_camera_x-(capture->width-256)/2-capture->obj_apron;
  const int origin_y=capture->camera_y-capture->authentic_y0;
  scene->effect_obj_priority_mask|=15;
  if(!Covered(source,capture,view,scene,origin_x,origin_y))return false;
  const int dx=source->world_x-origin_x,dy=source->world_y-origin_y;
  const int sx=dx<0?-dx:0,sy=dy<0?-dy:0;
  const int tx=dx>0?dx:0,ty=dy>0?dy:0;
  int copy_width=(int)source->width-sx,copy_height=(int)source->height-sy;
  if(copy_width>width-tx)copy_width=width-tx;
  if(copy_height>height-ty)copy_height=height-ty;
  memset(p->pixels,0,8*kArea*sizeof(uint32_t));
  for(unsigned band=0;band<4;++band) {
    uint32_t *color=p->pixels+(2*band)*kArea,*attr=color+kArea;
    for(int y=0;y<copy_height && copy_width>0;++y) {
      if(source->obj[band])memcpy(color+(ty+y)*kWidth+tx,
          source->obj[band]+(sy+y)*source->obj_pitch[band]+sx,copy_width*4);
      if(source->attributes[band])memcpy(attr+(ty+y)*kWidth+tx,
          source->attributes[band]+(sy+y)*source->attribute_pitch[band]+sx,copy_width*4);
    }
  }
  p->props=(ActionVoxelSpriteFrame){0};
  scene->voxel_sprites = NULL;
  scene->voxel_sprite_atlas = ArRenderTexture_Invalid();
  bool modeled[4]={false};
  /* Atlas handoff must succeed before any native winner is removed. */
  if (voxel && ActionVoxel_Active(scene->voxel_geometry, scene->map_group, scene->map_number) &&
      source->voxel_sprites.count) {
    if(!Texture(device,&p->atlas,kVoxelSpriteAtlasWidth,kVoxelSpriteAtlasHeight))return false;
    if(p->atlas_dirty) {
      if (!ArRenderDevice_UpdateTexture(device, p->atlas, NULL, source->atlas,
                                        source->atlas_pitch * 4))
        return false;
      p->atlas_dirty = false;
      if (uploads) ++*uploads;
    }
    p->props=source->voxel_sprites;
    for(unsigned i=0;i<p->props.count;++i) {
      ActionVoxelSprite *prop = &p->props.sprites[i];
      prop->x += dx;
      prop->y += dy;
      ActionVoxelSprite_Resolve(prop,ActionVoxel_Edits(scene->voxel_geometry));
      if(!ActionVoxelSprite_IsModeled(prop))continue;
      modeled[prop->priority]=true;
      uint32_t *color=p->pixels+2*prop->priority*kArea;
      ActionVoxelSprite_RemoveNative(prop,width,height,color,kWidth,color+kArea,kWidth);
    }
    scene->voxel_sprites = &p->props;
    scene->voxel_sprite_atlas = p->atlas;
  }
  for(unsigned band=0;band<4;++band) {
    uint32_t *color=p->pixels+2*band*kArea,*attr=color+kArea;
    if(source->owner_tags)for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
          const unsigned offset = y * kWidth + x;
          const uint32_t a = attr[offset];
          attr[offset] =
              (a >> 24) && !(modeled[band] && !color[offset]) ? a | UINT32_C(0xff000000) : 0;
    }
    const unsigned plane = DioramaPlaneForObjectPriority(band),
                   attribute = kDioramaPlane_ObjAttributes0 + band;
    if(!Texture(device,&textures[plane],kWidth,kHeight) ||
        !Texture(device,&textures[attribute],kWidth,kHeight) ||
        !ArRenderDevice_UpdateTexture(device,textures[plane],NULL,color,kWidth*4) ||
        !ArRenderDevice_UpdateTexture(device,textures[attribute],NULL,attr,kWidth*4))return false;
    pixels[plane] = (const uint8_t *)color;
    pixels[attribute] = (const uint8_t *)attr;
    if(uploads)*uploads+=2;
    scene->additive_plane_mask&=~(1u<<plane);
    if(source->additive_priority_mask&(1u<<band))scene->additive_plane_mask|=1u<<plane;
  }
  return true;
}
