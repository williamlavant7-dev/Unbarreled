// DKCR-HD 1.1.0. All state here belongs to the calling audio operation.
// The scalar helper protects address translation only. It cannot grant ownership.
#include "direct6k.h"
#include "audio_scalar.h"
#include "game_addresses.h"
#include <math.h>
#include <stdlib.h>
#include <stdatomic.h>

typedef uint64_t U;
typedef uint32_t W;
#ifdef DKCR_REFERENCE6L
#include "reference6l.h"
#endif
static bool field(U p, U off, void *v, unsigned n) {
    U x;
    if (!p || off > UINT64_MAX-p || !kernel_audio_scalar6c(p+off,n,&x)) return false;
    memcpy(v,&x,n);
    return true;
}
#define GET(p,o,v) field((p),(o),&(v),sizeof(v))
#define CHECK(test) do { if (!(test)) return false; } while (0)
static bool ptr(U p, U off, U *out) {
    return GET(p,off,*out) && *out && !(*out&7);
}
static bool array(U list,U *items,U *length) {
    U bounds;
    return ptr(list,0x10,items) && GET(*items,0x10,bounds) && !bounds &&
           GET(*items,0x18,*length) && *length<=32768;
}
static bool item(U list,W index,U *v) {
    U a,n; W count;
    return array(list,&a,&n) && GET(list,0x18,count) && count<=n && index<count &&
           ptr(a,0x20+8ull*index,v);
}

// start_sample uses the internal Gob/variant array, not the clip name.
static bool definition(U owner,U meta,struct D4ZDefinition6j *d) {
    U effect,data,groups,a,n;
    uint8_t spatial;
    CHECK(ptr(owner,0x50,&effect) && GET(effect,0x24,d->effect) &&
          ptr(meta,0x10,&data) && GET(data,0x10,d->sample) && GET(data,0x20,d->hd) &&
          GET(data,0x24,d->far_distance) && GET(owner,0xd8,spatial) && spatial<=1);
    d->spatial=spatial;
    CHECK(ptr(effect,0x30,&groups) && array(groups,&a,&n) && n<=1024);
    W hits=0;
    for (U g=0;g<n;g++) {
        U gob,variants,t,m;
        CHECK(GET(a,0x20+8*g,gob));
        if (!gob) continue;
        CHECK(ptr(gob,0x18,&variants) && array(variants,&t,&m) && m<=1024);
        for (U i=0;i<m;i++) {
            U current;
            CHECK(GET(t,0x20+8*i,current));
            if (current!=meta) continue;
            CHECK(++hits==1);
            d->group=(W)g; d->variant=(W)i;
        }
    }
    d->unique=hits==1;
    return d->unique;
}
static bool matching_sample(U handle,U meta,W id,U *voice,U *sample) {
    U axal,asset,sv;
    W serial,actual,type,key;
    uint8_t occupied;
    CHECK(ptr(handle,0,voice) && GET(handle,8,serial) && !(serial>>31) &&
          GET(*voice,0xf0,actual) && actual==serial && GET(*voice,0xa6,occupied) && occupied==1 &&
          GET(*voice,0x74,type) && !type && ptr(*voice,0xb8,&sv) && ptr(sv,0x10,sample) &&
          ptr(meta,0x18,&axal) && ptr(axal,0x10,&asset) && asset==*sample &&
          GET(asset,0x1c,key) && key==id);
    return true;
}

// The generated call sites pass their own invocation's owner and internal meta.
// Only modify the argument lanes. Leave the call, stream and tail return intact.
static bool parameter6m(Cpu *c,unsigned site,U owner,U meta,U instance) {
    if (!owner || !meta || c->eh_resume) return false;
    struct D4ZDefinition6j d={0};
    if (!definition(owner,meta,&d)) return false;
    U handle=c->x[0],v,s,stored;
    const bool volume=site==D4Z_VOLUME6J;
    if (volume || site==D4Z_DISTANCE_META6J) {
        if (!instance || !ptr(instance,0x30,&stored) || stored!=meta ||
            (!volume && handle!=instance+0x20)) return false;
        handle=instance+0x20;
    }
    uint8_t spatial;
    if (!matching_sample(handle,meta,d.sample,&v,&s) ||
        (!volume && (!GET(v,0x39,spatial) || spatial!=1))) return false;
    float in[3]={0},out[3];
    unsigned count=volume?2:3;
    for (unsigned j=0;j<count;j++) memcpy(in+j,&c->v[j],4);
    if (!dkcr_direct4z_parameter6j(&d,d.unique,site,volume?(W)c->x[0]:0,in,out)) return false;
    for (unsigned j=0;j<count;j++) memcpy(&c->v[j],out+j,4);
    return true;
}
bool ref_parameter6m(Cpu *c,unsigned site,U owner,U meta,U instance) {
    // Caller must be the armed original initializer operation.
    return parameter6m(c,site,owner,meta,instance);
}


