// Native assignment tracking and publication for Returns HD 1.1.0.
// Record identities are comparisons only. Never dereference a past observation.
#include "cpu.h"
#include "settings.h"
#include "rt.h"
#include "audio_scalar.h"
#include "game_addresses.h"
#include <windows.h>
#ifdef DKCR_REFERENCE6L
#include "reference6l.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <math.h>

typedef uint64_t U;
typedef uint32_t W;
enum { CAP=512, LANES=64, INIT=512 };
typedef struct { W seq,tid; } Stamp;
typedef struct {
    U voice,asset;
    W serial;
    Stamp init;
#ifdef DKCR_FULL6M
    U owner,instance,meta,effect,clip,node;
    W owner_serial,valid,parameters,timeline,begin,end;
    struct D4ZVoice6j snapshot;
    struct D4ZFamily family;
#endif
} Start;
typedef struct {
#ifdef DKCR_REFERENCE6L
    struct RefFrame6l frame;
    U asset_key;
#ifdef DKCR_FULL6M
    W params,deferred,material,computed[3],writes[3],consumed[3],route,near_path,near_hits,role;
    W mode_bass[3],used_bass[3],direct_lfe,selected_lfe;
    float first[6],last[6],min_rear,max_rear,first_pos[3],first_origin[3],first_gain,first_span,first_level;
    struct D4ZDefinition6j def;
#endif
    W blended[6],loaded,directional,ineligible;
    W pending,live,used,stored6,published,matched,fail,exact,nonzero;
#endif
    U channel,wrapper,source,member,voice,sample,callback,parent;
    W caller,id,handle,serial,count,slot,mode,flag,inputs,outputs,mask,song,format;
    W final_cb,cb2,attached,active,consistent,first_mode,stores,changed,lock_path;
    Stamp play,bind,registration,attach,init,apply_enter,apply,select,inner,a8,writer,store,
          after_apply,stop,clear,reentry,detach,release,retire;
} Row;
typedef struct {
    U cpu,thread,tls,wrapper,handle,source,voice,target,member,parent,lr;
    W os,idx,play_handle,selected,reading,writing;
    Stamp play,entered;
} Lane;
typedef struct {
    Row rows[CAP]; Start init[INIT]; Lane lanes[LANES];
    W seq,allocated,nlanes,starts,unread,bad_thread,before_attach,plain,managed,queued,
      mismatch,clears,detaches,revoked,post_store,paired,stored,multi,nested,other,cbchanges;
#ifdef DKCR_REFERENCE6L
    W exact6,nonzero6,read_mode2,arm,eligible,name_fail,pose_fail,policy_keep,rejected,published,repeat,failed,mode2,consumed,holds,disarmed;
#ifdef DKCR_FULL6M
    struct {U node,owner;W serial,epoch;} play6m;
    struct {U owner,meta,voice;W serial,out[5][3],bits,confirmed;} param;
    W param_seen[5],param_hit[5],confirmed[5],first_in[5][3],first_out[5][3],draw;
    W nodes,node_ok,collisions,refresh[2],invalid_managed;
    U bass_target; W branch[5],bass_in[3],bass_out[3],bass_store[3],bass_first[3],exp_load,exp_pass;
    U bass_dsp,bass_channel;
    W bass_original,bass_next,bass_mode,bass_check,bass_writer,bass_exp;
    W bass6m_seen[6],bass6m_changed[6];
#endif
#endif
    W hits[29],stale,not_attached,source_change,parent_change,handle_change,self_change,voice_change,unread_apply;
} Trace;
static SRWLOCK guard=SRWLOCK_INIT;
static Trace trace;
static int running;

