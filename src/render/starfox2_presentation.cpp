#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/emissive_shapes.hpp"
#include "starfox/render/emissive_model_draw.hpp"
#include "starfox/render/gpu_raster.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace starfox::render {
namespace {
bool continuous(const RenderPose& a,const RenderPose& b,bool spans_camera=false) noexcept {
    return (spans_camera || (a.z>0 && b.z>0)) && a.use_rotation_matrix==b.use_rotation_matrix
        && a.force_colour==b.force_colour && a.forced_colour==b.forced_colour
        && a.scale==b.scale && std::abs(a.vanish_x-b.vanish_x)<64 && std::abs(a.vanish_y-b.vanish_y)<64
        && std::abs(a.x-b.x)<2048.0 && std::abs(a.y-b.y)<2048.0
        && std::abs(a.z-b.z)<2048.0;
}
bool settled_letter_geometry(const simulation::Starfox2DrawPacket& a,
    const simulation::Starfox2DrawPacket& b) noexcept {
    // Palette/colour-frame changes intentionally keep the cartridge inks.
    // Geometry must finish moving before that native-pixel shortcut is safe.
    return a.shape_address==b.shape_address && a.shape_bank==b.shape_bank
        && a.point_pointer==b.point_pointer && a.face_pointer==b.face_pointer
        && a.x==b.x && a.y==b.y && a.z==b.z && a.rotation_matrix==b.rotation_matrix
        && a.vanish_x==b.vanish_x && a.vanish_y==b.vanish_y
        && a.animation_frame==b.animation_frame && a.explosion_count==b.explosion_count
        && a.native_culled==b.native_culled;
}
bool known_model_identity(const simulation::Starfox2DrawPacket& packet) noexcept {
    // scene_object_key proves an ALLST owner with bank $7e. Record-address
    // fallbacks and standalone shape keys do not prove a persistent entity.
    return (packet.source_key&0x00ff0000U)==0x007e0000U && (packet.source_key&0xffffU)!=0;
}
bool owned_mesh(const simulation::Starfox2DrawPacket& packet) noexcept {
    // A completed normal draw keeps its draw-list pointer as its owner.
    // Its streams/transform remain valid when ALLST lookup fails or another
    // wall covers every native pixel. Persistent identity is needed separately
    // to follow that object between source jobs.
    // Quick rejects, stand-alone shapes and overlay passes do not own records.
    return !packet.shadow && !packet.native_culled
        && packet.native_owner && packet.native_owner<0x8000U
        && packet.source_draw_record==packet.native_owner;
}
bool recovered_mesh(const simulation::Starfox2DrawPacket& packet) noexcept {
    // Shadows only enter this path at the late horizontal outcode test.
    // Their selected, flattened stream already passed the vertex Z test.
    // Its pivot alone can be behind the camera while a face remains visible.
    return packet.native_culled && packet.source_draw_record && !packet.native_owner
        && (!packet.shadow || known_model_identity(packet));
}
bool owned_shadow(const simulation::Starfox2DrawPacket& packet) noexcept {
    return packet.shadow && !packet.native_culled && known_model_identity(packet)
        && packet.source_draw_record && packet.source_draw_record<0x7fffU
        && packet.native_owner==(packet.source_draw_record|0x8000U);
}
bool compatible_point_frames(const assets::ShapeFrame& a,const assets::ShapeFrame& b) noexcept {
    if(a.vertices.empty() || a.vertices.size()!=b.vertices.size() || a.vertices.size()>4096
        || a.word_coordinates.size()!=a.vertices.size() || a.word_coordinates!=b.word_coordinates
        || a.point_blocks.size()!=b.point_blocks.size())return false;
    for(std::size_t i=0;i<a.point_blocks.size();++i)
        if(a.point_blocks[i].encoding!=b.point_blocks[i].encoding
            || a.point_blocks[i].source_points.size()!=b.point_blocks[i].source_points.size())return false;
    return true;
}
std::size_t morph_storage(const assets::Shape& shape,const assets::ShapeFrame& frame) noexcept {
    std::size_t bytes=sizeof(shape)+shape.name.size()+frame.vertices.size()*sizeof(assets::Vec3i)
        +frame.word_coordinates.size()+shape.visibilities.size()*sizeof(assets::Visibility)
        +shape.bsp_nodes.size()*sizeof(assets::BspNode)+shape.bsp_leaves.size()*sizeof(assets::BspLeaf)
        +shape.colour_words.size()*2;
    for(const auto& block:frame.point_blocks)bytes+=sizeof(block)+block.source_points.size()*sizeof(assets::Vec3i);
    const auto faces=[&](const auto& list){for(const auto& face:list)bytes+=sizeof(face)+face.vertex_indices.size();};
    faces(shape.faces);
    for(const auto& batch:shape.face_batches){bytes+=sizeof(batch);faces(batch.faces);}
    for(const auto& material:shape.colour_materials)bytes+=sizeof(material)+material.animation_frames.size()*2;
    for(const auto& texture:shape.textures)bytes+=sizeof(texture)+texture.texels.size();
    return bytes;
}
std::unique_ptr<assets::Shape> morph_shape(const assets::Shape& source,
    const assets::ShapeFrame& a,const assets::ShapeFrame& b,double alpha) {
    auto out=std::make_unique<assets::Shape>();
    // Copy topology/materials, but not every unused decoded animation frame.
    // Normals are authored once per face, not per point frame: keep them exact.
    out->name=source.name;out->header=source.header;out->declared_frame_count=source.declared_frame_count;
    out->visibilities=source.visibilities;out->faces=source.faces;out->face_batches=source.face_batches;
    out->bsp_nodes=source.bsp_nodes;out->bsp_leaves=source.bsp_leaves;out->bsp_root_address=source.bsp_root_address;
    out->colour_words=source.colour_words;out->colour_materials=source.colour_materials;out->textures=source.textures;
    out->diffuse_shade_tables=source.diffuse_shade_tables;out->has_diffuse_shade_tables=source.has_diffuse_shade_tables;
    out->vertices=b.vertices;out->word_coordinates=b.word_coordinates;out->point_blocks=b.point_blocks;
    const auto blend=[&](assets::Vec3i x,assets::Vec3i y) {
        const auto coordinate=[&](auto p,auto q){return static_cast<std::int32_t>(std::lround(std::lerp(double(p),double(q),alpha)));};
        return assets::Vec3i{coordinate(x.x,y.x),coordinate(x.y,y.y),coordinate(x.z,y.z)};
    };
    for(std::size_t i=0;i<out->vertices.size();++i)out->vertices[i]=blend(a.vertices[i],b.vertices[i]);
    for(std::size_t i=0;i<out->point_blocks.size();++i)
        for(std::size_t j=0;j<out->point_blocks[i].source_points.size();++j)
            out->point_blocks[i].source_points[j]=blend(a.point_blocks[i].source_points[j],b.point_blocks[i].source_points[j]);
    return out;
}
}
RenderPose starfox2_source_pose(const simulation::Starfox2DrawPacket& packet) {
    RenderPose pose;
    pose.x=packet.x;pose.y=packet.y;pose.z=packet.z;
    pose.rotation_matrix=packet.rotation_matrix;pose.use_rotation_matrix=true;
    pose.source_lighting_matrix=packet.rotation_matrix;pose.use_source_lighting_state=true;
    pose.source_depth=packet.z;
    pose.vanish_x=packet.vanish_x;pose.vanish_y=packet.vanish_y;
    // MOBJ msh_frames masks the point-frame selector before its modulo loop.
    // Colour/material animation uses its separate, unmodified source counter.
    pose.animation_frame=packet.animation_frame&63U;pose.colour_frame=packet.colour_frame;
    pose.texture_scroll_x=packet.texture_scroll_x;pose.texture_scroll_y=packet.texture_scroll_y;
    pose.explosion_progress=static_cast<std::uint8_t>(packet.explosion_count);
    // MOBJ's truecolourshadow keeps the alternate mesh's own materials.
    pose.force_colour=packet.shadow && !(packet.source_flags&0x1000U);
    pose.forced_colour=9;
    pose.continuous_geometry=true;pose.subpixel_projection=true;
    return pose;
}
bool starfox2_requires_texture_spans(const assets::Shape& shape,const RenderPose& pose) noexcept {
    if(pose.simple_scaled_sprite || pose.force_colour || pose.palette_override || shape.textures.empty())return false;
    const auto textured=[&](const auto& face) {
        return !face.sprite && face.vertex_indices.size()>=3
            && texture_for_colour(shape,face.colour_id,pose.colour_frame)!=nullptr;
    };
    if(std::any_of(shape.faces.begin(),shape.faces.end(),textured))return true;
    return std::any_of(shape.face_batches.begin(),shape.face_batches.end(),[&](const auto& batch) {
        return std::any_of(batch.faces.begin(),batch.faces.end(),textured);
    });
}
namespace {
std::uint64_t identity(const simulation::Starfox2DrawPacket& packet) noexcept {
    return (std::uint64_t(packet.source_key)<<1U)|unsigned(packet.shadow);
}
std::uint64_t shape_key(const simulation::Starfox2DrawPacket& packet) noexcept {
    std::uint64_t value=14695981039346656037ULL;
    for(const auto field:{packet.shape_address,std::uint32_t(packet.colour_pointer),
            std::uint32_t(packet.point_pointer),std::uint32_t(packet.face_pointer),std::uint32_t(packet.shape_bank),
            std::uint32_t(packet.shadow)})
        value=(value^field)*1099511628211ULL;
    return value;
}
template<class Packet>
const Packet* previous_effect(const Packet* old,const Packet& packet) noexcept {
    if(!old || old->generation!=packet.generation || old->view_index!=packet.view_index
        || old->source_cycles>=packet.source_cycles || old->z<=0 || packet.z<=0
        || std::abs(int(old->x)-packet.x)>=2048 || std::abs(int(old->y)-packet.y)>=2048
        || std::abs(int(old->z)-packet.z)>=2048
        || std::abs(int(old->vanish_x)-packet.vanish_x)>=64
        || std::abs(int(old->vanish_y)-packet.vanish_y)>=64)return nullptr;
    return old;
}
// Both lists remain immutable until capture. Resolve each unique lifetime
// once per source frame, even if several interpolated poses use the pair.
template<class Packet>
void match_effects(const std::vector<Packet>& previous,const std::vector<Packet>& current,
    std::vector<const Packet*>& matches) {
    matches.assign(current.size(),nullptr);
    if(current.empty() || previous.empty())return;
    std::unordered_map<std::uint64_t,std::size_t> indices;
    indices.reserve(current.size());
    for(std::size_t i=0;i<current.size();++i) {
        if(!current[i].source_key)continue;
        auto [it,unique]=indices.emplace(current[i].source_key,i);
        if(!unique)it->second=current.size();
    }
    for(const auto& old:previous) {
        const auto it=indices.find(old.source_key);
        if(it==indices.end() || it->second==current.size())continue;
        auto& match=matches[it->second];
        if(match) {
            match=nullptr;
            it->second=current.size();
        } else match=&old;
    }
}
struct EffectProjection {double x{},y{},end_x{},end_y{},extent{};};
// The captured endpoints retain signed FMULT and the source reciprocal table.
// Between them, interpolate view space and smoothly carry the small endpoint
// quantization offsets; integer reciprocal lookup must not step at host rate.
double effect_coordinate(double old_value,double value,double old_z,double z,
    double old_vanish,double vanish,double old_projected,double projected,double alpha) noexcept {
    const auto old_ideal=old_vanish+old_value*starfox2_focal_length/old_z;
    const auto ideal=vanish+value*starfox2_focal_length/z;
    return std::lerp(old_vanish,vanish,alpha)+std::lerp(old_value,value,alpha)
        *starfox2_focal_length/std::lerp(old_z,z,alpha)
        +std::lerp(old_projected-old_ideal,projected-ideal,alpha);
}
template<class Point>
EffectProjection project_effect(const Point& packet,const Point* old,double alpha) noexcept {
    EffectProjection result{double(packet.projected_x),double(packet.projected_y),
        double(packet.projected_end_x),double(packet.projected_end_y)};
    if(!old || !old->projected_valid || !std::isfinite(alpha) || alpha>=1.)return result;
    alpha=std::clamp(alpha,0.,1.);
    const auto coordinate=[&](auto previous,auto current,auto old_vanish,auto vanish,
        auto old_projected,auto projected,auto old_z,auto z) {
        return effect_coordinate(previous,current,old_z,z,old_vanish,vanish,old_projected,projected,alpha);
    };
    result.x=coordinate(old->x,packet.x,old->vanish_x,packet.vanish_x,
        old->projected_x,packet.projected_x,old->z,packet.z);
    result.y=coordinate(old->y,packet.y,old->vanish_y,packet.vanish_y,
        old->projected_y,packet.projected_y,old->z,packet.z);
    if(packet.line && old->previous_z>0 && packet.previous_z>0) {
        result.end_x=coordinate(old->previous_x,packet.previous_x,old->vanish_x,packet.vanish_x,
            old->projected_end_x,packet.projected_end_x,old->previous_z,packet.previous_z);
        result.end_y=coordinate(old->previous_y,packet.previous_y,old->vanish_y,packet.vanish_y,
            old->projected_end_y,packet.projected_end_y,old->previous_z,packet.previous_z);
    }
    return result;
}
EffectProjection project_effect(const simulation::Starfox2SpritePacket& packet,
    const simulation::Starfox2SpritePacket* old,double alpha) noexcept {
    EffectProjection result{double(packet.projected_x),double(packet.projected_y),0,0,
        double(packet.projected_extent)};
    if(!old || !old->projected_valid || !std::isfinite(alpha) || alpha>=1.)return result;
    alpha=std::clamp(alpha,0.,1.);
    result.x=effect_coordinate(old->x,packet.x,old->z,packet.z,old->vanish_x,packet.vanish_x,
        old->projected_x,packet.projected_x,alpha);
    result.y=effect_coordinate(old->y,packet.y,old->z,packet.z,old->vanish_y,packet.vanish_y,
        old->projected_y,packet.projected_y,alpha);
    // MDSPRITE caps the projected diameter, not the world-space size.
    // Treating that cap as a projection error can collapse a close sprite
    // between two fully enlarged poses.
    const auto diameter=[](const auto& p) {
        return p.projected_extent==240 ? std::max(240.,p.source_extent*starfox2_focal_length/p.z)
                                       : double(p.projected_extent);
    };
    result.extent=std::clamp(effect_coordinate(old->source_extent,packet.source_extent,old->z,packet.z,
        0,0,diameter(*old),diameter(packet),alpha),1.,240.);
    return result;
}
void effect_span(RasterCommands& commands,int left,int top,int right,int bottom,unsigned ink) {
    RasterCommand command;command.left=left;command.top=top;command.right=right;command.bottom=bottom;
    command.even=command.odd=ink;command.tag=unsigned(PixelLayer::world_geometry);commands.add(command);
}
template<class Point>
void point_commands(RasterCommands& commands,const Point& packet,const EffectProjection& point,
    double offset_x,double offset_y,unsigned scale,unsigned palette_base) {
    const auto stored=[&](double p){return int(std::lround(std::clamp(p,-65536.,65536.)*scale));};
    const auto x=stored(point.x+offset_x),y=stored(point.y+offset_y);
    if(!packet.line) {
        effect_span(commands,x,y,x+std::max(1U,unsigned(packet.pixel_width))*scale,
            y+std::max(1U,unsigned(packet.pixel_height))*scale,palette_base+packet.ink);
        return;
    }
    // Native line endpoints use the same integer point raster convention;
    // stored coordinates retain fractional movement at higher render scales.
    int px=x,py=y,end_x=stored(point.end_x+offset_x),end_y=stored(point.end_y+offset_y);
    double first=0,last=1;
    const auto clip=[&](double direction,double distance) {
        if(direction==0)return distance>=0;
        const auto crossing=distance/direction;
        if(direction<0)first=std::max(first,crossing);else last=std::min(last,crossing);
        return first<=last;
    };
    const double line_x=end_x-px,line_y=end_y-py;
    if(!clip(-line_x,px+int(scale)) || !clip(line_x,int(commands.width())-1-px)
        || !clip(-line_y,py+int(scale)) || !clip(line_y,int(commands.height())-1-py))return;
    end_x=int(std::lround(px+line_x*last));end_y=int(std::lround(py+line_y*last));
    px=int(std::lround(px+line_x*first));py=int(std::lround(py+line_y*first));
    const int dx=std::abs(end_x-px),sx=px<end_x?1:-1,dy=-std::abs(end_y-py),sy=py<end_y?1:-1;
    int error=dx+dy;
    for(unsigned count=0;count<=commands.width()+commands.height()+scale*2;++count) {
        effect_span(commands,px,py,px+int(scale),py+int(scale),palette_base+packet.ink);
        if(px==end_x && py==end_y)break;
        const int twice=error*2;
        if(twice>=dy){error+=dy;px+=sx;}
        if(twice<=dx){error+=dx;py+=sy;}
    }
}
}