// Read within the original animation family's operation only. No object is
// retained here. The exact node / Play3D handoff must supply current and
// ordinary_play when the selected owner is bound, never at family entry.
#if !defined(DKCR_REFERENCE6L) || defined(DKCR_FULL6M)
bool dkcr6k_family(const Cpu *c,struct D4ZEvent6j *e,struct D4ZMaterial6j entries[256]) {
    *e=(struct D4ZEvent6j){0};
    U mgr=c->x[0],info=c->x[2],effect=c->x[3],anim,iso,id,flags,list,a,n;
    W key; int32_t idx,firstflag; uint8_t hidden,mapped;
    CHECK(c->x[4] && GET(mgr,0x10,hidden) && !hidden && ptr(mgr,0x38,&anim) &&
          ptr(mgr,0x30,&iso) && ptr(mgr,0x40,&list) && array(list,&a,&n) &&
          GET(effect,0x24,key) && ptr(info,0x18,&id) && ptr(info,0x10,&flags) &&
          GET(id,0x10,idx) && idx>=0 && GET(id,0x14,mapped) && mapped<=1 && GET(flags,0x10,firstflag));
    e->signature[0]=key; e->signature[1]=(W)c->x[1]; e->signature[2]=idx;
    e->signature[3]=mapped; e->signature[4]=firstflag;
    for (unsigned j=0;j<10;j++) {
        uint8_t b; CHECK(GET(flags,0x14+j,b)); e->signature[5+j]=b;
    }
    CHECK(!e->signature[8]);
    e->actor_visible=!hidden;
    if (!mapped) {
        U obj; CHECK((U)idx<n && ptr(a,0x20+8ull*idx,&obj) && obj==effect);
        e->selected_effect=obj==effect;
        return true;
    }
    U link,data,ranges,range,map; W start,count; uint8_t material;
    CHECK(ptr(anim,0xf8,&link) && ptr(link,0xa8,&data) && ptr(data,0x28,&ranges) &&
          item(ranges,idx,&range) && GET(range,0x10,start) && start<32768 &&
          GET(range,0x14,count) && count && count<=256 && ptr(data,0x20,&map) &&
          GET(anim,0xf0,material));
    bool found=false,selected=false,default_selected=false;
    for (W i=0;i<count;i++) {
        U entry,obj;
        struct D4ZMaterial6j m={0};
        CHECK(item(map,start+i,&entry) && GET(entry,0x10,m.material) && GET(entry,0x14,m.index) &&
              m.index<n && GET(a,0x20+8ull*m.index,obj));
        for (W j=0;j<i;j++) CHECK(entries[j].material!=m.material);
        m.present=obj!=0; m.selected=obj==effect;
        if (obj) CHECK(GET(obj,0x24,m.effect));
        if (m.material==material) { found=true; selected=m.selected; }
        if (m.material==1) default_selected=m.selected;
        entries[i]=m;
    }
    // Only the matching 6I contract may admit an absent 3/39 key.
    e->selected_effect=found?selected:((material==3 || material==39) && default_selected);
    e->material=material; e->materials=entries; e->count=count;
    e->material_verified=e->selected_effect;
    return e->selected_effect;
}

