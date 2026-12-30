// Single supported operation: main Update, successful direct sample start
// within Apply, then a direct leaf selected by the original owner. Neither
// a handle lookup nor historical addresses provide a guest object to dereference.
void dkcr6l_main(Cpu *c,bool six) {
    AcquireSRWLockExclusive(&guard);
    if(!main_cpu){main_cpu=(U)c;main_os=GetCurrentThreadId();}
    if((U)c!=main_cpu || main_os!=GetCurrentThreadId() || trace.nlanes>1)trace.disarmed=1;
    enabled=running && trace.arm && six && !trace.disarmed;
    ReleaseSRWLockExclusive(&guard);
}
static bool allowed6l(const Cpu *c) {
    return enabled && !c->eh_resume && (U)c==main_cpu && GetCurrentThreadId()==main_os &&
           trace.nlanes==1 && trace.lanes[0].cpu==(U)c && !trace.bad_thread;
}
static bool bound6l(Row *r) {
    return r && r->active && r->attached && r->final_cb && r->registration.seq &&
        r->caller==0x146ef04 && r->format==1 && r->count==1 &&
        r->apply_enter.seq && r->apply_enter.seq<r->play.seq && r->play.seq<r->bind.seq &&
        r->bind.seq<r->registration.seq && r->registration.seq<r->attach.seq &&
        r->attach.seq<r->apply.seq && !r->cb2 && !r->changed && !r->stop.seq &&
        !r->release.seq && !r->clear.seq && !r->detach.seq && !r->retire.seq &&
        !r->inner.seq && !r->reentry.seq && !r->fail;
}
#ifdef DKCR_FULL6M
#include "full6m.inc"
#endif
static void capture6l(Cpu *c,U voice) {
    AcquireSRWLockExclusive(&guard);
    if(!allowed6l(c) || !voice || B(voice,0x39)!=1 || N(voice,0x74)!=0)goto done;
    W missing=trace.unread;
    U sv=P(voice,0xb8),spu=P(sv,0x18),sample=P(spu,0x28),asset=P(sample,0x68);
    U src=P(P(spu,0x48),0x10),parent=P(src,0x358),wrapper=P(parent,0x10);
    Row *r=find(wrapper,1);
    if(!bound6l(r) || trace.unread!=missing || !asset || r->voice!=voice ||
       r->sample!=sample || r->source!=src || r->parent!=parent || r->serial!=N(voice,0xf0))goto done;
    r->pending=0;
    if(!r->asset_key){
        if(r->apply.seq!=trace.seq)goto done;
        W id=r->id;
        char name[513]={0};
        ReleaseSRWLockExclusive(&guard);
        bool ok=ref_name6l(c,asset,name);
        AcquireSRWLockExclusive(&guard);
        r=row(id);
        if(!allowed6l(c) || !bound6l(r) || r->apply.seq!=trace.seq)goto done;
        if(!ok){trace.name_fail++;r->fail=1;goto done;}
        memcpy(r->frame.name,name,sizeof name);
        r->asset_key=asset;r->frame.handle=r->handle;
    }
    if(r->asset_key!=asset || !ref_pose6l(voice,sample,asset,wrapper,r->serial,&r->frame)){
        trace.pose_fail++;
        r->ineligible|=(B(voice,0xa4)?1u:0)|(B(voice,0xa5)?2u:0)|(B(voice,0xa8)?4u:0)|
            (N(sample,0x1c)==0xea35e462u?8u:0)|(B(sample,0x70)>1?16u:0);
        goto done;
    }
#ifdef DKCR_FULL6M
    struct D4ZVoice6j *v=&r->frame.voice;
    W hd=N(voice,0x88),far_word=N(voice,0x8c);
    U points=P(P(voice,0xf8),0x10);
    W knot=N(points,0x18)?N(points,0x20):0x7fc00000u;
    memcpy(&v->current_hd,&hd,4);memcpy(&v->current_far,&far_word,4);memcpy(&v->knot,&knot,4);
    if(trace.unread!=missing)v->knot=NAN;
#endif
    trace.eligible++;r->pending=1;
done:
    ReleaseSRWLockExclusive(&guard);
}
void dkcr6l_selected(Cpu *c) {
    // At 8183c x0 is the actual member, x19 the current channel. Their
    // original use is the very next dispatch. Only flags 51/52 are eligible:
    // bit 4 takes the setter exit before the optional virtual +b0 loop.
    AcquireSRWLockExclusive(&guard);
    Row *r=row(trace.lanes[0].selected);
    U ch=c->x[19],member=c->x[0];
    if(!allowed6l(c) || !bound6l(r) || !r->pending || !r->consistent ||
       c->x[21] || ch!=r->channel || member!=r->member)goto done;
    r->pending=0;
    W id=r->id;
    U wrapper=r->wrapper;
    struct RefFrame6l in=r->frame;
#ifdef DKCR_FULL6M
    struct D4ZFamily family={0};
    bool event=overlay6m(r,&in,&family);
    enum D4ZRoute6j route=D4Z_KEEP6J;
    unsigned near_path=0;
    in.scope.near_result=&near_path;
    ReleaseSRWLockExclusive(&guard);
    int rc=ref_publish6m(c,ch,member,wrapper,&in,event?&family.event:NULL,&route);
#else
    ReleaseSRWLockExclusive(&guard);
    int rc=ref_publish6l(c,ch,member,wrapper,&in);
#endif
    AcquireSRWLockExclusive(&guard);
    r=row(id);
    if(!allowed6l(c) || !bound6l(r) || trace.lanes[0].selected!=id)goto done;
#ifdef DKCR_FULL6M
    if(in.scope.definition_current)r->def=in.voice.definition;
    if(route!=D4Z_KEEP6J)r->computed[route]++;
    if(rc==2 || rc==3){
        r->role=event;r->route=route;r->near_path=near_path;
        if(rc==2)r->writes[route]++;
    }
#endif
    if(rc==0)trace.rejected++;
    else if(rc==1)trace.policy_keep++;
    else if(rc==4){r->fail=4;r->live=0;trace.failed++;}
    else {
        r->frame.pub=in.pub;r->live=1;
        if(rc==2){trace.published++;r->published++;}
        else trace.repeat++;
    }
done:
    ReleaseSRWLockExclusive(&guard);
}
bool dkcr6l_hold(Cpu *c) {
    if(c->x[30]!=GA(DKCR6K_RESET_LR) || c->x[1]!=1)return false;
    AcquireSRWLockExclusive(&guard);
    U ch=c->x[0];
    Row *r=find(ch,0);
    struct D4ZVoice6j v={0};
    U current=allowed6l(c) && bound6l(r) && r->live ? P(ch,0x90):0;
    bool hold=current && current==r->member && ref_member6l(ch,current,r->wrapper,r->handle,&v) &&
        ref_owned6l(ch,r->handle,&r->frame.pub);
    if(hold)trace.holds++;
    ReleaseSRWLockExclusive(&guard);
    return hold;
}