static U val(U object,U off,unsigned width) {
    U word=0;
    if(object && (off>UINT64_MAX-object || !kernel_audio_scalar6c(object+off,width,&word)))
        trace.unread++;
    return word;
}
#define P(p,o) val(p,o,8)
#define N(p,o) ((W)val(p,o,4))
#define B(p,o) ((W)val(p,o,1))
static Row *row(W id) {
    if(!id)return NULL;
    Row *r=&trace.rows[(id-1)%CAP];
    return r->id==id?r:NULL;
}
static Row *find(U key,int wrapper) {
    for(W i=0;i<CAP && i<trace.allocated;i++) {
        Row *r=row(trace.allocated-i);
        if(r && key && (wrapper?r->wrapper:r->channel)==key)return r;
    }
    return NULL;
}
static Lane *lane(const Cpu *c) {
    W id=GetCurrentThreadId();
    for(W i=0;i<trace.nlanes;i++){
        Lane *l=&trace.lanes[i];
        if(l->thread==(U)c->thread && l->os==id && l->tls==c->tpidr && l->cpu==(U)c)return l;
    }
    if(trace.nlanes==LANES){++trace.bad_thread;return NULL;}
    Lane *l=&trace.lanes[trace.nlanes++];
    *l=(Lane){.cpu=(U)c,.thread=(U)c->thread,.os=id,.tls=c->tpidr,.idx=trace.nlanes};
    return l;
}
#ifdef DKCR_REFERENCE6L
static U main_cpu;
static W main_os;
static int enabled;
static void capture6l(Cpu *,U);
#endif
#ifdef DKCR_FULL6M
static void finish6m(Start *,U,U,U);
#endif
static void applied(Lane *l,U voice,Stamp now) {
    if(!voice || l->voice!=voice || !l->entered.seq || N(voice,0x74)!=0 || B(voice,0xa6)!=1)return;
    U sv=P(voice,0xb8),spu=P(sv,0x18),sample=P(spu,0x28);
    if(!sample || !B(spu,0x38) || P(sv,0x10)!=sample || P(spu,0x30)){trace.queued++;return;}
    U source=P(P(spu,0x48),0x10),wrapper=P(P(source,0x358),0x10);
    if(!source || !wrapper || !P(sample,0x68))return;
    Row *r=find(wrapper,1);
    if(!r || !r->attach.seq){trace.before_attach++;return;}
    W *reason=NULL;
    W missing=trace.unread;
    if(!r->active)reason=&trace.stale;
    else if(!r->attached)reason=&trace.not_attached;
    else if(r->source && r->source!=source)reason=&trace.source_change;
    else if(r->parent && P(source,0x358)!=r->parent)reason=&trace.parent_change;
    else if(r->handle!=N(wrapper,0xb8))reason=&trace.handle_change;
    else if(P(wrapper,0xa8)!=wrapper)reason=&trace.self_change;
    if(reason){
        ++trace.mismatch;
        if(trace.unread!=missing)trace.unread_apply++;else (*reason)++;
        return;
    }
    W serial=N(voice,0xf0);
    if(r->apply.seq) {
        if(r->voice!=voice || r->serial!=serial || r->sample!=sample){
            if(!r->changed){trace.mismatch++;trace.voice_change++;}
            r->changed=now.seq;
        }
        return;
    }
    r->source=source;r->apply_enter=l->entered;r->apply=now;r->voice=voice;r->serial=serial;r->sample=sample;
    r->song=B(sample,0x70);r->format=B(voice,0x39);
    for(W j=0;j<INIT && j<trace.starts;j++){
        Start *s=&trace.init[(trace.starts-j-1)%INIT];
        if(s->voice!=voice)continue;
        if(s->serial==serial && s->asset==sample)r->init=s->init;
        break;
    }
    trace.paired++;
    if(r->init.seq)trace.managed++;else trace.plain++;
}
// Calls are synchronous. The telemetry lock protects counters only and is
// released before any original operation continues. No guest calls here.
void dkcr6l_mark(const Cpu *c,unsigned site,U a,U b,U d,U e) {
    if(!running || site>28)return;
    AcquireSRWLockExclusive(&guard);
    Lane *l=lane(c);
    if(!l)goto out;
    Stamp now={++trace.seq,l->idx};
#ifdef DKCR_REFERENCE6L
    if(enabled && main_cpu && ((U)c!=main_cpu || l->os!=main_os || trace.nlanes!=1)){
        trace.disarmed++;enabled=0;
    }
#endif
    trace.hits[site]++;
    Row *r;
    switch(site){
    case 1:l->voice=a;l->entered=now;break;
    case 24:applied(l,a,now);l->entered=(Stamp){0};break;
    case 2:{
        U voice=P(b,0x20),asset=P(P(d,0x18),0x10);
        if(voice && asset && P(b,0x30)==d && N(b,0x28)==N(voice,0xf0)){
            Start *s=&trace.init[trace.starts++%INIT];
            *s=(Start){voice,asset,N(b,0x28),now};
#ifdef DKCR_FULL6M
            if(enabled && !c->eh_resume && c->x[30]==0x7002d20318ull)finish6m(s,a,b,d);
#endif
        }
        break;}
    case 3:
        for(W j=0;j<INIT && j<trace.starts;j++)
            if(trace.init[j].voice==a)trace.init[j].voice=0;
        for(W j=0;j<CAP;j++){
            r=trace.rows+j;
            if(r->voice==a && !r->release.seq)r->release=now;
        }
        break;
    case 4:
        l->source=a;l->play_handle=(W)d;l->play=(W)b?(Stamp){0}:now;break;
    case 6:
        l->wrapper=a;l->handle=b;l->lr=d;l->parent=e;break;
    case 8:
        r=find(a,0);
        if(r && r->active){r->active=0;r->retire=now;trace.revoked++;}
        if(!b){if(r)r->clear=now;trace.clears++;break;}
        if(!a || !l->wrapper || b!=l->wrapper+0xa0 || P(a,0x70)!=b || !l->handle ||
           N(a,0x110)!=(W)l->handle || N(b-0xa0,0xb8)!=(W)l->handle){trace.other++;break;}
        r=&trace.rows[trace.allocated%CAP];
        *r=(Row){.id=++trace.allocated,.channel=a,.wrapper=l->wrapper,.handle=(W)l->handle,
                 .caller=(W)l->lr,.parent=l->parent,.active=1,.bind=now,.member=P(a,0x90),.count=N(a,0x88)};
        if(l->play_handle==r->handle && l->play.seq && (!l->parent || l->parent==l->source))
            r->play=l->play;
        break;
    case 9:
        r=find(a,0);if(!r || !r->active)break;
        if(r->registration.seq && b!=r->callback)trace.cbchanges++;
        r->registration=now;r->callback=b;
        if(r->attach.seq)r->changed=now.seq;
        break;
    case 7:
        r=find(l->wrapper,1);
        if(r && r->active && r->handle==(W)a)r->cb2=now.seq;
        break;
    case 5:
        r=find(b,1);
        if(r && r->active && r->handle==(W)d && l->wrapper==b && l->handle==d){
            r->attach=now;r->source=a;
            r->attached=N(b,0xb8)==(W)d && (a?
                (r->play.seq && a==l->source && P(P(a,0x358),0x10)==b):
                (e && r->parent==e && P(e,0x10)==b && (!l->play.seq || (r->play.seq && e==l->source))));
            r->final_cb=r->callback==GA(DKCR6L_STOP_CB);
        }
        l->wrapper=l->handle=l->play_handle=0;l->play=(Stamp){0};
        break;
    case 10:
        r=find(a,1);if(r)r->reentry=now;break;
    case 11:
        r=find(a,0);if(r){r->stop=now;if(b!=r->callback)r->changed=now.seq;}break;
    case 12:
        r=find(a,0);if(r && !r->detach.seq && r->member==b){
            r->detach=now;r->active=0;trace.detaches++;
            if(!r->retire.seq)r->retire=now;
        }break;
    case 13:
        r=find(a,0);if(r && r->member==b)r->lock_path=d!=0;break;
    case 14:
        r=find(a,0);if(r){r->active=0;if(!r->retire.seq)r->retire=now;}break;
    case 15:
        l->selected=l->reading=l->writing=0;l->member=b;
        r=find(a,0);
        if(!r || !r->active || !r->attach.seq)break;
        l->selected=r->id;
#ifdef DKCR_REFERENCE6L
        r->loaded=0;
#endif
        if(r->count!=1)trace.multi++;
        if(!r->select.seq){
            r->select=now;r->slot=(W)d;r->mode=N(a,0x118);
            r->consistent=(N(a,0x88)==r->count && r->member==b && d==0 && P(a,0x90)==b && N(a,0x110)==r->handle &&
                           P(a,0x70)==r->wrapper+0xa0 && P(a,0x298)==r->callback);
        }
        break;
    case 16:l->selected=l->reading=l->writing=0;break;
    case 17:
        r=row(l->selected);
        if(r && a==r->member && d<256 && P(a,0xc8+d*8)==b){
            l->member=b;trace.nested++;if(!r->inner.seq)r->inner=now;
        }else l->selected=0;
        break;
    case 18:l->member=a;l->reading=l->writing=0;break;
#ifdef DKCR_REFERENCE6L
    case 25:
        // At the original Mode-2 load, before any directional FMUL/FMA.
        // Recreate only the comparison words. Never forward test values.
        r=row(l->selected);
        if(r && r->live && r->active && r->member==a && r->channel==b &&
           d==r->frame.pub.matrix && !r->release.seq && !r->stop.seq &&
           !r->changed && ref_owned6l(b,r->handle,&r->frame.pub)){
            W first,missing=trace.unread;
            memcpy(&first,&r->frame.pub.row[0],4);
            if(first!=(W)e)break;
            float oldgain,mix;
            W x=(W)c->v[10],y=(W)c->v[11];
            memcpy(&oldgain,&x,4);memcpy(&mix,&y,4);
            r->directional=0;
            for(W j=0;j<6;j++){
                if(j==3){r->blended[j]=N(b,0x1ac);continue;}
                W prior=N(c->sp,0x440+0x40*j);
                float orig;memcpy(&orig,&prior,4);
                float contribution=r->frame.pub.row[j]*mix;
                float expected=fmaf(orig,oldgain,contribution);
                memcpy(&r->blended[j],&expected,4);
                if(isfinite(contribution) && contribution!=0 && isfinite(expected) && expected!=0)
                    r->directional=1;
            }
            if(missing==trace.unread){r->loaded=1;trace.read_mode2++;}
        }
        break;
#endif
#ifdef DKCR_FULL6M
    case 26:
        if(a<5 && trace.bass_check==a+1 && d==trace.bass_dsp && e==trace.bass_channel &&
           (W)b==0 && N(e,0x1ac)==trace.bass_original){
            trace.branch[a]++;trace.bass_out[trace.bass_mode]++;
        }
        trace.bass_check=0;
        break;
    case 27:
        trace.exp_load++;trace.bass_exp=1;trace.bass_check=0;
        trace.bass_dsp=a;trace.bass_original=(W)d;break;
    case 28:
        if(trace.bass_exp && trace.bass_dsp==a && trace.bass_original==(W)d)trace.exp_pass++;
        trace.bass_exp=0;break;
#endif
    case 19:
#ifdef DKCR_FULL6M
        trace.bass_writer=0;
        if(trace.bass_check==6 && trace.bass_dsp==a && b==GA(DKCR6L_A8) &&
           (W)d==trace.bass_next && P(a,0x28)==trace.bass_channel &&
           N(trace.bass_channel,0x1ac)==trace.bass_original){
            trace.bass_out[trace.bass_mode]++;trace.bass_writer=1;
        }
        trace.bass_check=0;
#endif
        l->reading=l->writing=0;
        r=row(l->selected);
        if(!r || !r->active || a!=l->member || b!=GA(DKCR6L_A8) || P(a,0x28)!=r->channel)break;
#ifdef DKCR_REFERENCE6L
        r->matched=0;r->exact=0;r->nonzero=0;
        if(r->live && r->member==a && !r->changed && !r->release.seq && !r->stop.seq){
            W same=r->loaded;
            for(W j=0;j<6;j++)if(r->blended[j]!=(W)c->v[j])same=0;
            r->exact=same;r->nonzero=r->directional;r->loaded=0;
        }
#endif
        l->reading=r->id;
        if(!r->a8.seq){
            U sound=P(a,0x38);
            r->a8=now;r->flag=B(a,0x48);r->mask=N(sound,0x74);
            r->first_mode=N(P(a,0x28),0x118);
        }break;
    case 20:l->reading=l->writing=0;break;
    case 21:break;
    case 22:
#ifdef DKCR_FULL6M
        if(trace.bass_writer==1 && trace.bass_dsp==a && P(a,0x4b8)==b && b && d==6){
            trace.bass_target=b;trace.bass_writer=2;
        }else trace.bass_writer=0;
#endif
        r=row(l->reading);l->writing=0;
#ifdef DKCR_REFERENCE6L
        if(r && r->live && r->active && r->member==a && d==6 && e==1){
            U ch=P(a,0x28);
            r->matched=ch==r->channel && ref_owned6l(ch,r->handle,&r->frame.pub);
            if(r->matched){trace.mode2++;r->used++;}
        }
#endif
        if(r && r->active && l->member==a && b && P(a,0x4b8)==b){
            if(!r->writer.seq){r->writer=now;r->outputs=(W)d;r->inputs=(W)e;}
            l->target=b;l->writing=r->id;
        }break;
    case 23:
#ifdef DKCR_FULL6M
        if(trace.bass_writer==2 && a==trace.bass_target && b==GA(DKCR6L_PRIMARY_RETURN)){
            trace.bass_store[trace.bass_mode]++;
            Row *z=row(l->selected);
            if(z && z->active && z->channel==trace.bass_channel)z->used_bass[trace.bass_mode]++;
        }
        trace.bass_writer=0;
#endif
        r=row(l->writing);l->writing=0;
        if(r && r->active && a==l->target && b==GA(DKCR6L_PRIMARY_RETURN)){
            if(!r->store.seq){r->store=now;trace.stored++;}
            if(r->apply.seq && r->consistent && r->final_cb && !r->changed &&
               !r->release.seq && !r->after_apply.seq && !r->stop.seq){
                r->after_apply=now;trace.post_store++;
            }
            r->stores++;
#ifdef DKCR_REFERENCE6L
            if(r->matched){
                trace.consumed++;
                if(r->exact){trace.exact6++;if(r->nonzero){trace.nonzero6++;r->stored6++;
#ifdef DKCR_FULL6M
                    r->consumed[r->route]++;
                    if(r->near_path==2)r->near_hits++;
                    float *v=r->frame.pub.row;
                    float rear=v[4]*v[4]+v[5]*v[5];
                    if(r->stored6==1){
                        memcpy(r->first,v,sizeof r->first);r->min_rear=r->max_rear=rear;
                        memcpy(r->first_pos,r->frame.voice.position,sizeof r->first_pos);
                        memcpy(r->first_origin,r->frame.voice.origin,sizeof r->first_origin);
                        r->first_gain=r->frame.voice.voice_gain;r->first_span=r->frame.voice.native_span;
                        r->first_level=r->frame.voice.pan_level;
                    }
                    if(rear<r->min_rear)r->min_rear=rear;
                    if(rear>r->max_rear)r->max_rear=rear;
                    memcpy(r->last,v,sizeof r->last);
#endif
                }}
                r->matched=0;
            }
#endif
        }break;
    }
out:
    ReleaseSRWLockExclusive(&guard);
}
void dkcr6l_applied(Cpu *c,U voice,U argument) {
    dkcr6l_mark(c,24,voice,argument,0,0);
#ifdef DKCR_REFERENCE6L
    if(!argument && !c->eh_resume)capture6l(c,voice);
#endif
}