#endif
static bool at(U p,U off,U expected) {
    U x;
    return expected && ptr(p,off,&x) && x==expected;
}
static bool member_current(U ch,U dsp,W h,U system,struct D4ZVoice6j *snap) {
    W index,total,system_id,mode,stride,outs,pool,layout,count,inputs,mask;
    U arr,vt,sound;
    uint8_t flags;
    index=(h>>16)&4095;
    CHECK(GET(system,0x9614,system_id) && system_id==(h>>28) &&
          GET(system,0x248,total) && index<total && total<=4096 &&
          ptr(system,0x250,&arr) && arr+index*0x2a0ull==ch &&
          GET(system,0x97e0,mode) && mode==5 && GET(system,0x7d0,stride) && stride==8 &&
          GET(system,0x7d4,outs) && outs==6 && GET(system,0x97ac,pool) && pool==192 &&
          GET(ch,0x190,layout) && layout==5);
    // Initial direct member only. A container is not interchangeable with its child.
    CHECK(GET(ch,0x88,count) && count==1 && at(ch,0x90,dsp) && at(dsp,0x28,ch) &&
          at(dsp,0x10,system) && ptr(dsp,0,&vt) && vt==GA(DKCR6K_LEAF_VT) &&
          GET(dsp,0x48,flags) && (flags==0x51 || flags==0x52) && ptr(dsp,0x38,&sound) &&
          GET(sound,0x60,inputs) && inputs==1 && GET(sound,0x74,mask) && !mask);
    snap->eligible_mono_51=inputs==1 && !mask && outs==6;
    return snap->eligible_mono_51;
}
// Borrowed only for one already-owned operation. These checks cannot issue a lease.
static bool native_active(const struct D4ZPlaying *p,struct D4ZVoice6j *snap,U *sys,W *handle,
                          struct D4ZScope6l *scope) {
    U v=p->voice,ch=p->channel,dsp=p->member;
    U sample,sv,spu,managed,source,ref,wrapper,queued;
    W type,index;
    uint8_t spatial,paused,stopped,other,used,song,occupied;
    CHECK(p->publication && !p->publication->writing &&
          GET(v,0x74,type) && !type && GET(v,0xa6,occupied) && occupied==1 &&
          ptr(v,0xb8,&sv) && ptr(sv,0x10,&sample) &&
          GET(v,0x39,spatial) && spatial==1 && GET(v,0xa4,paused) && !paused &&
          GET(v,0xa5,stopped) && !stopped && GET(v,0xa8,other) && !other &&
          GET(sample,0x1c,snap->active_sample) && snap->active_sample!=0xea35e462u &&
          GET(sample,0x70,song) && song<=1 && at(sample,0x68,p->clip_asset) &&
          p->clip && p->clip_size && p->clip_size<=512);
    CHECK(ptr(sv,0x18,&spu) && GET(spu,0x38,used) && used==1 &&
          at(spu,0x28,sample) && GET(spu,0x30,queued) && !queued && ptr(spu,0x48,&managed) &&
          ptr(managed,0x10,&source) && ptr(source,0x358,&ref) && ptr(ref,0x10,&wrapper) &&
          at(wrapper,0xa8,wrapper) && at(ch,0x70,wrapper+0xa0) &&
          GET(wrapper,0xb8,*handle) && (*handle&65535) && (*handle&65535)!=65535 &&
          GET(ch,0x110,index) && index==*handle && ptr(ch,0x80,sys));
    CHECK(member_current(ch,dsp,*handle,*sys,snap));
    snap->current=occupied==1 && used==1 && !queued;
    snap->clip=p->clip; snap->clip_length=p->clip_size;
    *scope=(struct D4ZScope6l){.native_spatial=spatial==1,.sample_flagged_song=song==1};
    return snap->current;
}