static RenderPose interpolate_pose(const RenderPose& previous,const RenderPose& current,
    double alpha,bool spans_camera,bool shadow=false) noexcept {
    auto pose=current;
    if(!std::isfinite(alpha) || alpha>=1.0 || !continuous(previous,current,spans_camera))return pose;
    alpha=std::clamp(alpha,0.0,1.0);
    pose.x=std::lerp(previous.x,current.x,alpha);
    pose.y=std::lerp(previous.y,current.y,alpha);
    pose.z=std::lerp(previous.z,current.z,alpha);
    pose.vanish_x=std::lerp(previous.vanish_x,current.vanish_x,alpha);
    pose.vanish_y=std::lerp(previous.vanish_y,current.vanish_y,alpha);
    if(current.explosion_progress && previous.explosion_progress<=current.explosion_progress
        && current.explosion_progress-previous.explosion_progress<=4)
        pose.explosion_phase=std::lerp(double(previous.explosion_progress),double(current.explosion_progress),alpha);
    // MOBJ flattens the local Y axis before applying the camera matrix.
    // Normalizing this singular transform as a rotation lifts the shadow.
    if(shadow && pose.use_rotation_matrix) {
        for(std::size_t i=0;i<pose.rotation_matrix.size();++i)
            pose.rotation_matrix[i]=std::int16_t(std::lround(std::lerp(
                double(previous.rotation_matrix[i]),double(current.rotation_matrix[i]),alpha)));
    } else if(pose.use_rotation_matrix)pose.rotation_matrix=simulation::interpolate_rotation_matrix_q15(
        previous.rotation_matrix,current.rotation_matrix,alpha);
    pose.subpixel_projection=true;pose.continuous_geometry=true;
    return pose;
}

RenderPose interpolate_starfox2_pose(const RenderPose& previous,const RenderPose& current,
    double alpha) noexcept {
    return interpolate_pose(previous,current,alpha,false);
}

