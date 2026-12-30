#include "direct4z_host.h"
#include "direct4z.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
namespace {
using namespace dkcr::direct6i;
Definition convert(const D4ZDefinition6j& d) noexcept {
    return {{d.effect,d.group,d.variant},d.sample,d.hd,d.far_distance,d.unique,d.spatial};
}
std::array<double,3> triple(const float* v) noexcept {return {v[0],v[1],v[2]};}
D4ZRoute6j row(const D4ZVoice6j *v,const D4ZEvent6j *e,const D4ZScope6l *scope,float out[6]) {
    if(!v||!out||!v->current||!v->eligible_mono_51||v->clip_length>512||(!v->clip&&v->clip_length))return D4Z_KEEP6J;
    if(scope&&!scope->definition_current)e=nullptr;
    CurrentVoice a{};
    a.definition=convert(v->definition);a.active_sample=v->active_sample;
    if(v->clip_length)a.clip={v->clip,v->clip_length};
    a.pose={triple(v->origin),triple(v->position),triple(v->right),triple(v->up),triple(v->forward),v->radius,v->pan_level,v->native_pan,v->native_span};
    a.cache=v->cache;a.knot=v->knot;a.current_hd=v->current_hd;a.current_far=v->current_far;
    a.voice_gain=v->voice_gain;a.channel_gain=v->channel_gain;a.current=v->current;
    a.eligible_mono_51=v->eligible_mono_51;a.pose_available=v->pose_available;a.update_pan_zero=v->update_pan_zero;
    a.distance_applied=v->distance_applied;a.source_context_current=v->source_context_current;
    std::array<Material,256> entries{};Event event{};
    if(e){
        if(e->count>entries.size()||(e->count&&!e->materials))return D4Z_KEEP6J;
        for(size_t i=0;i<e->count;i++){const auto& m=e->materials[i];entries[i]={m.material,m.index,m.effect,m.present,m.selected};}
        std::copy_n(e->signature,event.signature.size(),event.signature.begin());
        event.materials=entries.data();event.count=e->count;event.material=e->material;
        event.current=e->current;event.actor_visible=e->actor_visible;event.selected_effect=e->selected_effect;
        event.ordinary_play=e->ordinary_play;event.deferred_allowed=e->deferred_allowed;event.recovered=e->recovered;
        event.recovery_verified=e->recovery_verified;event.material_verified=e->material_verified;
    }
    dkcr::audio5i::Row values{};
    const auto route=scope?select_row_scoped6l(a,e?&event:nullptr,
        Scope6l{scope->native_spatial,scope->definition_current,scope->existing_own_matrix,scope->sample_flagged_song,scope->near_result},values)
        :select_row(a,e?&event:nullptr,values);
    if(route==Route::keep)return D4Z_KEEP6J;
    float result[6];
    for(size_t i=0;i<6;i++){
        if(!std::isfinite(values[i])||values[i]<0.||values[i]>1.02)return D4Z_KEEP6J;
        result[i]=static_cast<float>(values[i]);
    }
    std::memcpy(out,result,sizeof result);
    return route==Route::actor?D4Z_ACTOR6J:D4Z_REFERENCE6J;
}
} // namespace
extern "C" D4ZRoute6j dkcr_direct4z_row6j(const struct D4ZVoice6j *v,const struct D4ZEvent6j *e,float out[6]) {
    return row(v,e,nullptr,out);
}
extern "C" D4ZRoute6j dkcr_direct4z_row6l(const struct D4ZVoice6j *v,const struct D4ZEvent6j *e,const struct D4ZScope6l *scope,float out[6]) {
    if(!scope)return D4Z_KEEP6J;
    return row(v,e,scope,out);
}
extern "C" bool dkcr_direct4z_parameter6j(const D4ZDefinition6j *d,bool current,D4ZSite6j site,uint32_t stream,const float original[3],float out[3]) {
    if(!d||!original||!out||!current)return false;
    ParamSite target=ParamSite::unrelated;
    switch(site){
    case D4Z_VOLUME6J: if(stream!=4)return false;target=ParamSite::volume_draw;break;
    case D4Z_DISTANCE_OWNER6J: target=ParamSite::distance_owner;break;
    case D4Z_DISTANCE_META6J: target=ParamSite::distance_meta;break;
    case D4Z_XYZ_OWNER6J: target=ParamSite::xyz_owner;break;
    default:return false;
    }
    Triple candidate{};
    if(!select_parameter(convert(*d),true,target,triple(original),candidate))return false;
    float result[3];
    for(size_t i=0;i<3;i++){
        if(!std::isfinite(candidate[i])||std::abs(candidate[i])>std::numeric_limits<float>::max())return false;
        result[i]=static_cast<float>(candidate[i]);
    }
    // All non-argument state stays in the original caller. The third value
    // is preserved for the two-argument RNG case, including signed zero.
    if(site==D4Z_VOLUME6J)result[2]=original[2];
    std::memcpy(out,result,sizeof result);
    return true;
}