// Discard partial definitions. Never borrow an event from an unrelated slot.
static bool managed_current(const struct D4ZPlaying *p,struct D4ZVoice6j *snap) {
    U m=p->instance,meta,voice,sample;
    W serial,selfid;
    struct D4ZDefinition6j def={0};
    CHECK(m && p->owner && at(p->owner,0x58,p->owner) &&
          at(p->owner,0x50,p->effect) && GET(p->owner,0x30,serial) && serial==p->serial &&
          GET(p->owner,0x60,selfid) && selfid==serial);
    U slots,table,n; W length;
    CHECK(ptr(p->owner,0xd0,&slots) && array(slots,&table,&n) && GET(slots,0x18,length) &&
          length && length<=n && length<=32);
    W hits=0;
    for (W i=0;i<length;i++) {
        U slot; CHECK(GET(table,0x20+i*8,slot)); hits+=(slot==m);
    }
    CHECK(hits==1 && ptr(m,0x30,&meta) && definition(p->owner,meta,&def) &&
          def.spatial && matching_sample(m+0x20,meta,def.sample,&voice,&sample) &&
          voice==p->voice && snap->active_sample==def.sample && at(sample,0x68,p->clip_asset));
    snap->definition=def;
    return hits==1;
}
#if !defined(DKCR_REFERENCE6L) || defined(DKCR_FULL6M)
static bool node_selected(const struct D4ZPlaying *p,const struct D4ZEvent6j *event) {
    W id,inst,serial,effect; uint8_t looping,two_d;
    U node=p->node;
    return event && GET(p->effect,0x24,effect) && effect==event->signature[0] &&
           GET(node,0x20,id) && id==p->node_id && GET(node,0x24,inst) &&
           inst==event->signature[1] && at(node,0x38,p->info) && at(node,0x48,p->effect) &&
           at(node,0x80,p->iso) && at(node,0x88,p->animation) &&
           GET(node,0x41,looping) && !looping && GET(node,0x40,two_d) && !two_d &&
           at(node,0x28,p->owner) && GET(node,0x30,serial) && serial==p->serial;
}
#ifdef DKCR_FULL6M
bool ref_event_current6m(const struct D4ZPlaying *p,const struct D4ZEvent6j *event) {
    // Read only from caller-proven live nodes, never a saved address alone.
    return p && node_selected(p,event);
}
#endif
#endif
static bool vec(U obj,U off,float t[3]) {
    for (unsigned i=0;i<3;i++) CHECK(GET(obj,off+4*i,t[i]) && isfinite(t[i]));
    return true;
}
static bool pose(const struct D4ZPlaying *p,struct D4ZVoice6j *s,bool managed) {
    U v=p->voice,m=p->instance,curve,points,n,klass,fields,manager,listener;
    uint8_t update;
    CHECK(GET(v,0xe4,s->native_pan) && GET(v,0xe8,s->native_span) &&
          GET(v,0x54,s->pan_level) && GET(v,0xe0,s->voice_gain) &&
          (!p->channel || GET(p->channel,0x194,s->channel_gain)));
    if (managed && GET(v,0x88,s->current_hd) && GET(v,0x8c,s->current_far) &&
        GET(m,0x64,s->cache) && GET(m,0x88,update) && ptr(v,0xf8,&curve) &&
        ptr(curve,0x10,&points) && GET(points,0x18,n) && n && GET(points,0x20,s->knot)) {
        s->update_pan_zero=update==0;
        s->source_context_current=s->current && s->active_sample==s->definition.sample;
        s->distance_applied=p->distance_applied;
    }
    s->pose_available=ptr(GA(DKCR6K_GLOBALS),0,&klass) && ptr(klass,0xb8,&fields) &&
        GET(fields,0xe9c,s->radius) && ptr(GA(DKCR6K_AUDIO),0,&klass) &&
        ptr(klass,0xb8,&fields) && ptr(fields,0,&manager) && ptr(manager,0x10,&listener) &&
        vec(listener,0x10,s->right) && vec(listener,0x1c,s->up) && vec(listener,0x28,s->forward) &&
        vec(listener,0x34,s->origin) && vec(v,0x3c,s->position);
    return true;
}
static bool verify(U ch,U matrix,const float row[6],double eps) {
    W mode;
    CHECK(GET(ch,0x118,mode) && mode==2 && at(ch,0x200,matrix));
    for (unsigned i=0;i<6;i++) {
        float actual;
        CHECK(GET(matrix,32*i,actual) && fabs((double)actual-row[i])<eps);
    }
    return true;
}
static bool owned_matrix(const struct D4ZPlaying *p,W h,double eps) {
    const struct D4ZPublication *pub=p->publication;
    return pub->matrix && h==pub->handle && verify(p->channel,pub->matrix,pub->row,eps);
}

// Use the original allocation and per-speaker forwarding. Scratch belongs to
// this guest stack frame, not host storage passed as a guest pointer.
static bool set_level(Cpu *c,U ch,unsigned speaker,float level) {
    if (c->sp<64 || (c->sp&15)) return false;
    Cpu saved=*c;
    U addr=c->sp-64;
    W word,old;
    CHECK(GET(addr,0,old));
    memcpy(&word,&level,4);
    ST32(addr,word);
    c->sp=addr;
    c->x[0]=ch; c->x[1]=speaker; c->x[2]=addr; c->x[3]=1; c->x[4]=1;
    c->pc=GA(DKCR_AUDIT_MATRIX_SET);
    rt_dispatch(c);
    bool ok=!c->eh_resume && c->sp==addr && c->x[30]==saved.x[30] && (W)c->x[0]==0;
    ST32(addr,old);
    *c=saved;
    return ok;
}