struct Starfox2Presentation::Impl {
    const assets::RomImage& source_rom;
    std::uint32_t depth_tables{};
    assets::ShapeDecoder decoder;
    simulation::Starfox2SceneFrame previous,current;
    struct HudPart {
        int left=256,top=224,right=-1,bottom=-1;
        unsigned tag{},ink{};
        std::array<int,4> endpoints{};
        bool line{};
        int x(bool end)const{return line?endpoints[end?2:0]:(end!=bool(tag&16))?right:left;}
        int y(bool end)const{return line?endpoints[end?3:1]:(end!=bool(tag&32))?bottom:top;}
    };
    std::array<HudPart,16> hud{},old_hud{};
    void capture_hud() {
        old_hud=hud;hud={};
        const auto width=current.screen.width;
        if(!width || !current.bitmap_layers_valid || current.overlay_pixels.size()!=current.overlay_coverage.size())return;
        for(std::size_t i=0;i<current.overlay_coverage.size();++i) {
            const unsigned tag=current.overlay_coverage[i],part=tag&15U;
            if(part<2 || part>=hud.size())continue;
            auto& h=hud[part];
            const int x=int(i%width),y=int(i/width);
            h.tag=tag;h.ink=current.overlay_pixels[i];
            h.left=std::min(h.left,x);h.right=std::max(h.right,x);
            h.top=std::min(h.top,y);h.bottom=std::max(h.bottom,y);
        }
        for(unsigned k=4;k<12;++k)if(hud[k].tag) {
            auto& h=hud[k];
            h.endpoints={h.x(false),h.y(false),h.x(true),h.y(true)};
            h.line=true;
        }
        // MHUD draws the upper, vertical and lower triangle edges in that
        // order. The later edge owns each shared vertex in the final bitmap,
        // so the earlier edge's bounding box can lose its actual endpoint.
        // Restore only a neighbouring vertex one raster step away; a clipped
        // edge must not borrow an unrelated point farther along its sibling.
        const auto join=[&](unsigned edge,bool end,unsigned neighbour,bool neighbour_end) {
            auto& a=hud[edge];const auto& b=hud[neighbour];
            if(!a.tag || !b.tag || std::abs(a.x(end)-b.x(neighbour_end))>1
                || std::abs(a.y(end)-b.y(neighbour_end))>1)return;
            a.endpoints[end?2:0]=b.x(neighbour_end);
            a.endpoints[end?3:1]=b.y(neighbour_end);
        };
        for(unsigned side=0;side<2;++side) {
            join(6+side,false,10+side,false);
            join(6+side,true,8+side,false);
            join(8+side,true,10+side,true);
        }
        // A zero-width MDRAWSOLIDBOX emits no pixels. The unchanged source
        // outline proves that the absent fill is zero HP, rather than a
        // newly spawned or removed meter.
        const auto& outline=hud[15];const auto& old_outline=old_hud[15];
        if(outline.tag && old_outline.tag && outline.left==old_outline.left
            && outline.right==old_outline.right && outline.top==old_outline.top
            && outline.bottom==old_outline.bottom) {
            const auto empty=[](HudPart part){part.right=part.left-1;return part;};
            if(!hud[14].tag && old_hud[14].tag)hud[14]=empty(old_hud[14]);
            if(!old_hud[14].tag && hud[14].tag)old_hud[14]=empty(hud[14]);
        }
    }
    std::vector<const simulation::Starfox2DustPacket*> dust_history;
    std::vector<const simulation::Starfox2ParticlePacket*> particle_history;
    std::vector<const simulation::Starfox2SpritePacket*> sprite_history;
    std::chrono::nanoseconds source_time{},interval{};
    std::uint64_t epoch{};
    bool captured{};
    bool replace_bitmap{};
    Framebuffer frame{256,224};
    Framebuffer shadow_target{256,224};
    Framebuffer coverage_probe{0,0};
    RasterCommands shadow_spans;
    std::unique_ptr<Framebuffer> emissive_frame;
    SurfaceBuffer surfaces{256,224};
    std::vector<std::uint8_t> late_pixels;
    std::unordered_map<std::uint64_t,assets::Shape> shapes;
    std::unordered_map<std::uint64_t,assets::Shape> entrance_passages;
    std::unordered_set<std::uint32_t> passage,entrance_door,plane_commands;
    std::unordered_set<std::uint32_t> weapon_steps,transform_steps;
    bool advances_weapon(std::uint16_t from,std::uint16_t to) const {
        return weapon_steps.contains((std::uint32_t(from)<<16U)|to);
    }
    std::unordered_set<std::uint64_t> unsupported;
    std::unordered_set<std::uint32_t> lettering,emissive,unlit,carrier,structures,fire_columns,asteroids;
    std::size_t supported_count{},rejected_count{},unconfirmed_shadow_count{};
    std::vector<Starfox2PresentedModel> presented_models;
    std::vector<std::size_t> pose_indices;
    // Each pointer is immutable through the following draw. The GPU's
    // recording-scoped pointer/frame caches cannot alias the next morph.
    std::array<std::vector<std::unique_ptr<assets::Shape>>,2> morphed_shapes;
    unsigned morph_buffer{};
    std::array<std::vector<std::unique_ptr<RasterCommands>>,2> effect_batches;
    std::uint32_t sprite_reciprocals{};
    std::uint16_t fiery_font{};
    std::vector<simulation::Starfox2ColourWindowCircle> presented_windows;
    std::unordered_map<const simulation::Starfox2DrawPacket*,bool> source_coverage_valid;
    // Native endpoint coverage depends on the source snapshot and canvas,
    // never on the intermediate pose. Cache only complete effect batches.
    unsigned checked_effect_width{};
    // A source packet can share its owner with other sprites and dust.
    // Key by packet address within this capture, never by owner alone.
    std::unordered_map<const void*,RasterCommands> effect_endpoints;
    std::vector<std::uint16_t> mismatched_effect_owners;
    // The bitmap contains only the final visible owner at each pixel.
    // Index its horizontal runs once, instead of scanning it for every mesh.
    struct InkRun {unsigned y,first,end;};
    std::unordered_map<std::uint16_t,std::vector<InkRun>> owner_runs;
    std::unordered_map<std::uint16_t,std::size_t> earliest_owner;
    bool order_indexed{};
    void index_order() {
        if(order_indexed)return;
        order_indexed=true;
        earliest_owner.clear();
        // model_index counts previously submitted meshes. A sprite with
        // index i precedes mesh i, and follows mesh i-1. Keep the earliest
        // possible write when multiple passes share an owner.
        const auto remember=[&](std::uint16_t owner,std::size_t index) {
            if(!owner || owner==0xffff || index>current.draws.size())return;
            auto [it,added]=earliest_owner.try_emplace(owner,index);
            if(!added)it->second=std::min(it->second,index);
        };
        for(std::size_t i=0;i<current.draws.size();++i) {
            const auto& draw=current.draws[i];
            if(!draw.native_culled)remember(draw.native_owner,i);
        }
        for(const auto& p:current.sprites)remember(p.native_owner,p.model_index);
        for(const auto& p:current.dust)remember(p.native_owner,p.model_index);
        for(const auto& p:current.particles)remember(p.native_owner,p.model_index);
    }
    bool owners_indexed{};
    void index_owners() {
        if(owners_indexed)return;
        owners_indexed=true;
        owner_runs.clear();
        const unsigned width=current.screen.width,height=current.screen.visible_height;
        const auto size=std::size_t(width)*height;
        if(current.native_owners.size()!=size || current.native_pixels.size()!=size)return;
        for(unsigned y=0;y<height;++y) {
            const auto row=std::size_t(y)*width;
            for(unsigned x=0;x<width;) {
                const auto first=x++;
                const auto owner=current.native_owners[row+first];
                if(!owner || !current.native_pixels[row+first])continue;
                while(x<width && current.native_owners[row+x]==owner && current.native_pixels[row+x])++x;
                owner_runs[owner].push_back({y,first,x});
            }
        }
    }
    Impl(const assets::RomImage& rom,const assets::SymbolMap& symbols):source_rom(rom),decoder(rom,symbols) {
        const auto& tables=symbols.find("DEPTHTABLES");
        if(tables.size()==1) depth_tables=tables.front();
        const auto& reciprocals=symbols.find("RECIPTAB16S");
        if(reciprocals.size()==1)sprite_reciprocals=reciprocals.front();
        const auto& fire=symbols.find("FIERYFONT_C");
        if(fire.size()==1)fiery_font=std::uint16_t(fire.front());
        const auto collect=[&](auto& set,std::initializer_list<const char*> names) {
            for(auto name:names)for(auto address:symbols.find(name))
                if(address>=0x8000 && address<=0xffff)set.insert(address);
        };
        collect(carrier,{"BASE_H","BASE_H1","BASE1_T","BASE1_U","BASE1_LB","BASE1_RB",
            "BASE1_LF","BASE1_RF","BASE1_LH","BASE1_RH"});
        collect(asteroids,{"METEO","BIGMETEO","M_IWA_0","M_IWA_1","M_IWA_2","M_IWA_5","M_IWA_6"});
        collect(fire_columns,{"DA_HA_TA","DA_HA_YO"});
        collect(passage,{"CHIKA_K2"});
        collect(entrance_door,{"KABE_AK4"});
        collect(plane_commands,{"CLIPSHAPE","CLIPSHAPE2"});
        // PPATHDAT.ASM indexes EGDATA.ASM's big_shap_tab and plasma_tab to advance the
        // same projectile through different shape headers. Only follow
        // forward steps. A new shot can reuse an old object's address.
        const auto sequence=[&](std::initializer_list<const char*> names,bool transform=false) {
            std::uint32_t from=0;
            for(auto name:names) {
                std::uint32_t to=0;
                for(auto address:symbols.find(name))
                    if(address>=0x8000 && address<=0xffff)to=address;
                if(from && to) {
                    if(transform) {
                        transform_steps.insert((from<<16U)|to);
                        transform_steps.insert((to<<16U)|from);
                    } else weapon_steps.insert((from<<16U)|to);
                }
                from=to;
            }
        };
        sequence({"PLASMA1S","PLASMA1"});
        sequence({"PLASMA1S","PLASMA1SPS","PLASMA1M","PLASMA1B"});
        sequence({"BEAM_0S","BEAM_0"});
        sequence({"BEAM_0S","BEAM_0SPS","BEAM_0M","BEAM_0B"});
        sequence({"BEAM_1S","BEAM_1"});
        // The second row deliberately shares the first row's final header.
        sequence({"BEAM_1S","BEAM_1SPS","BEAM_1M","BEAM_0B"});
        sequence({"BEAM_2S","BEAM_2"});
        sequence({"BEAM_2S","BEAM_2SPS","BEAM_2M","BEAM_2B"});
        // TPLAYER.ASM traverses these headers in opposite directions for
        // traniminc and tranimdec. Carry body and shadow transforms across
        // each joint, never the vertices of a different mesh.
        sequence({"A_WING","A_WING_1","A_WING_0","A_ROBO"},true);
        sequence({"B_WING","B_WING_1","B_WING_0","B_ROBO"},true);
        sequence({"C_WING","C_WING_1","C_WING_0","C_ROBO"},true);
        // The room maps assemble corners from overlapping KADO and KABE
        // pieces. Their last visible strip can be a single native pixel.
        collect(structures,{"KAKOMI","KAO_MAN","T_HAKO_0","T_HAKO_1",
            "KABE_0","KABE_1","KABE_2","KABE_3","KABE_TO","KABE_TO1","KABE_TO2",
            "KABE_TO3","KABE_TO4","KABE_TO5","KABE_TO6","KABE_AK1_D",
            "B_KABE_0","B_KABE_3","KADO_0","KADO_1","KADO_2","KADO_3","KADO_4",
            "B_KADO_2","B_KADO_3","B_KADO_4"});
        collect(lettering,{"MARK_0","MARK_0R","MARK_N","MARK_NN","MARK_I","MARK_T","MARK_E","MARK_D","MARK_O"});
        const auto beams=light_beam_shapes(symbols),unlit_models=unlit_model_shapes(symbols);
        emissive.insert(beams.begin(),beams.end());unlit.insert(unlit_models.begin(),unlit_models.end());
        // SF2's d_sen_beam, armada_warp and title_dragon_beam paths
        // use these light shafts independently of the WARP_LASER family.
        for(const auto* name:{"WARP","WARPL","WARPS"})
            for(const auto address:symbols.find(name))if(address>=0x8000U && address<=0xffffU) {
                emissive.insert(address);
                unlit.insert(address);
            }
        frame.enable_layer_tags(true);frame.begin_write_coverage();
    }
    bool sprite_commands(RasterCommands& commands,const simulation::Starfox2SpritePacket& packet,
        const EffectProjection& point,double offset_x,double offset_y,unsigned scale,unsigned palette_base) const {
        const auto edge=unsigned(packet.texture_extent);
        if(!packet.projected_valid || packet.z<=0 || packet.source_extent<=0
            || packet.projected_extent<=0 || point.extent<=0 || point.extent>240
            || !edge || edge>64 || (packet.texture_mode&~4U))return false;
        const auto address=std::size_t(((packet.texture_address>>16U)&0x7fU)*0x8000U
            +(packet.texture_address&0x7fffU));
        if(address>=source_rom.size() || std::size_t(edge-1)*256U+edge>source_rom.size()-address)return false;
        const auto extent=std::clamp(int(std::lround(point.extent)),1,240);
        const auto phase_step=[edge](unsigned size) {
            return (size==edge?65535U:edge*65536U/size)&~1U;
        };
        const auto footprint=[&](unsigned size) {
            if(size<edge)return std::pair{size,size};
            const auto inc=phase_step(size);
            return std::pair{(edge*65536U+inc-1U)/inc,((edge-1U)*65536U)/inc+1U};
        };
        const auto [columns,rows]=footprint(unsigned(extent));
        double step{};
        if(unsigned(extent)<edge) {
            // The shrinking drawer advances a Q8 source-coordinate counter.
            if(sprite_reciprocals) {
                try {step=double((std::uint32_t(edge)*256U*source_rom.read16(sprite_reciprocals+extent*2U))>>15U)/256.;}
                catch(const std::exception&){return false;}
            } else step=double(edge)/extent;
        } else {
            // The enlarging drawer has a Q16 phase and asymmetric initial X/Y
            // phases. Retaining them matters for exact source-sized sprites.
            step=double(phase_step(unsigned(extent)))/65536.;
        }
        const bool enlarged=unsigned(extent)>=edge;
        // Material sampling uses the discrete source drawer above. Move the
        // footprint between adjacent source sizes at presentation resolution,
        // including the asymmetric last column of the enlarging drawer.
        const auto lo=unsigned(point.extent);
        const auto fraction=point.extent-lo;
        const auto origin=std::lerp(double((lo+1)/2),double((lo+2)/2),fraction);
        const auto left=int(std::lround((point.x-origin+offset_x)*scale));
        const auto top=int(std::lround((point.y-origin+offset_y)*scale));
        const auto [w0,h0]=footprint(lo);
        const auto [w1,h1]=footprint(lo+1);
        // Test the interpolated footprint against the entire output before
        // walking texture rows. A sliver in either widescreen margin counts.
        if(left>=int(commands.width()) || top>=int(commands.height())
            || left+int(std::max(w0,w1)*scale)<=0 || top+int(std::max(h0,h1)*scale)<=0)return true;
        const auto dx=scale*std::lerp(double(w0),double(w1),fraction)/columns;
        const auto dy=scale*std::lerp(double(h0),double(h1),fraction)/rows;
        for(unsigned y=0;y<rows;++y) {
            const int row_top=top+(fraction==0.?int(y*scale):int(std::lround(y*dy)));
            const int row_bottom=fraction==0.?row_top+int(scale):top+int(std::lround((y+1)*dy));
            if(row_top>=int(commands.height()))break;
            if(row_bottom<=0 || row_top==row_bottom)continue;
            const auto source_y=std::min(edge-1U,unsigned(enlarged?std::ceil(y*step):std::floor(y*step)));
            for(unsigned x=0;x<columns;) {
                const auto ink_at=[&](unsigned column) {
                    const auto source_x=std::min(edge-1U,unsigned(std::floor(column*step)));
                    const auto packed=source_rom.bytes()[address+source_y*256U+source_x];
                    return unsigned(packet.texture_mode&4U?packed>>4U:packed&15U);
                };
                const auto ink=ink_at(x);auto end=x+1;
                while(end<columns && ink_at(end)==ink)++end;
                if(ink && fraction==0.)effect_span(commands,left+int(x*scale),row_top,
                    left+int(end*scale),row_bottom,palette_base+ink);
                else if(ink)effect_span(commands,left+int(std::lround(x*dx)),row_top,
                    left+int(std::lround(end*dx)),row_bottom,palette_base+ink);
                x=end;
            }
        }
        return true;
    }
    assets::Shape decode(const simulation::Starfox2DrawPacket& packet) {
        // MDRAWLIS replaces the draw-list header with SH_SHADOW before
        // resolving the shadow's own point/face streams and detail level.
        auto header=packet.shape_address;
        if(packet.shadow) {
            const auto pointer=source_rom.read16(header+20U);
            if(pointer>=0x8000U)header=pointer;
        }
        auto shape=decoder.decode(header,{},packet.colour_pointer);
        const auto matches=[&](const assets::Shape& candidate) {
            return candidate.header.points_address==(std::uint32_t(packet.shape_bank)<<16U|packet.point_pointer)
                && candidate.header.faces_address==(std::uint32_t(packet.shape_bank)<<16U|packet.face_pointer);
        };
        if(matches(shape))return shape;
        const auto parent=shape.header;
        for(const auto pointer:{parent.lod1_pointer,parent.lod2_pointer,parent.lod3_pointer}) {
            if(pointer<0x8000 || pointer==header)continue;
            try{auto lod=decoder.decode_lod(parent,pointer,packet.colour_pointer);if(matches(lod))return lod;}
            catch(const std::exception&){}
        }
        throw std::runtime_error{"SF2 source geometry stream is not the captured shape/LOD"};
    }
    bool matches_native(const assets::Shape& shape,const simulation::Starfox2DrawPacket& packet) {
        // decode() already checked the actual point and face streams, including
        // LOD. The final 224-wide bitmap cannot validate an individual mesh:
        // later draws can cover its entire centre while its sides remain visible.
        // Leave near clipping to the face renderer even when the pivot crosses
        // the eye. Retain the coverage probe for unverified records below.
        if(owned_mesh(packet) || recovered_mesh(packet))return true;
        // The source rejects by bounding radius before rasterization. A
        // recovered model can straddle the edge even with no owner pixels.
        // Carrier and wordmark submeshes mutually occlude. Sampling the final bitmap
        // cannot establish visibility for each piece of an interpolated pose.
        // Their point/face streams have already matched the captured source LOD.
        // Walls and towers can cross the camera with their centre behind it.
        // The mesh has already matched the source point and face streams.
        if(structures.contains(packet.shape_address) && !packet.shadow)
            return packet.z>0 || packet.native_owner!=0;
        if(carrier.contains(packet.shape_address)) {
            if(packet.z>0)return true;
            // During the flyover a carrier piece can cross the camera before
            // its centre does. Its visible native ink proves the remaining
            // near-clipped faces; rejecting only by centre depth cuts those
            // faces (and the matching widescreen wings) away together.
            if(current.bitmap_layers_valid && packet.native_owner) {
                index_owners();
                return owner_runs.contains(packet.native_owner);
            }
            return false;
        }
        if(packet.native_culled || lettering.contains(packet.shape_address))return packet.z>0;
        if(!current.bitmap_layers_valid)return true;
        // Repeated draws of an object can have different raster owners.
        const auto key=&packet;
        if(const auto found=source_coverage_valid.find(key);found!=source_coverage_valid.end())return found->second;
        const auto width=current.screen.width,height=current.screen.visible_height;
        auto& probe=coverage_probe;
        if(probe.width()!=width || probe.height()!=height)probe=Framebuffer{width,height};
        // Only inspect colours at samples written in this pass.
        probe.begin_write_coverage();
        RenderSettings settings;settings.focal_length=starfox2_focal_length;
        settings.clip_textured_faces=true;
        settings.colour_index_base=((current.screen.palette1>>10U)&7U)*16U;
        SoftwareRenderer{settings}.draw_clipped(shape,starfox2_source_pose(packet),probe,nullptr,packet.clip_plane);
        const auto coverage=probe.write_coverage();
        const auto projected=unsigned(coverage.size()-std::count(coverage.begin(),coverage.end(),std::uint8_t{0}));
        unsigned native{},matched{},edge_rows{},direct{};
        index_owners();
        const auto runs=owner_runs.find(packet.native_owner);
        if(runs!=owner_runs.end())for(const auto& run:runs->second)for(unsigned x=run.first;x<run.end;++x) {
            const auto y=run.y;
            if(x==0 || x+1U==width) ++edge_rows;
            ++native;
            if(coverage[std::size_t(y)*width+x]){++direct;++matched;continue;}
            bool found{};
            for(int dy=-2;dy<=2 && !found;++dy)for(int dx=-2;dx<=2;++dx) {
                const int px=int(x)+dx,py=int(y)+dy;
                if(px>=0 && py>=0 && px<width && py<height
                    && coverage[std::size_t(py)*width+px]){found=true;break;}
            }
            matched+=found;
        }
        // A close laser centered behind the camera can project into a huge
        // wedge. Only extend such geometry when the native raster confirms
        // a substantial border, as happens with enclosing tunnel walls.
        const bool enclosing_wall=shape.header.size>=512 && edge_rows>height/3U;
        // A model entirely in the extra field of view has no native ink
        // to compare. Keep the projection check for occluded center draws.
        const bool center_outside=packet.z>0 && std::abs(double(packet.x))*starfox2_focal_length>
            double(packet.z)*width*.5;
        const bool outside=!projected && packet.z>0 && (!native || (edge_rows && center_outside));
        // Only the frontmost owner survives in the source bitmap. Partially
        // covered walls can project many times their remaining visible area.
        const bool edge_match=edge_rows>=3 && matched*3U>=native*2U && projected*2U>=native;
        const bool beam=edge_rows>=8 && emissive.contains(packet.shape_address) &&
            matched*2U>=native && projected*2U>=native && projected<=native*2U;
        const bool near_edge=beam || (edge_match && (enclosing_wall || projected<=native*3U ||
            (shape.header.size>=512 && projected<=native*8U+128U)));
        // A rock passing the eye can leave just one pixel on the boundary.
        // Require an exact footprint for these tiny slivers instead of
        // relaxing the edge threshold for arbitrary behind-camera meshes.
        const bool rock_edge=packet.z<=0 && !packet.shadow && edge_rows && native==projected
            && matched==native && asteroids.contains(packet.shape_address)
            && std::all_of(runs->second.begin(),runs->second.end(),[&](const auto& run) {
                const auto row=coverage.begin()+std::size_t(run.y)*width;
                return std::all_of(row+run.first,row+run.end,[](auto ink){return ink!=0;});
            });
        // A flattened pass can straddle the eye just like its parent. Keep
        // the centre-depth guard unless the same draw record still has ink
        // and at least half of it lies directly on the projected mesh.
        const bool crossing_shadow=packet.z<=0 && native && owned_shadow(packet)
            && direct*2U>=native && matched*100U>=native*99U;
        const bool in_front=packet.z>0 || crossing_shadow;
        bool valid=outside || rock_edge || (edge_match && in_front) || near_edge || (native && (in_front || enclosing_wall)
            && matched*5U>=native*3U && projected<=native*8U+128U);
        // The final bitmap cannot contain ink beneath a later draw. Only
        // discount proven occlusion when every surviving pixel matches.
        // Never use an earlier object, blank ground or an unowned pass as
        // evidence that a large projection is safe to restore.
        const bool covered_shadow=!native && packet.shadow && packet.native_owner &&
            packet.native_owner!=0xffff && projected;
        if(!valid && in_front && matched==native &&
            (covered_shadow || (native && projected>native*8U+128U))
            && current.native_owners.size()==coverage.size() && current.native_pixels.size()==coverage.size()) {
            index_order();
            const auto draw_index=std::size_t(key-current.draws.data());
            const unsigned limit=covered_shadow?0U:native*8U+128U;
            unsigned visible=projected;
            bool covered_ink=false;
            const bool stippled=packet.shadow && !(packet.source_flags&0x1000U);
            for(std::size_t i=0;i<coverage.size() && visible>limit;++i) {
                if(!coverage[i])continue;
                if(stippled && (probe.pixels()[i]&15U)==0) {--visible;continue;}
                const bool hud_write=current.native_owners[i]==0xffff && current.overlay_coverage.size()==coverage.size()
                    && current.overlay_coverage[i];
                const auto owner=earliest_owner.find(current.native_owners[i]);
                if((packet.shadow && hud_write) || (current.native_pixels[i] && owner!=earliest_owner.end()
                    && owner->second>draw_index)) {
                    --visible;
                    covered_ink=true;
                } else if(covered_shadow)break;
            }
            // A thin CMODE 2 footprint can land entirely on the transparent
            // half of the checkerboard. There is then no source ink to
            // occlude. Retain its pose for interpolation only for a verified
            // shadow record. A single uncovered solid sample still fails.
            valid=visible<=limit && (!covered_shadow || covered_ink ||
                (stippled && owned_shadow(packet)));
        }
        source_coverage_valid.emplace(key,valid);return valid;
    }
};
Starfox2Presentation::Starfox2Presentation(const assets::RomImage& rom,
    const assets::SymbolMap& symbols):impl_(std::make_unique<Impl>(rom,symbols)){}
