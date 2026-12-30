// Called from pinned operations only. The existing Start ring holds copied
// managed values and node receipts. Identity keys are compared, never chased.
static bool timeline6m(W key){
    static const W effects[]={
#include "timeline_effects.inc"
    };
    for(unsigned i=0;i<sizeof effects/sizeof *effects;i++)if(effects[i]==key)return true;
    return false;
}
static Start *start6m(W i){return &trace.init[(trace.starts-i-1)%INIT];}
static Start *event6m(U owner,W serial){
    for(W i=0;i<INIT && i<trace.starts;i++){
        Start *s=start6m(i);
        if(s->node && s->owner==owner && s->owner_serial==serial)return s;
    }
    return NULL;
}
static void retire6m(U key,bool node){
    for(W i=0;i<INIT && i<trace.starts;i++){
        Start *s=start6m(i);
        if(node && s->node==key)s->node=0;
        if(!node && s->owner==key){s->node=0;s->valid=0;s->owner=0;}
    }
}
unsigned dkcr6m_epoch(Cpu *c){
    AcquireSRWLockExclusive(&guard);
    W result=allowed6l(c)?++trace.seq:0;
    ReleaseSRWLockExclusive(&guard);
    return result;
}
bool dkcr6m_family(const Cpu *c,struct D4ZEvent6j *e,struct D4ZMaterial6j t[256]){
    return dkcr6k_family(c,e,t);
}
void dkcr6m_node(Cpu *c,const struct D4ZFamily *family,U anim,U iso,W epoch){
    AcquireSRWLockExclusive(&guard);
    if(!allowed6l(c) || !epoch || !family->event.selected_effect)goto done;
    U node=c->x[24],mgr=c->x[20],owner=P(node,0x28),effect=c->x[19];
    W serial=N(node,0x30),missing=trace.unread;
    trace.nodes++;
    if(!node || !owner || serial==UINT32_MAX || trace.play6m.epoch<=epoch ||
       trace.play6m.node!=node || trace.play6m.owner!=owner || trace.play6m.serial!=serial ||
       P(mgr,0x38)!=anim || P(mgr,0x30)!=iso || P(owner,0x50)!=effect ||
       P(owner,0x58)!=owner || N(owner,0x60)!=serial || B(owner,0xd8)!=1)goto done;
    struct D4ZPlaying p={.node=node,.node_id=(W)c->x[23],.effect=effect,.animation=anim,
                        .iso=iso,.info=c->x[21],.owner=owner,.serial=serial};
    if(!ref_event_current6m(&p,&family->event) || missing!=trace.unread)goto done;
    if(event6m(owner,serial)){retire6m(owner,false);trace.collisions++;goto done;}
    bool timeline=timeline6m((W)family->event.signature[0]),sync=false;
    for(W i=0;i<trace.starts && i<INIT;i++){
        Start *s=start6m(i);
        if(s->owner==owner && s->owner_serial==serial && s->effect==effect && s->voice &&
           s->init.seq>epoch && s->init.seq<trace.play6m.epoch){sync=true;break;}
    }
    if(!sync && !timeline)goto done;
    Start *e=&trace.init[trace.starts++%INIT];
    *e=(Start){.node=node,.owner=owner,.owner_serial=serial,.effect=effect,.timeline=timeline,
               .begin=epoch,.end=trace.play6m.epoch};
    e->family.event=family->event;
    e->family.event.materials=NULL;
    if(family->event.count)memcpy(e->family.entries,family->entries,family->event.count*sizeof *family->entries);
    e->family.event.current=trace.play6m.owner==owner && trace.play6m.serial==serial;
    e->family.event.ordinary_play=e->family.event.current && !family->event.signature[8];
    e->family.event.deferred_allowed=e->family.event.ordinary_play && trace.play6m.node==node;
    trace.node_ok++;
done:
    ReleaseSRWLockExclusive(&guard);
}
// +20/+28 is the voice pair. Owner+60 belongs to a different generation.
static void finish6m(Start *s,U owner,U instance,U meta){
    s->owner=owner;s->instance=instance;s->meta=meta;
    s->owner_serial=N(owner,0x60);s->effect=P(owner,0x50);
    s->clip=P(s->asset,0x68);
    if(trace.param.owner==owner && trace.param.meta==meta && trace.param.voice==s->voice &&
       trace.param.serial==s->serial){
        if(trace.param.bits&8 && N(s->voice,0x88)==trace.param.out[3][0] &&
           N(s->voice,0x8c)==trace.param.out[3][1])trace.param.confirmed|=8;
        s->parameters=trace.param.bits & trace.param.confirmed;
        for(W j=1;j<=4;j++)if(s->parameters&(1u<<j))trace.confirmed[j]++;
    }
}
static void refresh6m(U owner,U instance,W kind){
    U voice=P(instance,0x20),meta=P(instance,0x30);
    W missing=trace.unread;
    if(!voice || !owner || !meta)return;
    for(W i=0;i<INIT && i<trace.starts;i++){
        Start *s=start6m(i);
        if(s->voice!=voice)continue;
        if(s->instance!=instance || s->owner!=owner)return;
        s->valid=0;
        if(s->meta!=meta || s->serial!=N(instance,0x28) || s->owner_serial!=N(owner,0x60) ||
           P(owner,0x50)!=s->effect || P(P(meta,0x18),0x10)!=s->asset)return;
        struct D4ZPlaying p={.owner=owner,.instance=instance,.serial=s->owner_serial,
            .effect=s->effect,.voice=voice,.clip_asset=P(s->asset,0x68),.distance_applied=(s->parameters&12)!=0};
        struct RefFrame6l f={0};
        f.scope.native_spatial=B(voice,0x39)==1;
        f.voice.current=N(voice,0xf0)==s->serial && B(voice,0xa6)==1;
        f.voice.active_sample=N(s->asset,0x1c);
        if(p.clip_asset!=s->clip || !ref_managed6m(&p,voice,p.clip_asset,&f) || trace.unread!=missing){
            trace.invalid_managed++;return;
        }
        s->snapshot=f.voice;s->valid=f.scope.definition_current;
        trace.refresh[kind-4]++;
        return;
    }
}
void dkcr6m_op(Cpu *c,unsigned op,U a,U b,U d){
    AcquireSRWLockExclusive(&guard);
    if(!allowed6l(c))goto done;
    switch(op){
    case 1:
        trace.play6m.node=a;trace.play6m.owner=b;trace.play6m.serial=(W)d;
        trace.play6m.epoch=++trace.seq;break;
    case 2:case 3:retire6m(a,op==2);break;
    case 4:case 5:refresh6m(a,b,op);break;
    case 6:
        memset(&trace.param,0,sizeof trace.param);
        trace.param.owner=a;trace.param.meta=b;break;
    case 7:
        if(d>4 || !(trace.param.bits&(1u<<d)) || trace.param.owner!=a || trace.param.meta!=b)break;
        if(d==1){
            if(c->x[30]==0x7002d1e274ull){trace.param.confirmed|=2;trace.draw=(W)c->v[0];}
        }else if(d==2 || d==4){
            U v=trace.param.voice;
            W off=d==2?0x88:0x48;
            // Only within the setter return in the original sample initializer.
            if(v && N(v,0xf0)==trace.param.serial && N(v,off)==trace.param.out[d][0] &&
               N(v,off+4)==trace.param.out[d][1] && (d!=4 || N(v,off+8)==trace.param.out[d][2]))
                trace.param.confirmed|=1u<<d;
        }
        break;
    }
done:
    ReleaseSRWLockExclusive(&guard);
}
void dkcr6m_parameter(Cpu *c,unsigned site,U owner,U meta,U instance){
    AcquireSRWLockExclusive(&guard);
    if(allowed6l(c) && site>=1 && site<=4 && owner && owner==trace.param.owner && meta==trace.param.meta){
        W before[3];
        for(W i=0;i<3;i++)before[i]=(W)c->v[i];
        U voice=P(instance?instance+0x20:c->x[0],0);
        W serial=N(voice,0xf0);
        trace.param_seen[site]++;
        if(voice && ref_parameter6m(c,site,owner,meta,instance)){
            trace.param.voice=voice;trace.param.serial=serial;
            trace.param.bits|=1u<<site;
            for(W j=0;j<3;j++){
                trace.param.out[site][j]=(W)c->v[j];
                trace.first_in[site][j]=before[j];trace.first_out[site][j]=(W)c->v[j];
            }
            trace.param_hit[site]++;
        }
    }
    ReleaseSRWLockExclusive(&guard);
}
static bool overlay6m(Row *r,struct RefFrame6l *in,struct D4ZFamily *family){
    for(W i=0;i<INIT && i<trace.starts;i++){
        Start *s=start6m(i);
        if(s->voice!=r->voice)continue;
        if(!s->valid || s->init.seq!=r->init.seq || s->serial!=r->serial ||
           s->asset!=r->sample || s->clip!=r->asset_key || s->snapshot.active_sample!=in->voice.active_sample)return false;
        struct D4ZVoice6j *v=&in->voice;
        v->definition=s->snapshot.definition;v->distance_applied=s->snapshot.distance_applied;
        v->source_context_current=s->snapshot.source_context_current;
        v->cache=s->snapshot.cache;v->update_pan_zero=s->snapshot.update_pan_zero;
        in->scope.definition_current=s->valid;r->params=s->parameters;
        Start *e=event6m(s->owner,s->owner_serial);
        if(!e || e->effect!=s->effect || s->init.seq<=e->begin || (s->init.seq>e->end && !e->timeline))return false;
        *family=e->family;
        family->event.materials=family->event.count?family->entries:NULL;
        r->deferred=s->init.seq>e->end;
        r->material=family->event.material;
        return family->event.current;
    }
    return false;
}