#ifdef DKCR_REFERENCE6L
#include "selected6l.inc"
#endif
#ifdef DKCR_FULL6M
// Report status from the existing frame boundary. No file or mixer callback required.
static volatile LONG64 status_due;
static bool consumption_seen;
static void native_status(void) {
    if (!running || !trace.arm || settings_audio_suspended()) return;
    ULONGLONG now = GetTickCount64();
    LONG64 due = InterlockedCompareExchange64(&status_due, 0, 0);
    if (now < (ULONGLONG)due || InterlockedCompareExchange64(&status_due, now + 1000, due) != due) return;
    if (!TryAcquireSRWLockExclusive(&guard)) return;
    bool stopped = trace.disarmed || trace.bad_thread;
    W ref = 0, actor = 0, bass = trace.bass_out[0] + trace.bass_out[2];
    if (!consumption_seen && !stopped && bass && trace.nonzero6) {
        for (W i = 0; i < CAP; ++i) {
            ref += trace.rows[i].consumed[1];
            actor += trace.rows[i].consumed[2];
        }
    }
    if (ref && actor) consumption_seen = true;
    ReleaseSRWLockExclusive(&guard);
    if (stopped) {
        settings_audio_suspend();
        LOG("[audio] Native positioning suspended by guard. Keeping the current stream layout.\n");
    } else if (ref && actor) {
        LOG("[audio] native stores reference=%u actor=%u bass_used=%u\n", ref, actor, bass);
    }
}
#endif

void dkcr6l_report(int final) {
    if (!final) native_status();
}
void dkcr6l_begin(bool supported, bool native_mode) {
    memset(&trace,0,sizeof trace);
    main_cpu=0;main_os=0;enabled=0;
    status_due = 0;
    consumption_seen = false;
    trace.arm=supported && native_mode;
    running = trace.arm;
    if (running) dkcr6l_report(0);
}