Starfox2Presentation::~Starfox2Presentation()=default;
void Starfox2Presentation::reset() noexcept {
    impl_->effect_endpoints.clear();
    impl_->previous={};impl_->current={};impl_->captured=false;
    impl_->dust_history.clear();impl_->particle_history.clear();impl_->sprite_history.clear();
    impl_->interval={};impl_->source_time={};impl_->presented_models.clear();impl_->replace_bitmap=false;
    impl_->presented_windows.clear();impl_->pose_indices.clear();
    for(auto& buffer:impl_->morphed_shapes)buffer.clear();
    for(auto& buffer:impl_->effect_batches)buffer.clear();
}
void Starfox2Presentation::capture(const simulation::Starfox2SceneFrame& scene,
    std::uint64_t epoch,std::chrono::nanoseconds source_time) {
    auto& state=*impl_;
    if(!scene.valid){reset();return;}
    if(state.captured && scene.generation==state.current.generation && epoch==state.epoch)return;
    const auto& a=scene.screen;const auto& b=state.current.screen;
    const bool discontinuity=!state.captured || epoch!=state.epoch
        || a.width!=b.width || a.visible_height!=b.visible_height || a.x1!=b.x1 || a.y1!=b.y1
        || a.two_screens!=b.two_screens || a.glasses!=b.glasses
        || source_time<=state.source_time || source_time-state.source_time>std::chrono::milliseconds{250};
    state.interval=discontinuity?std::chrono::nanoseconds{}:source_time-state.source_time;
    state.effect_endpoints.clear();
    // Rotate both snapshots so the new capture can reuse the older
    // bitmap and packet allocations. Cuts still seed both endpoints.
    if(discontinuity)state.previous=scene;
    else std::swap(state.previous,state.current);
    state.current=scene;state.source_time=source_time;state.epoch=epoch;state.captured=true;
    state.capture_hud();
    match_effects(state.previous.dust,state.current.dust,state.dust_history);
    match_effects(state.previous.particles,state.current.particles,state.particle_history);
    match_effects(state.previous.sprites,state.current.sprites,state.sprite_history);
    state.source_coverage_valid.clear();
    state.checked_effect_width=0;
    state.owners_indexed=false;
    state.order_indexed=false;
}
double Starfox2Presentation::alpha(std::chrono::nanoseconds since_capture,bool original_speed) const noexcept {
    using namespace std::chrono_literals;
    // A normal source pose spans three refreshes. Smooth slice-boundary
    // jitter without slowing menus, long shots or the emulated audio clock.
    auto interval=impl_->interval;
    if(original_speed && interval>=35ms && interval<=65ms)interval=50ms;
    return interval.count()>0
        ?std::clamp(double(since_capture.count())/double(interval.count()),0.0,1.0):1.0;
}
void Starfox2Presentation::draw(std::uint32_t width,std::uint32_t scale,double alpha,
    bool native_viewport,const ModelBatch& submit,bool surface_metadata,bool separate_charge,
    const Starfox2HudLayout* hud) {
    auto& state=*impl_;
    width=std::clamp(width,256U,800U);scale=std::clamp(scale,1U,10U);
    if(state.frame.draw_scale()!=scale || state.frame.width()!=width) {
        state.frame=Framebuffer{width,224,scale};
        state.frame.enable_layer_tags(true);state.frame.begin_write_coverage();
    }
    state.frame.clear();
    state.frame.clear_dither_pairs();
    state.replace_bitmap=false;
    state.late_pixels.clear();
    // Transparent black until actual rasterized geometry claims coverage.
    std::fill_n(state.frame.write_coverage_data(),state.frame.pixels().size(),std::uint8_t{0});
    state.surfaces.resize(surface_metadata?state.frame.stored_width():0U,
        surface_metadata?state.frame.stored_height():0U);
    state.surfaces.clear();state.supported_count=state.rejected_count=state.unconfirmed_shadow_count=0;state.presented_models.clear();
    state.pose_indices.clear();
    auto& morphs=state.morphed_shapes[state.morph_buffer^=1U];morphs.clear();
    // Only recycle the inactive slot. Last frame's models still point into
    // the other slot while the backend prepares motion vectors.
    auto& effects=state.effect_batches[state.morph_buffer];
    std::size_t used_effects=0;
    const auto acquire_effect=[&]() {
        if(used_effects==effects.size())effects.push_back(std::make_unique<RasterCommands>());
        auto* batch=effects[used_effects++].get();
        batch->reset(state.frame.stored_width(),state.frame.stored_height());
        return batch;
    };
    std::size_t morph_bytes{},morph_vertices{};
    state.presented_windows=state.current.colour_windows;
    if(std::isfinite(alpha) && alpha<1.)for(auto& circle:state.presented_windows) {
        // Unknown owners, repeated keys and reset/reused radii have no proven
        // motion history. Their exact source colour-window snapshot survives.
        if(!circle.source_key || circle.radius<0
            || std::count_if(state.current.colour_windows.begin(),state.current.colour_windows.end(),
                [&](const auto& p){return p.source_key==circle.source_key;})!=1)continue;
        const simulation::Starfox2ColourWindowCircle* old{};
        for(const auto& candidate:state.previous.colour_windows)if(candidate.source_key==circle.source_key) {
            if(old){old=nullptr;break;}old=&candidate;
        }
        if(!old || old->source_cycles>=circle.source_cycles || old->radius<0
            || circle.radius<old->radius || circle.radius-old->radius>=64
            || std::abs(int(circle.center_x)-old->center_x)>=64
            || std::abs(int(circle.center_y)-old->center_y)>=64)continue;
        const auto blend=[&](auto a,auto b) {
            return static_cast<std::int16_t>(std::lround(std::lerp(double(a),double(b),std::clamp(alpha,0.,1.))));
        };
        circle.center_x=blend(old->center_x,circle.center_x);
        circle.center_y=blend(old->center_y,circle.center_y);
        circle.radius=blend(old->radius,circle.radius);
    }
    // SF2 can submit several passes from one source object. Match them
    // from the frontmost pass backwards, including occluded records, so
    // each pass gets its own motion history even when another is rejected.
    std::unordered_map<std::uint64_t,unsigned> occurrences;
    const auto pass_key=[&](const auto& packet) {
        const auto key=identity(packet);
        return key | (std::uint64_t(occurrences[key]++)<<33U);
    };
    std::unordered_map<std::uint64_t,const simulation::Starfox2DrawPacket*> previous;
    for(auto it=state.previous.draws.rbegin();it!=state.previous.draws.rend();++it)
        previous.emplace(pass_key(*it),&*it);
    occurrences.clear();
    std::vector<std::uint64_t> keys(state.current.draws.size());
    for(auto i=keys.size();i>0;--i)keys[i-1]=pass_key(state.current.draws[i-1]);
    RenderSettings settings;settings.render_scale=scale;settings.focal_length=starfox2_focal_length;
    settings.clip_textured_faces=true;
    settings.colour_index_base=((state.current.screen.palette1>>10U)&7U)*16U;
    SoftwareRenderer renderer{settings};
    const auto& screen=state.current.screen;
    const double offset_x=double(width-256U)/2.0+screen.x1*8;
    const double offset_y=screen.y1*8;
    if(screen.two_screens || screen.glasses)return;
    const auto source_pixels=std::size_t(screen.width)*screen.visible_height;
    state.replace_bitmap=native_viewport && state.current.bitmap_layers_valid && source_pixels
        && state.current.background_pixels.size()==source_pixels
        && state.current.native_pixels.size()==source_pixels && state.current.native_owners.size()==source_pixels
        && state.current.overlay_pixels.size()==source_pixels && state.current.overlay_coverage.size()==source_pixels;
    const auto palette_base=static_cast<std::uint8_t>(settings.colour_index_base);
    bool late=false;
    const auto native_pixel=[&](int x,int y,std::uint8_t ink,PixelLayer layer) {
        const int target_x=int(offset_x)+x,target_y=int(offset_y)+y;
        if(target_x<0 || target_y<0 || target_x>=int(width) || target_y>=int(state.frame.height()))return;
        const unsigned px=unsigned(target_x),py=unsigned(target_y);
        if(late && submit && px<width && py<state.frame.height()) {
            if(state.late_pixels.empty()) state.late_pixels.resize(state.frame.pixels().size());
            for(unsigned row=0;row<scale;++row)
                std::fill_n(state.late_pixels.data()+std::size_t(py*scale+row)*state.frame.stored_width()+px*scale,scale,1);
        }
        if(ink){const ScopedLayer scoped{state.frame,layer};state.frame.set(px,py,palette_base+ink);}
        else for(unsigned row=0;row<scale;++row)for(unsigned column=0;column<scale;++column) {
            const auto i=std::size_t(py*scale+row)*state.frame.stored_width()+px*scale+column;
            if(i<state.frame.pixels().size())state.frame.write_coverage_data()[i]=0;
        }
        if(surface_metadata)
            for(unsigned row=0;row<scale;++row)for(unsigned column=0;column<scale;++column)
                state.surfaces.invalidate(px*scale+column,py*scale+row);
    };
    if(state.replace_bitmap)for(unsigned y=0;y<screen.visible_height;++y)for(unsigned x=0;x<screen.width;++x) {
        const auto ink=state.current.background_pixels[std::size_t(y)*screen.width+x];
        if(ink)native_pixel(x,y,ink,PixelLayer::background);
    }
    // Extra stars must come from the same captured source field/camera as
    // centre stars. Repeating bitmap inks into shifted side bands invents
    // trajectories when source points wrap; never synthesize that extension.
    std::unordered_set<std::uint16_t> supported_owners;
    struct EffectItem {
        std::uint32_t model_index{},order{};std::uint64_t cycles{},key{};std::uint16_t owner{};
        const RasterCommands* endpoint{};RasterCommands* raster{};bool dot{},validated{},object_sprite{},sprite{};
    };
    std::vector<EffectItem> effect_items;
    std::unordered_map<std::uint16_t,bool> effect_owners;
    std::unordered_set<std::uint16_t> effect_unlit_owners;
    bool complete_effects=true;
    const auto add_effect=[&](const auto& packet,const auto* history,
        const auto& draw,const auto& compatible) {
        effect_unlit_owners.insert(packet.native_owner);
        const auto owner=effect_owners.try_emplace(packet.native_owner,true).first;
        const auto* old=previous_effect(history,packet);
        if(old && !compatible(*old,packet))old=nullptr;
        auto* raster=acquire_effect();
        EffectItem item;item.model_index=std::min<std::uint32_t>(packet.model_index,std::uint32_t(state.current.draws.size()));
        item.order=packet.source_order;item.cycles=packet.source_cycles;item.key=packet.source_key;item.owner=packet.native_owner;
        if constexpr(requires{packet.line;})item.dot=!packet.line;
        if constexpr(requires{packet.dust;}) {
            item.sprite=true;
            item.object_sprite=!packet.dust &&
                ((packet.source_key && packet.source_draw_record==packet.native_owner)
                    || state.asteroids.contains(packet.shape_address));
        }
        if(!draw(*raster,project_effect(packet,old,alpha),offset_x,offset_y,scale)) {
            complete_effects=false;owner->second=false;++state.rejected_count;return;
        }
        // The validation endpoint is always 1x. Only the live draw above
        // depends on interpolation phase or render scale.
        auto [entry,inserted]=state.effect_endpoints.try_emplace(&packet);
        auto& endpoint=entry->second;
        if(inserted || endpoint.width()!=width || endpoint.height()!=state.frame.height()) {
            endpoint.reset(width,state.frame.height());
            if(!draw(endpoint,project_effect(packet,decltype(old){},1.),offset_x,offset_y,1)) {
                state.effect_endpoints.erase(entry);
                complete_effects=false;owner->second=false;++state.rejected_count;return;
            }
        }
        item.endpoint=&endpoint;
        ++state.supported_count;
        item.raster=raster;effect_items.push_back(std::move(item));
    };
    const auto add_points=[&](const auto& history,const auto& packets,bool particle) {
        for(std::size_t i=0;i<packets.size();++i) {
            const auto& packet=packets[i];
            // Clipped points never plot; zero extents identify dust slots whose
            // actual representation is the separately captured MSSPRITE pass.
            if(packet.z<(particle?256:1) || !packet.pixel_width || !packet.pixel_height)continue;
            // MPART's line branch never reaches the plotter in this revision.
            // An intentionally invisible line must not reject other points
            // sharing its native owner. Keep valid lines for other revisions.
            if(particle && packet.line && !packet.projected_valid)continue;
            add_effect(packet,history[i],
            [&](RasterCommands& commands,const EffectProjection& point,double x,double y,unsigned draw_scale) {
                if(!packet.projected_valid || packet.z<(particle?256:1)
                    || !packet.pixel_width || !packet.pixel_height || packet.pixel_width>8 || packet.pixel_height>8
                    || (packet.line && packet.previous_z<256))return false;
                if(packet.ink)point_commands(commands,packet,point,x,y,draw_scale,palette_base);
                return true;
            },[](const auto& old,const auto& packet) {
                bool compatible=old.projected_valid && old.flags==packet.flags && old.line==packet.line;
                if constexpr(requires{packet.life;})compatible=compatible && packet.life<=old.life
                    && unsigned(old.life-packet.life)<=4;
                return compatible;
            });
        }
    };
    add_points(state.dust_history,state.current.dust,false);
    add_points(state.particle_history,state.current.particles,true);
    for(std::size_t i=0;i<state.current.sprites.size();++i) {
        const auto& packet=state.current.sprites[i];
        // MSSPRITE captures before projection. A slot behind the camera
        // plots no pixels and must not disable motion for its visible siblings.
        if(!packet.projected_valid && packet.z<=0)continue;
        // MFAST_PROJECTPNT doubles signed 16-bit coordinates until Z exceeds
        // 256. Near the eye this can wrap both size and position. Only skip
        // a wrapped slot if neither projection can touch the full canvas
        // even at maximum diameter, and the source confirms no surviving ink.
        if(state.replace_bitmap && packet.projected_valid && packet.projected_extent<0
            && packet.source_extent>0 && packet.z>0 && packet.z<=256
            && packet.native_owner && packet.native_owner!=0xffff) {
            int z=packet.z,extent=packet.source_extent;
            while(z<=256){z*=2;extent*=2;}
            const auto outside=[&](double x,double y) {
                constexpr double margin=128.; // half of 240 plus drawer rounding
                return x+offset_x < -margin || x+offset_x > width+margin
                    || y+offset_y < -margin || y+offset_y > state.frame.height()+margin;
            };
            if(extent>32767 && outside(packet.projected_x,packet.projected_y)
                && outside(packet.vanish_x+packet.x*starfox2_focal_length/packet.z,
                           packet.vanish_y+packet.y*starfox2_focal_length/packet.z)) {
                state.index_owners();
                if(!state.owner_runs.contains(packet.native_owner))continue;
            }
        }
        // MDSPRITE.MC exits at zero size before material lookup. The capture
        // resolves materials speculatively, so a valid texture can still
        // belong to an empty slot. Retain any contradictory source ink.
        if(packet.projected_valid && !packet.projected_extent) {
            if(!packet.texture_extent)continue;
            if(state.current.bitmap_layers_valid && packet.native_owner && packet.native_owner!=0xffff) {
                state.index_owners();
                if(!state.owner_runs.contains(packet.native_owner))continue;
            }
        }
        // Distant MDUST slots can enter the signed scale path at -1.
        // Only skip an empty slot when the final bitmap proves it owns
        // no ink. Otherwise preserve the original sprite as a fallback.
        if(state.replace_bitmap && packet.dust && packet.projected_valid && packet.projected_extent==-1
            && packet.native_owner>=0x8000 && packet.native_owner!=0xffff) {
            state.index_owners();
            if(!state.owner_runs.contains(packet.native_owner))continue;
        }
        add_effect(packet,state.sprite_history[i],
        [&](RasterCommands& commands,const EffectProjection& point,double x,double y,unsigned draw_scale) {
            return state.sprite_commands(commands,packet,point,x,y,draw_scale,palette_base);
        },[&state](const auto& old,const auto& packet) {
            return old.projected_valid && old.source_extent>0 && old.projected_extent>0
                && (old.shape_address==packet.shape_address ||
                    (!packet.dust && state.advances_weapon(old.shape_address,packet.shape_address)))
                && old.texture_extent==packet.texture_extent && old.dust==packet.dust
                && std::abs(int(old.source_extent)-packet.source_extent)<2048;
        });
    }
    std::stable_sort(effect_items.begin(),effect_items.end(),[](const auto& a,const auto& b) {
        if(a.model_index!=b.model_index)return a.model_index<b.model_index;
        return a.cycles!=b.cycles?a.cycles<b.cycles:a.order<b.order;
    });
    if(state.replace_bitmap && !effect_items.empty() && complete_effects && state.checked_effect_width==width) {
        for(auto owner:state.mismatched_effect_owners)effect_owners[owner]=false;
    } else if(state.replace_bitmap && !effect_items.empty()) {
        RasterCommands endpoint;endpoint.reset(width,state.frame.height());
        for(const auto& item:effect_items)
            endpoint.commands.insert(endpoint.commands.end(),item.endpoint->commands.begin(),item.endpoint->commands.end());
        Framebuffer probe{width,state.frame.height()};probe.enable_layer_tags(true);probe.begin_write_coverage();
        std::fill_n(probe.write_coverage_data(),probe.pixels().size(),std::uint8_t{0});
        replay_raster_commands(endpoint,probe,nullptr,false);
        for(unsigned y=0;y<screen.visible_height;++y)for(unsigned x=0;x<screen.width;++x) {
            const auto at=std::size_t(y)*screen.width+x;
            const auto found=effect_owners.find(state.current.native_owners[at]);
            if(found==effect_owners.end() || !found->second)continue;
            const auto projected=std::size_t(unsigned(offset_y)+y)*width+unsigned(offset_x)+x;
            if(!probe.write_coverage()[projected] || probe.pixels()[projected]!=palette_base+state.current.native_pixels[at])
                found->second=false;
        }
        if(complete_effects) {
            state.mismatched_effect_owners.clear();
            for(const auto& [owner,valid]:effect_owners)
                if(!valid)state.mismatched_effect_owners.push_back(owner);
            state.checked_effect_width=width;
        }
    }
    // One decoded draw-list sprite must move as a unit. Edge rounding
    // cannot split a plasma shot, explosion or asteroid into a stationary
    // centre and moving wings. Shared owners still need per-pixel proof.
    if(state.replace_bitmap)for(const auto& item:effect_items) {
        if(!item.object_sprite || !item.owner || item.owner>=0x8000 || effect_owners[item.owner]
            || item.endpoint->commands.empty())continue;
        const auto same=[&](const auto& draw){return draw.native_owner==item.owner;};
        if(std::count_if(state.current.sprites.begin(),state.current.sprites.end(),same)==1 &&
            std::none_of(state.current.draws.begin(),state.current.draws.end(),same) &&
            std::none_of(state.current.particles.begin(),state.current.particles.end(),same) &&
            std::none_of(state.current.dust.begin(),state.current.dust.end(),same))
            effect_owners[item.owner]=true;
    }
    // MPART points, MDUST and draw-list sprites can share an owner. Verify the
    // entire visible footprint before retiring any of its source pixels.
    // An unknown sibling or transparent hole keeps its native ink.
    std::vector<std::uint8_t> moving_pixels;
    // Check front to back. A later verified sprite can cover part of
    // another sprite's endpoint. Its ink is already accounted for, but
    // the rear sprite still needs visible evidence of its own.
    if(state.replace_bitmap)for(auto it=effect_items.rbegin();it!=effect_items.rend();++it) {
        auto& item=*it;
        if(!item.owner || effect_owners[item.owner] || item.endpoint->commands.empty()
            || (!item.sprite && !(item.dot && item.endpoint->commands.size()==1)))continue;
        const auto visit=[&](bool retire) {
            bool visible=false;
            for(const auto& span:item.endpoint->commands) {
                // The bitmap has no evidence outside its bounds. Clip only
                // the validation pass, never the interpolated draw commands.
                const int x0=std::max(0,span.left-int(offset_x)),y0=std::max(0,span.top-int(offset_y));
                const int x1=std::min(int(screen.width),span.right-int(offset_x));
                const int y1=std::min(int(screen.visible_height),span.bottom-int(offset_y));
                if(x1<=x0 || y1<=y0)continue;
                for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x) {
                    const auto i=y*screen.width+x;
                    if(!moving_pixels.empty() && moving_pixels[i])continue;
                    visible=true;
                    if(retire)moving_pixels[i]=1;
                    else if(state.current.native_owners[i]!=item.owner ||
                        palette_base+state.current.native_pixels[i]!=span.even)return false;
                }
            }
            return visible;
        };
        if(!visit(false))continue;
        item.validated=true;
        if(moving_pixels.empty())moving_pixels.resize(state.current.native_pixels.size());
        visit(true);
    }
    for(const auto& [owner,valid]:effect_owners)if(owner && valid)supported_owners.insert(owner);
    if(state.replace_bitmap)for(auto& item:effect_items)if(!item.validated && !effect_owners[item.owner]) {
        // An unsupported material/footprint keeps the complete native owner.
        // Its proven world position still extends naturally into the margins.
        const int left=int(offset_x*scale),right=left+int(screen.width*scale);
        auto commands=std::move(item.raster->commands);item.raster->commands.clear();
        // If native ink has to stay, its continuation must use the very
        // same pose. Otherwise a moving sprite can lose its outer half or
        // draw it disconnected from the source. Fully exterior effects
        // still have no native ink to match and retain interpolated motion.
        if(item.sprite && std::any_of(item.endpoint->commands.begin(),item.endpoint->commands.end(),
            [&](const auto& span){return span.right>int(offset_x) && span.left<int(offset_x)+int(screen.width)
                && span.bottom>int(offset_y) && span.top<int(offset_y)+int(screen.visible_height);})) {
            commands=item.endpoint->commands;
            for(auto& span:commands) {
                span.left*=int(scale);span.right*=int(scale);
                span.top*=int(scale);span.bottom*=int(scale);
            }
        }
        for(auto command:commands) {
            const auto end=command.right;command.right=std::min(command.right,left);item.raster->add(command);
            command.left=std::max(command.left,right);command.right=end;item.raster->add(command);
        }
    }
    state.pose_indices.assign(state.current.draws.size(),std::size_t(-1));
    // Native origin visibility does not prove the whole letter fits. Always
    // retain host geometry in the wings, including at alpha==1. Once every
    // letter settles, restore its exact overlapping source inks in the centre.
    const bool settled_wordmark=[&] {
        if(!state.replace_bitmap)return false;
        for(std::size_t i=0;i<state.current.draws.size();++i) {
            const auto& packet=state.current.draws[i];
            if(!state.lettering.contains(packet.shape_address))continue;
            if(packet.native_culled)return false;
            const auto old=previous.find(keys[i]);
            if(old==previous.end())return false;
            auto prior=*old->second;
            // FONT_FLYIN advances the frame byte along with the fire texture
            // even on static meshes. Only ignore it for a proven rigid stream.
            if(prior.animation_frame!=packet.animation_frame && prior.colour_frame!=packet.colour_frame) {
                const auto key=shape_key(packet);
                if(!state.shapes.contains(key) && !state.unsupported.contains(key)) {
                    try {state.shapes.emplace(key,state.decode(packet));}
                    catch(const std::exception&) {state.unsupported.insert(key);}
                }
                const auto shape=state.shapes.find(key);
                if(shape!=state.shapes.end() && shape->second.frames.size()<=1)
                    prior.animation_frame=packet.animation_frame;
            }
            if(!settled_letter_geometry(prior,packet))return false;
        }
        return true;
    }();
    std::unordered_set<std::uint16_t> native_letter_owners,unlit_owners;
    bool closing_door=false,room_loaded=false;
    for(const auto& draw:state.current.draws) {
        if(draw.shadow)continue;
        closing_door|=state.entrance_door.contains(draw.shape_address);
        // Added-FOV walls can be captured before the source enters the room.
        // Recovering one must not end the entrance continuation early.
        room_loaded|=!draw.native_culled && state.structures.contains(draw.shape_address);
    }
    for(std::size_t i=0;i<state.current.draws.size();++i) {
        const auto& packet=state.current.draws[i];
        // USHAPES defines only CLIP_PLANE commands here. Game Over also
        // submits the same header in the shadow pass. Neither has faces.
        if(state.plane_commands.contains(packet.shape_address))continue;
        const bool letter=state.lettering.contains(packet.shape_address);
        // These animated fire columns include opaque end caps. Keep those
        // materials, but omit the second, flattened fire mesh under the floor.
        if(packet.shadow && state.fire_columns.contains(packet.shape_address)) {
            if(packet.native_owner)supported_owners.insert(packet.native_owner);
            continue;
        }
        if(packet.native_owner && (letter || state.unlit.contains(packet.shape_address)))
            unlit_owners.insert(packet.native_owner);
        if(packet.native_culled && width==256)continue;
        const auto key=shape_key(packet);
        if(state.unsupported.contains(key)){++state.rejected_count;continue;}
        auto found=state.shapes.find(key);
        if(found==state.shapes.end()) {
            try{found=state.shapes.emplace(key,state.decode(packet)).first;}
            catch(const std::exception&){state.unsupported.insert(key);++state.rejected_count;continue;}
        }
        if(!state.matches_native(found->second,packet)){
            ++state.rejected_count;
            if(packet.shadow && packet.native_owner && packet.native_owner!=0xffff &&
                state.current.bitmap_layers_valid && !packet.native_culled) {
                state.index_owners();
                const auto runs=state.owner_runs.find(packet.native_owner);
                if(runs==state.owner_runs.end())++state.unconfirmed_shadow_count;
                else if(state.replace_bitmap && owned_shadow(packet) && !(packet.source_flags&0x1000U)
                    && std::count_if(state.current.draws.begin(),state.current.draws.end(),
                        [&](const auto& d){return d.native_owner==packet.native_owner;})==1) {
                    // A clipped or nearly edge-on shadow can leave only a few
                    // samples. Keep those proven samples at the shadow's draw
                    // position. Restoring them after all meshes puts black
                    // dots on top of foreground objects between source ticks.
                    auto* ink=acquire_effect();
                    for(const auto& run:runs->second) {
                        const auto row=std::size_t(run.y)*screen.width;
                        for(unsigned x=run.first;x<run.end;) {
                            const auto first=x++;
                            const auto colour=state.current.native_pixels[row+first];
                            while(x<run.end && state.current.native_pixels[row+x]==colour)++x;
                            const int y=(int(offset_y)+int(run.y))*int(scale);
                            effect_span(*ink,(int(offset_x)+int(first))*int(scale),y,
                                (int(offset_x)+int(x))*int(scale),y+int(scale),palette_base+colour);
                        }
                    }
                    supported_owners.insert(packet.native_owner);
                    state.pose_indices[i]=state.presented_models.size();
                    state.presented_models.push_back({nullptr,starfox2_source_pose(packet),true,keys[i],false,ink});
                }
            }
            continue;
        }
        ++state.supported_count;
        if(packet.native_owner)supported_owners.insert(packet.native_owner);
        // FONT_FLYIN pairs a clipped fire pass with a dark rotating copy.
        // The GSU has already cut the fire ink against the moving plane.
        // Restore only that pass while the other letters are still rotating.
        const bool wiping=state.fiery_font && packet.colour_pointer==state.fiery_font
            && packet.clip_plane!=SoftwareRenderer::ClipPlane{};
        if((settled_wordmark || wiping) && letter && packet.native_owner)
            native_letter_owners.insert(packet.native_owner);
        auto pose=starfox2_source_pose(packet);
        auto plane=packet.clip_plane;
        const auto old=previous.find(keys[i]);
        // The same packed record can move between completed and recovered
        // draws. Crossing the bitmap boundary never makes its slot a stable ID.
        if(old!=previous.end() && (!(owned_mesh(packet) || recovered_mesh(packet)) || known_model_identity(packet))
            && (old->second->shape_address==packet.shape_address ||
                (known_model_identity(packet) &&
                    (state.transform_steps.contains((old->second->shape_address<<16U)|packet.shape_address)
                        || (!packet.shadow && state.advances_weapon(old->second->shape_address,packet.shape_address)))))
            && (state.replace_bitmap || native_viewport)) {
            // A wall or carrier can surround the camera even when its pivot
            // moves behind the eye. Keep interpolating the same owned mesh
            // and let the renderer clip its individual faces at the near plane.
            const bool tracked=owned_mesh(packet) || owned_shadow(packet) || recovered_mesh(packet) ||
                (packet.native_owner && (state.structures.contains(packet.shape_address) ||
                    state.carrier.contains(packet.shape_address) || state.asteroids.contains(packet.shape_address)));
            const bool spans_camera=(packet.z<=0 || old->second->z<=0)
                && packet.shadow==old->second->shadow
                && (!packet.shadow || ((recovered_mesh(packet) || owned_shadow(packet))
                    && (recovered_mesh(*old->second) || owned_shadow(*old->second))))
                && known_model_identity(packet) && shape_key(*old->second)==key
                && tracked && (old->second->native_owner || recovered_mesh(*old->second));
            const auto prior=starfox2_source_pose(*old->second);
            // A translating cut must move with the mesh between logic ticks.
            // Never blend a plane switch, reversal, or a new object's cut.
            const auto& from=old->second->clip_plane;
            if(std::isfinite(alpha) && alpha>=0. && alpha<1. && plane[3]!=from[3]
                && (plane[0] || plane[1] || plane[2])
                && std::equal(plane.begin(),plane.begin()+3,from.begin())
                && known_model_identity(packet) && old->second->source_key==packet.source_key
                && shape_key(*old->second)==key && continuous(prior,pose,spans_camera))
                plane[3]=std::int16_t(std::lround(std::lerp(double(from[3]),double(plane[3]),alpha)));
            pose=interpolate_pose(prior,pose,alpha,spans_camera,packet.shadow);
        }
        const assets::Shape* presented_shape=&found->second;
        if(width>256 && closing_door && !room_loaded && !packet.shadow &&
           state.passage.contains(packet.shape_address)) {
            // The entrance script turns the camera before spawning the room.
            // Continue the straight first tunnel section back to the eye until
            // the room takes over. Keep the doorway, far joints and BSP intact.
            auto [extended,created]=state.entrance_passages.try_emplace(key,*presented_shape);
            if(created) {
                const auto extend=[](auto& vertices) {
                    for(auto& v:vertices)if(v.z==-105)v.z=-124;
                };
                extend(extended->second.vertices);
                for(auto& frame:extended->second.frames)extend(frame.vertices);
            }
            presented_shape=&extended->second;
        }
        // Exact same decoded stream proves identical face/BSP topology. A
        // changed LOD, unknown owner, cut, destruction or non-adjacent frame
        // selection stays on the authored current frame.
        if(std::isfinite(alpha) && alpha<1. && old!=previous.end()
            && known_model_identity(packet) && old->second->source_key==packet.source_key
            && shape_key(*old->second)==key && !packet.explosion_count && !old->second->explosion_count
            && packet.source_flags==old->second->source_flags && packet.draw_flags==old->second->draw_flags
            && continuous(starfox2_source_pose(*old->second),starfox2_source_pose(packet))) {
            const auto& shape=found->second;const auto count=shape.frames.size();
            if(count>1 && count<=128 && shape.declared_frame_count==count) {
                const auto a=(old->second->animation_frame&63U)%count,b=(packet.animation_frame&63U)%count;
                // Ping-pong streams step backward at the end of their cycle.
                // Do not treat a jump from zero to the last pose as a reverse loop.
                if(((a+1)%count==b || a==b+1) && compatible_point_frames(shape.frames[a],shape.frames[b])) {
                    const auto bytes=morph_storage(shape,shape.frames[b]);
                    if(morphs.size()<128 && bytes<=8U*1024*1024-morph_bytes
                        && shape.frames[b].vertices.size()<=65536-morph_vertices) {
                        morphs.push_back(morph_shape(shape,shape.frames[a],shape.frames[b],std::clamp(alpha,0.,1.)));
                        presented_shape=morphs.back().get();morph_bytes+=bytes;morph_vertices+=presented_shape->vertices.size();
                    }
                }
            }
        }
        if(state.depth_tables)
            apply_source_depth_tables(state.source_rom,state.depth_tables,packet.depth_table,
                packet.depth_colours,static_cast<std::uint8_t>(packet.depth_offset),pose);
        pose.vanish_x+=offset_x;pose.vanish_y+=offset_y;
        RasterCommands* shadow_ink=nullptr;
        if(packet.shadow && !(packet.source_flags&0x1000U)) {
            // MOBJ CMODE 2 draws $09 on alternate logical pixels. Zero is
            // transparent, not palette_base. Use the existing transparent
            // texel path for both GPU batches and software replay.
            if(state.shadow_target.width()!=width || state.shadow_target.draw_scale()!=scale)
                state.shadow_target=Framebuffer{width,224,scale};
            state.shadow_spans.reset(width*scale,224*scale);
            state.shadow_target.record_to(&state.shadow_spans);
            renderer.draw_clipped(*presented_shape,pose,state.shadow_target,nullptr,plane);
            state.shadow_target.record_to(nullptr);
            auto* ink=acquire_effect();
            ink->texels.resize(256);
            for(unsigned x=0;x<256;x+=2)ink->texels[x]=9;
            for(const auto& span:state.shadow_spans.commands) {
                // Sample outlines at render resolution, but anchor dither to
                // logical screen cells. Split off partial cells so a moving
                // edge never shifts the pattern across the rest of the row.
                const int unit=int(scale);
                const int left=std::max(0,span.left);
                for(int y=std::max(0,span.top);y<span.bottom;) {
                    RasterCommand row{};
                    row.top=y;row.bottom=std::min(span.bottom,(y/unit+1)*unit);
                    row.tag=unsigned(PixelLayer::world_geometry);
                    row.textured=3;row.colour_base=palette_base;row.u_mask=255;
                    row.du=256;row.dv=unit;
                    row.left=left;
                    if(left%unit) {
                        row.right=std::min(span.right,(left/unit+1)*unit);
                        if(!(((left/unit)^(y/unit))&1))ink->add(row);
                        row.left=row.right;
                    }
                    row.right=span.right;
                    row.u=(((row.left/unit)^(y/unit))&1)*256;
                    ink->add(row);
                    y=row.bottom;
                }
            }
            shadow_ink=ink;
        }
        state.presented_models.push_back({presented_shape,pose,packet.shadow,keys[i],
            letter || state.unlit.contains(packet.shape_address),shadow_ink,plane});
        state.pose_indices[i]=state.presented_models.size()-1;
    }
    if(!effect_items.empty()) {
        auto models=std::move(state.presented_models);state.presented_models.clear();
        state.presented_models.reserve(models.size()+effect_items.size());
        std::size_t model{},effect{};
        // Only an emitted model separates consecutive untextured effects.
        // A skipped source slot must not start another full-canvas GPU pass.
        RasterCommands* run=nullptr;
        for(std::size_t index=0;index<=state.current.draws.size();++index) {
            while(effect<effect_items.size() && effect_items[effect].model_index<=index) {
                const auto& item=effect_items[effect++];
                if(item.raster->commands.empty())continue;
                if(run && item.raster->texels.empty()) {
                    run->commands.insert(run->commands.end(),item.raster->commands.begin(),item.raster->commands.end());
                } else {
                    run=item.raster;
                    state.presented_models.push_back({nullptr,{},false,item.key,true,run});
                }
            }
            if(index<state.pose_indices.size() && state.pose_indices[index]==model) {
                state.pose_indices[index]=state.presented_models.size();
                state.presented_models.push_back(models[model++]);
                run=nullptr;
            }
        }
    }
    // The title menu keeps its PPU bitmap. Its remaining stars are already
    // rasterized spans, and only their margins survive the mask below.
    // Avoid a full GPU surface round trip just to merge those few pixels.
    const bool local_spans=!state.replace_bitmap && std::all_of(state.presented_models.begin(),
        state.presented_models.end(),[](const auto& model){return model.raster!=nullptr;});
    // Preserve cartridge painter order. On a rejected GPU batch replay the
    // entire list over the seeded bitmap before restoring the native HUD.
    if(!state.presented_models.empty() &&
        (local_spans || !submit || !submit(state.presented_models,settings,state.frame,state.surfaces)))
        for(std::size_t index=0;index<state.presented_models.size();) {
            const auto& model=state.presented_models[index++];
            if(model.raster) {
                replay_raster_commands(*model.raster,state.frame,surface_metadata?&state.surfaces:nullptr,false);
                continue;
            }
            if(!model.emissive) {
                renderer.draw_clipped(*model.shape,model.pose,state.frame,surface_metadata?&state.surfaces:nullptr,model.clip_plane);
                continue;
            }
            // Composite adjacent unlit meshes once. A raster or lit mesh
            // ends the run so it can still occlude earlier effects.
            const auto first=index-1;
            while(index<state.presented_models.size() && state.presented_models[index].emissive
                && !state.presented_models[index].raster)++index;
            draw_unlit_pass(state.frame,surface_metadata?&state.surfaces:nullptr,state.emissive_frame,
                [&](Framebuffer& ink) {
                    for(auto i=first;i<index;++i) {
                        const auto& item=state.presented_models[i];
                        renderer.draw_clipped(*item.shape,item.pose,ink,nullptr,item.clip_plane);
                    }
                });
        }
    // Crop world geometry before placing HUD artwork, whose configured
    // offsets can intentionally move it beyond the source bitmap rectangle.
    const auto first_row=std::min(state.frame.stored_height(),static_cast<unsigned>(offset_y)*scale);
    const auto last_row=std::min(state.frame.stored_height(),first_row+screen.visible_height*scale);
    std::fill_n(state.frame.write_coverage_data(),std::size_t(first_row)*state.frame.stored_width(),std::uint8_t{0});
    std::fill(state.frame.write_coverage_data()+std::size_t(last_row)*state.frame.stored_width(),
        state.frame.write_coverage_data()+state.frame.pixels().size(),std::uint8_t{0});
    late=true;
    // Move the source arrow and lettering independently (they clamp at
    // different limits). Rotate each paired cockpit stroke by moving both
    // endpoints. Never drag a newly acquired target across the screen.
    // Use the compositor's actual flight HUD destination, including its
    // optional picture inset and custom offsets. Never infer an inset from
    // canvas width: unframed flight and narrower canvases use other anchors.
    Starfox2HudLayout::Offset altitude_shift{};
    if(hud) {
        const auto destination=hud->destination(3,int(width));
        const auto source=Starfox2HudLayout::source[3];
        altitude_shift={destination.x-source.x-int((width-256U)/2U),destination.y-source.y};
    }
    const auto charge_left=separate_charge?starfox2_charge_left(state.current):std::nullopt;
    std::array<bool,16> moving{};
    if(state.replace_bitmap && state.interval.count()>0 && alpha>=0 && alpha<1)
        for(unsigned k=2;k<moving.size();++k) {
            const auto& a=state.old_hud[k];const auto& b=state.hud[k];
            // The eight MHUD strokes have fixed source identities even in a
            // large turn. A bitmap-distance limit made the triangle edges
            // fall back independently while the adjoining strokes moved.
            const bool cockpit=k>=4 && k<12;
            const bool target=k==2 || k==3;
            const bool same_target=!target || (state.previous.target_owner
                && state.previous.target_owner==state.current.target_owner);
            const bool nearby=cockpit || k==14 || (target && same_target) || (std::abs(a.left-b.left)<48 && std::abs(a.top-b.top)<48 &&
                std::abs(a.right-b.right)<48 && std::abs(a.bottom-b.bottom)<48);
            moving[k]=k!=12 && k!=15 && a.tag && b.tag && nearby && same_target &&
                (a.left!=b.left || a.right!=b.right || a.top!=b.top || a.bottom!=b.bottom || a.tag!=b.tag
                    || (cockpit && a.endpoints!=b.endpoints));
            if(k==3 && moving[k]) {
                // TARGET/LOCKED/TURN have different glyphs. Move a label only
                // when its source silhouette supplies a proven correspondence.
                bool same=a.right-a.left==b.right-b.left && a.bottom-a.top==b.bottom-b.top;
                for(int y=0;same && y<=b.bottom-b.top;++y)for(int x=0;x<=b.right-b.left;++x) {
                    const auto old_i=std::size_t(a.top+y)*screen.width+a.left+x;
                    const auto new_i=std::size_t(b.top+y)*screen.width+b.left+x;
                    if(((state.previous.overlay_coverage[old_i]&15U)==3)
                        !=((state.current.overlay_coverage[new_i]&15U)==3)){same=false;break;}
                }
                moving[k]=same;
            }
            if(k==14 && moving[k]) {
                const auto& old_outline=state.old_hud[15];const auto& outline=state.hud[15];
                moving[k]=old_outline.tag && outline.tag && old_outline.left==outline.left
                    && old_outline.right==outline.right && old_outline.top==outline.top
                    && old_outline.bottom==outline.bottom;
            }
        }
    if(state.replace_bitmap)for(unsigned y=0;y<screen.visible_height;++y)for(unsigned x=0;x<screen.width;++x) {
        if(charge_left && starfox2_charge_pixel(x+screen.x1*8,y+screen.y1*8,*charge_left))continue;
        const auto i=std::size_t(y)*screen.width+x;
        const auto owner=state.current.native_owners[i];
        if(owner && owner!=0xffff && (moving_pixels.empty() || !moving_pixels[i]) && (!supported_owners.contains(owner) || native_letter_owners.contains(owner)))
            native_pixel(x,y,state.current.native_pixels[i],(unlit_owners.contains(owner) || effect_unlit_owners.contains(owner))
                ?PixelLayer::world_geometry:PixelLayer::three_d);
        const unsigned part=state.current.overlay_coverage[i]&15U;
        if(part==14 && moving[14]) {
            // The fill overwrote the source box interior. Recover that row's
            // background from the untouched column immediately to its left,
            // so an HP increase exposes the meter rather than world pixels.
            const int background_x=state.hud[14].left-1;
            if(background_x>=0) {
                const auto background_i=std::size_t(y)*screen.width+background_x;
                if((state.current.overlay_coverage[background_i]&15U)==15)
                    native_pixel(x,y,state.current.overlay_pixels[background_i],PixelLayer::two_d);
            }
        }
        if(state.current.overlay_coverage[i] && !(part<moving.size() && moving[part]))
            native_pixel(int(x)+(part==12 || part==13?altitude_shift.x:0),
                int(y)+(part==12 || part==13?altitude_shift.y:0),state.current.overlay_pixels[i],PixelLayer::two_d);
    }
    // Restore source-owned geometry before stamping moving markers. Round
    // only at output resolution so a one-pixel turn has intermediate poses.
    const int unit=int(scale);
    const auto blend_hud=[&](int a,int b){return int(std::lround(std::lerp(double(a),double(b),alpha)*unit));};
    const auto hud_pixel=[&](int x,int y,unsigned ink,bool altitude=false,unsigned owner=0) {
        if(submit && state.late_pixels.empty())state.late_pixels.resize(state.frame.pixels().size());
        for(int row=0;row<unit;++row)for(int column=0;column<(owner==14?1:unit);++column) {
            const int sx=x+column,sy=y+row;
            if(sx<0 || sy<0 || sx/unit>=screen.width || sy/unit>=screen.visible_height)continue;
            if(!altitude) {
                const auto tag=state.current.overlay_coverage[(sy/unit)*screen.width+sx/unit]&15U;
                if(tag && (tag>=moving.size() || !moving[tag]) && !(owner==14 && tag==15))continue;
            }
            const int px=(int(offset_x)+(altitude?altitude_shift.x:0))*unit+sx;
            const int py=(int(offset_y)+(altitude?altitude_shift.y:0))*unit+sy;
            if(px<0 || py<0 || px>=int(state.frame.stored_width()) || py>=int(state.frame.stored_height()))continue;
            const auto i=std::size_t(py)*state.frame.stored_width()+px;
            if(submit)state.late_pixels[i]=1;
            if(ink)state.frame.set_stored(px,py,std::uint8_t(palette_base+ink),PixelLayer::two_d);
            else state.frame.write_coverage_data()[i]=0;
            if(surface_metadata)state.surfaces.invalidate(px,py);
        }
    };
    for(unsigned k:{2U,3U,13U})if(moving[k]) {
        const auto& a=state.old_hud[k];const auto& b=state.hud[k];
        const int left=blend_hud(a.left,b.left),top=blend_hud(a.top,b.top);
        for(int y=b.top;y<=b.bottom;++y)for(int x=b.left;x<=b.right;++x) {
            const auto i=std::size_t(y)*screen.width+x;
            if((state.current.overlay_coverage[i]&15U)!=k)continue;
            if(charge_left && starfox2_charge_pixel(x+screen.x1*8,y+screen.y1*8,*charge_left))continue;
            hud_pixel(left+(x-b.left)*unit,top+(y-b.top)*unit,state.current.overlay_pixels[i],k==13);
        }
    }
    for(unsigned k=4;k<12;++k)if(moving[k]) {
        const auto& a=state.old_hud[k];const auto& b=state.hud[k];
        const int x=blend_hud(a.x(false),b.x(false)),y=blend_hud(a.y(false),b.y(false));
        const int dx=blend_hud(a.x(true),b.x(true))-x,dy=blend_hud(a.y(true),b.y(true))-y;
        const int steps=std::max(1,(std::max(std::abs(dx),std::abs(dy))+unit-1)/unit);
        for(int j=0;j<=steps;++j)
            hud_pixel(x+int(std::lround(double(j*dx)/steps)),y+int(std::lround(double(j*dy)/steps)),b.ink);
    }
    if(moving[14]) {
        const auto& a=state.old_hud[14];const auto& b=state.hud[14];
        const int body=blend_hud(std::max(0,a.right-a.left-1),std::max(0,b.right-b.left-1));
        if(body>0) {
            const bool current_fill=b.right>=b.left;
            const auto& shape=current_fill?b:a;
            const auto& source=current_fill?state.current:state.previous;
            const int left=blend_hud(a.left,b.left),top=blend_hud(a.top,b.top);
            // MDRAWSOLIDBOX shades each horizontal row uniformly and draws
            // its two side pixels only on middle rows. A later cockpit
            // stroke can cover the first body pixel; use any surviving
            // sample in the row instead of dropping the entire HP stripe.
            for(int y=shape.top;y<=shape.bottom;++y) {
                int sample=shape.left;
                for(;sample<=shape.right;++sample)
                    if((source.overlay_coverage[std::size_t(y)*screen.width+sample]&15U)==14)break;
                if(sample>shape.right)continue;
                const auto ink=source.overlay_pixels[std::size_t(y)*screen.width+sample];
                const bool cap=y==shape.top || y==shape.bottom;
                for(int x=cap?unit:0;x<body+(cap?unit:2*unit);++x)
                    hud_pixel(left+x,top+(y-shape.top)*unit,ink,false,14);
            }
        }
    }
    if(!native_viewport && !state.replace_bitmap) {
        const auto left=std::min(state.frame.stored_width(),std::uint32_t(offset_x)*scale);
        const auto right=std::min(state.frame.stored_width(),left+screen.width*scale);
        for(unsigned y=0;y<state.frame.stored_height();++y)
            std::fill(state.frame.write_coverage_data()+std::size_t(y)*state.frame.stored_width()+left,
                state.frame.write_coverage_data()+std::size_t(y)*state.frame.stored_width()+right,std::uint8_t{0});
    }
}
const Framebuffer& Starfox2Presentation::frame() const noexcept{return impl_->frame;}
const SurfaceBuffer& Starfox2Presentation::surfaces() const noexcept{return impl_->surfaces;}
std::span<const std::uint8_t> Starfox2Presentation::late_pixels() const noexcept{return impl_->late_pixels;}
std::span<const Starfox2PresentedModel> Starfox2Presentation::models() const noexcept{return impl_->presented_models;}
const RenderPose* Starfox2Presentation::presented_pose(std::size_t index) const noexcept {
    if(index>=impl_->pose_indices.size())return nullptr;
    const auto i=impl_->pose_indices[index];
    return i<impl_->presented_models.size()?&impl_->presented_models[i].pose:nullptr;
}
std::size_t Starfox2Presentation::supported_models() const noexcept{return impl_->supported_count;}
std::size_t Starfox2Presentation::rejected_models() const noexcept{return impl_->rejected_count;}
std::size_t Starfox2Presentation::unconfirmed_shadows() const noexcept{return impl_->unconfirmed_shadow_count;}
bool Starfox2Presentation::has_scene() const noexcept {
    return impl_->captured && (!impl_->current.draws.empty() || !impl_->current.colour_windows.empty()
        || !impl_->current.sprites.empty() || !impl_->current.dust.empty() || !impl_->current.particles.empty());
}
bool Starfox2Presentation::replaces_native_bitmap() const noexcept{return impl_->replace_bitmap;}
bool Starfox2Presentation::is_emissive_shape(std::uint32_t shape) const noexcept {
    return impl_->emissive.contains(shape);
}
std::span<const simulation::Starfox2ColourWindowCircle> Starfox2Presentation::colour_windows() const noexcept {
    return impl_->presented_windows;
}
std::uint64_t Starfox2Presentation::generation() const noexcept{return impl_->current.generation;}
} // namespace starfox::render