#ifdef DKCR_FULL6M
uint32_t dkcr6m_bass(const Cpu *c,unsigned site,U dsp,U ch,W word) {
    if(site>=6)return word;
    AcquireSRWLockExclusive(&guard);
    W next=word;
    if(allowed6l(c)) {
        trace.bass6m_seen[site]++;
        next=ref_bass6m(dsp,ch,word);
        W mode=N(ch,0x118);
        trace.bass_mode=mode;
        trace.bass_original=word;trace.bass_next=next;trace.bass_dsp=dsp;trace.bass_channel=ch;
        trace.bass_check=trace.bass_writer=0;
        if(next!=word){
            trace.bass6m_changed[site]++;
            if(mode<=2){
                trace.bass_in[mode]++;
                if(!trace.bass_first[mode])trace.bass_first[mode]=word;
                trace.bass_check=site+1;
            }
        }
        // Existing six-word Mode-2 telemetry predicts the original LFE
        // load. Reflect the actual local substitution, only for this row.
        if(site==5) {
            Row *r=row(trace.lanes[0].selected);
            if(r && r->loaded && r->member==dsp && r->channel==ch && r->blended[3]==word)
                r->blended[3]=next;
        }
    }
    ReleaseSRWLockExclusive(&guard);
    return next;
}
#endif