// The only guest call before selection is the original Unity name getter.
// Called once per successful new live assignment, outside telemetry locks.
bool ref_name6l(Cpu *c,U clip,char text[513]) {
    CHECK(clip && !c->eh_resume && c->sp && !(c->sp&15));
    Cpu saved=*c;
    c->x[0]=clip; c->x[1]=c->x[2]=0;
    c->pc=0x7005045360ull;
    rt_dispatch(c);
    U str=c->x[0];
    bool ok=!c->eh_resume && c->sp==saved.sp && c->x[30]==saved.x[30];
    *c=saved;
    W len;
    CHECK(ok && GET(str,0x10,len) && len && len<=512);
    for(W i=0;i<len;i++){
        uint8_t lo,hi;
        CHECK(GET(str,0x14+2*i,lo) && GET(str,0x15+2*i,hi) && !hi && lo && lo<128);
        text[i]=(char)lo;
    }
    text[len]=0;
    return true;
}
bool ref_pose6l(U voice,U sample,U asset,U wrapper,W serial,struct RefFrame6l *out) {
    struct D4ZPlaying p={.voice=voice};
    struct D4ZVoice6j v={0};
    W type,now,h;
    uint8_t occupied,spatial,paused,stopped,other,used,song;
    U sv,spu,managed,src,ref,next;
    CHECK(GET(voice,0x74,type) && !type && GET(voice,0xf0,now) && now==serial &&
          GET(voice,0xa6,occupied) && occupied==1 && GET(voice,0x39,spatial) && spatial==1 &&
          GET(voice,0xa4,paused) && GET(voice,0xa5,stopped) &&
          GET(voice,0xa8,other) && !other && ptr(voice,0xb8,&sv) && at(sv,0x10,sample) &&
          ptr(sv,0x18,&spu) && GET(spu,0x38,used) && used==1 && at(spu,0x28,sample) &&
          GET(spu,0x30,next) && !next && at(sample,0x68,asset) &&
          GET(sample,0x1c,v.active_sample) && v.active_sample!=0xea35e462u &&
          GET(sample,0x70,song) && song<=1 && ptr(spu,0x48,&managed) &&
          ptr(managed,0x10,&src) && ptr(src,0x358,&ref) && at(ref,0x10,wrapper) &&
          at(wrapper,0xa8,wrapper) && GET(wrapper,0xb8,h) && h==out->handle &&
          pose(&p,&v,false));
    #ifndef DKCR_FULL6M
    CHECK(!paused && !stopped);
    #endif
    v.current=occupied==1 && used==1 && !next && now==serial;
    out->voice=v;
#ifdef DKCR_FULL6M
    out->actor_flags_clear=!paused && !stopped;
#endif
    out->scope=(struct D4ZScope6l){.native_spatial=spatial==1,.sample_flagged_song=song==1};
    return v.current;
}
#ifdef DKCR_FULL6M
// Use the very same managed definition/pose validators as 6K. The host
// supplies p within a current original operation (not from a stale record).
// If unavailable the caller keeps the original unclassified snapshot.
bool ref_managed6m(const struct D4ZPlaying *p,U voice,U asset,struct RefFrame6l *in) {
    if (!p || !in || !in->voice.current || p->voice!=voice || p->clip_asset!=asset ||
        !in->scope.native_spatial) return false;
    struct D4ZVoice6j v=in->voice;
    v.source_context_current=false;
    if (!managed_current(p,&v) || !pose(p,&v,true) || !v.source_context_current) return false;
    in->voice=v;
    in->scope.definition_current=true;
    return true;
}
// Actual original leaf invocation, independent of dry routing and managed
// metadata. Reuse 5J's automatic-word policy; never change persistent state.
extern W dkcr6k_speaker_word(W,float,float,float,W,W,W,W,uint8_t,bool,bool,bool);
W ref_bass6m(U dsp,U ch,W original) {
    U sys,vt,owner,arr;
    W h,total,system_id,mode,speaker,outputs,layout;
    uint8_t flags,lfe;
    float coefficient,factor,gain;
    if (!ptr(dsp,0,&vt) || vt!=GA(DKCR6K_LEAF_VT) ||
        !GET(dsp,0x48,flags) || !(flags&16) || !at(dsp,0x28,ch) ||
        !ptr(dsp,0x10,&sys) || !ptr(ch,0x80,&owner) || owner!=sys ||
        !GET(ch,0x110,h) || !(h&65535u) || (h&65535u)==65535u ||
        !GET(sys,0x248,total) || total>4096 || ((h>>16)&4095u)>=total ||
        !ptr(sys,0x250,&arr) || arr+((h>>16)&4095u)*0x2a0ull!=ch ||
        !GET(sys,0x9614,system_id) || system_id!=(h>>28) ||
        !GET(sys,0x97e0,speaker) || !GET(sys,0x7d4,outputs) ||
        !GET(ch,0x190,layout) || !GET(ch,0x118,mode) || !GET(sys,0x988c,lfe) ||
        !GET(ch,0x1ac,coefficient) || !GET(ch,0x288,factor) || !GET(ch,0x194,gain)) return original;
    return dkcr6k_speaker_word(original,coefficient,factor,gain,speaker,layout,outputs,mode,lfe,true,true,true);
}
#endif
// Resolve ONLY from the current selected list element and its owning channel.
// Previous addresses are identity comparisons, never object inputs here.
bool ref_member6l(U ch,U member,U wrapper,W h,struct D4ZVoice6j *v) {
    W actual;
    U sys,data,callback;
    CHECK((h&65535) && (h&65535)!=65535 && GET(ch,0x110,actual) && actual==h &&
          ptr(ch,0x70,&data) && data>=0xa0 && data-0xa0==wrapper &&
          at(data-0xa0,0xa8,data-0xa0) && GET(data-0xa0,0xb8,actual) && actual==h &&
          GET(ch,0x298,callback) && callback==GA(DKCR6L_STOP_CB) && ptr(ch,0x80,&sys) &&
          member_current(ch,member,h,sys,v) && GET(ch,0x194,v->channel_gain));
    return true;
}
bool ref_owned6l(U ch,W h,struct D4ZPublication *pub) {
    struct D4ZPlaying p={.channel=ch,.publication=pub};
    return !pub->writing && owned_matrix(&p,h,1.e-6);
}
// 0 invalid, 1 policy keep, 2 published, 3 unchanged own, 4 setter/readback failure.
static int publish_row6m(Cpu *c,U ch,U member,U wrapper,struct RefFrame6l *in,
                         const struct D4ZEvent6j *event,enum D4ZRoute6j *chosen) {
    if (chosen) *chosen=D4Z_KEEP6J;
    U matrix; W mode;
    CHECK(ref_member6l(ch,member,wrapper,in->handle,&in->voice) &&
          GET(ch,0x118,mode) && GET(ch,0x200,matrix));
    struct D4ZPublication *pub=&in->pub;
    bool own=ref_owned6l(ch,in->handle,pub);
    if (!own && (mode || matrix || pub->matrix))return 0;
    in->scope.existing_own_matrix=own;
    struct D4ZVoice6j v=in->voice;
    v.clip=in->name;v.clip_length=strlen(in->name);
    float row[6];
    const enum D4ZRoute6j route=dkcr_direct4z_row6l(&v,event,&in->scope,row);
    if (route==D4Z_KEEP6J)return 1;
    if (chosen) *chosen=route;
    // 4Z compares against the six actual previous stores. The desired
    // value can drift by several sub-epsilon steps without a setter call.
    float prior[6]={0};
    if(own)for(unsigned i=0;i<6;i++){
        if(!GET(matrix,32*i,prior[i]) || !isfinite(prior[i]) ||
           fabs((double)prior[i]-pub->row[i])>=1.e-6)return 0;
    }
    unsigned writes=0;
    for(unsigned i=0;i<6;i++) {
        if(own && fabs((double)row[i]-prior[i])<1.e-6)continue;
        if(!set_level(c,ch,i,row[i]))return 4;
        writes++;
    }
    if(!ptr(ch,0x200,&matrix) || !GET(ch,0x118,mode) || mode!=2)return 4;
    for(unsigned i=0;i<6;i++){
        if(!GET(matrix,32*i,prior[i]) || !isfinite(prior[i]) ||
           fabs((double)prior[i]-row[i])>=1.e-6)return 4;
    }
    pub->matrix=matrix;pub->handle=in->handle;
    memcpy(pub->row,prior,sizeof prior);
    return writes?2:3;
}
int ref_publish6l(Cpu *c,U ch,U member,U wrapper,struct RefFrame6l *in) {
    return publish_row6m(c,ch,member,wrapper,in,NULL,NULL);
}
#ifdef DKCR_FULL6M
int ref_publish6m(Cpu *c,U ch,U member,U wrapper,struct RefFrame6l *in,
                 const struct D4ZEvent6j *event,enum D4ZRoute6j *chosen) {
    // Event is a synchronous, already verified value snapshot. Its storage
    // must live throughout this call, never a pointer into recycled data.
    return publish_row6m(c,ch,member,wrapper,in,in->actor_flags_clear?event:NULL,chosen);
}
#endif
