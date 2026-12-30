#include "direct4z.h"
#include "reference5j.h"
#include "routing5b.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>

namespace dkcr::direct6i {
namespace {
struct Rule {Key key; uint32_t sample; double hd,far,near; bool strict;};
struct Actor {Key key; uint32_t sample; double hd,far,center; std::string_view clip;};
struct Correction {Key key; bool random,distance,xyz; double random_old,random_new; Triple distance_old,distance_new,xyz_old,xyz_new;};
struct LayoutEntry {uint32_t material,index,effect; bool optional;};
struct Layout {size_t start,count;};
struct Contract {Signature signature; size_t slot_start,slot_count,layout_start,layout_count; bool landing,default_material;};
// See the profile headers for the HD metadata and comparative selection sources.
#include "surround_policy.inc"
#include "mono_clips.inc"
auto key_tuple(const Key& k) noexcept {return std::tie(k.effect,k.group,k.variant);}
bool same(const Key& a,const Key& b) noexcept {return key_tuple(a)==key_tuple(b);}
template<class T,size_t N> const T* lookup(const T(&a)[N],const Key& k) noexcept {
    const auto* p=std::lower_bound(std::begin(a),std::end(a),k,[](const T& v,const Key& q){return key_tuple(v.key)<key_tuple(q);});
    return p!=std::end(a)&&same(p->key,k)?p:nullptr;
}
const Rule* rule(const Definition& d) noexcept {
    if(!d.unique||!std::isfinite(d.hd)||!std::isfinite(d.far))return nullptr;
    auto* p=lookup(rules,d.key);
    return p&&p->sample==d.sample&&p->hd==d.hd&&p->far==d.far?p:nullptr;
}
const Material* find_material(const Event& e,uint32_t m) noexcept {
    const Material* result=nullptr;
    for(size_t i=0;i<e.count;++i)if(e.materials[i].material==m){if(result)return nullptr;result=e.materials+i;}
    return result;
}
bool match_layout(const Layout& l,const Event& e,uint32_t selected,uint32_t effect,bool index_only) noexcept {
    if(l.count!=e.count)return false;
    for(size_t i=0;i<l.count;++i){
        const auto& wanted=layout_entries[l.start+i];
        const auto* got=find_material(e,wanted.material);
        if(!got||got->index!=wanted.index)return false;
        if(index_only)continue;
        if(!got->present){if(!wanted.optional||wanted.material==selected||got->selected)return false;}
        else if(got->effect!=wanted.effect)return false;
        if(wanted.material==selected&&(!got->present||!got->selected||got->effect!=effect))return false;
    }
    return true;
}
bool allowed_slot(const Contract& c,Key k) noexcept {
    for(size_t i=0;i<c.slot_count;++i)if(same(contract_slots[c.slot_start+i],k))return true;
    return false;
}
bool event_contract(const Contract& c,const Definition& d,const Event& e,uint32_t& result) noexcept {
    if(c.signature!=e.signature||!allowed_slot(c,d.key))return false;
    if(e.signature[3]==0){if(c.landing||e.count||!e.selected_effect)return false;result=0;return true;}
    if(e.signature[3]!=1||!e.materials||!e.count||e.count>256)return false;
    uint32_t material=e.material;
    if(!find_material(e,material)){
        if(!c.default_material||!e.deferred_allowed||!e.material_verified||(material!=3&&material!=39)||!find_material(e,1))return false;
        material=1;
    }
    size_t index_matches=0,full_matches=0;
    for(size_t i=0;i<c.layout_count;++i){
        const auto& l=layouts[contract_layouts[c.layout_start+i]];
        index_matches+=match_layout(l,e,material,d.key.effect,true);
        full_matches+=match_layout(l,e,material,d.key.effect,false);
    }
    // Landing family had exactly one index fingerprint; grouped contracts
    // allowed equivalent optional layouts with the same slot set.
    if(!full_matches||(c.landing&&index_matches!=1))return false;
    result=material;return true;
}
bool finite(const Triple& t) noexcept {return std::all_of(t.begin(),t.end(),[](double x){return std::isfinite(x);});}
bool signed_unit(double v) noexcept {return std::isfinite(v)&&std::abs(v)<=1.;}
double weight(const audio5j::Projection& p,const audio5j::Vec3& up,double near) noexcept {
    double h=0.;for(size_t i=0;i<3;++i)h+=p.delta[i]*up[i];h*=.95;
    double d=0.;for(size_t i=0;i<3;++i){double x=p.delta[i]-h*up[i];d+=x*x;}
    double r=2.*near;return r>0.&&d<r*r?d/(r*r):1.;
}
bool paired_clip(std::string_view s) noexcept {
    if(s.size()<2)return false;
    const char a=s[s.size()-2],b=s.back();
    return (a=='-'||a=='_')&&(b=='L'||b=='R'||b=='l'||b=='r');
}
}
Counts counts() noexcept {return {std::size(rules),std::size(actors),std::size(contracts),std::size(layouts),std::size(corrections)};}
bool admit_event(const Definition& d,const Event& e,uint32_t& selected_material) noexcept {
    if(!rule(d)||!e.current||!e.actor_visible||!e.selected_effect||!e.ordinary_play||
       (e.recovered&&(!e.deferred_allowed||!e.recovery_verified))||e.signature[0]!=d.key.effect)return false;
    auto* a=lookup(actors,d.key);
    if(!a||a->sample!=d.sample||a->hd!=d.hd||a->far!=d.far)return false;
    // All values are checked during a single caller-owned operation. No
    // previous event is retained. The immutable data are not an object map.
    const auto* first=std::lower_bound(std::begin(contracts),std::end(contracts),e.signature,[](const Contract& c,const Signature& s){return c.signature<s;});
    for(auto* c=first;c!=std::end(contracts)&&c->signature==e.signature;++c){uint32_t m{};if(event_contract(*c,d,e,m)){selected_material=m;return true;}}
    return false;
}
bool select_parameter(const Definition& d,bool current,ParamSite site,const Triple& old,Triple& out) noexcept {
    if(!current||!rule(d)||!finite(old))return false;
    auto* c=lookup(corrections,d.key);if(!c)return false;
    Triple candidate=old;
    if(site==ParamSite::volume_draw&&c->random&&old[0]==-c->random_old&&old[1]==c->random_old){candidate[0]=-c->random_new;candidate[1]=c->random_new;}
    else if(d.spatial&&(site==ParamSite::distance_owner||site==ParamSite::distance_meta)&&c->distance&&old==c->distance_old)candidate=c->distance_new;
    else if(d.spatial&&site==ParamSite::xyz_owner&&c->xyz&&old==c->xyz_old)candidate=c->xyz_new;
    else return false;
    if(!finite(candidate))return false;
    out=candidate;return true;
}
namespace {
Route select_row_impl(const CurrentVoice& v,const Event* e,bool definition_current,
                      bool first_flagged_sample,audio5i::Row& out,unsigned *near_result=nullptr) noexcept {
    if(!v.current||!v.eligible_mono_51||!signed_unit(v.pose.native_pan)||!signed_unit(v.pose.native_span)||
       !std::isfinite(v.voice_gain)||!std::isfinite(v.channel_gain))return Route::keep;
    if(definition_current&&(!v.definition.spatial||v.active_sample!=v.definition.sample))return Route::keep;
    audio5j::Projection full{},partial{};
    const bool full_ok=v.pose_available&&audio5j::project(v.pose,false,full);
    const bool partial_ok=full_ok||(v.pose_available&&audio5j::project(v.pose,true,partial));
    if(full_ok)partial=full;
    double pan=full_ok?full.x:v.pose.native_pan,span=v.pose.native_span;
    const auto* r=definition_current?rule(v.definition):nullptr;
    const auto* c=r?lookup(corrections,v.definition.key):nullptr;
    bool near_ok=false;
    if(r&&v.source_context_current&&v.update_pan_zero&&partial_ok&&std::isfinite(v.cache)&&v.cache>=0.){
        const double expected=v.distance_applied&&c&&c->distance?c->distance_new[0]:r->hd;
        const double far=v.distance_applied&&c&&c->distance?c->distance_new[1]:r->far;
        if((!v.distance_applied||(c&&c->distance))&&v.knot==expected&&(v.cache==0.||v.cache==r->hd||v.cache==expected)&&
           (r->strict||v.current_far==far)&&(!v.distance_applied||v.current_far==far)&&
           (v.pose.pan_level==1.||std::abs(v.pose.pan_level-weight(partial,v.pose.up,v.cache))<=.0001)&&
           (r->strict||!paired_clip(v.clip))){
            near_ok=true;
            if(near_result)*near_result=r->strict?2u:1u;
            if(r->strict){const double w=weight(partial,v.pose.up,r->near);pan=w*partial.x;span=w*partial.z;}
        }
    }
    // The historical flagged-SAMPLE first-write exception needed the
    // selected geometry, not an arbitrary valid native mono input. A
    // partial projection becomes the selected geometry only for strict
    // Near admission. True SONG/nonspatial/music exclusions are host facts.
    if(first_flagged_sample&&!(full_ok||(near_ok&&r&&r->strict)))return Route::keep;
    uint32_t material{};
    if(definition_current&&e&&near_ok&&full_ok&&!v.distance_applied&&!(c&&(c->distance||c->xyz))&&admit_event(v.definition,*e,material)){
        const auto* a=lookup(actors,v.definition.key);
        if(a&&a->clip==v.clip&&v.current_hd==a->hd&&v.current_far==a->far){
            audio5i::Row candidate{};
            if(route5b_hybrid(a->center,full.x,full.z,v.pose.native_span,v.pose.pan_level,candidate.data())==0){out=candidate;return Route::actor;}
        }
    }
    audio5i::Row fallback{};
    if(!audio5j::reference_center(pan,span,fallback))return Route::keep;
    out=fallback;return Route::reference;
}
} // namespace
Route select_row(const CurrentVoice& v,const Event* e,audio5i::Row& out) noexcept {
    // Historical 6I entry point retained for source/ABI regression.
    return select_row_impl(v,e,true,false,out);
}
Route select_row_scoped6l(const CurrentVoice& v,const Event* e,const Scope6l& scope,audio5i::Row& out) noexcept {
    if(!scope.native_spatial||!v.current||!v.eligible_mono_51||v.clip.empty()||v.clip.size()>512||
       !std::binary_search(std::begin(mono_names6l),std::end(mono_names6l),v.clip)||
       (!scope.existing_own_matrix&&!(v.voice_gain>0.)))return Route::keep;
    // A native assignment can be genuine while managed classification is
    // absent. Only the independent ordinary reference path is available in
    // that case; do not recover an Actor or Near from a clip name.
    return select_row_impl(v,scope.definition_current?e:nullptr,scope.definition_current,
                           scope.sample_flagged_song&&!scope.existing_own_matrix,out,scope.near_result);
}
} // namespace dkcr::direct6i
