#pragma once
#include "direct6k.h"
struct RefFrame6l {
    struct D4ZVoice6j voice; // clip pointer always null between operations
    struct D4ZScope6l scope;
    struct D4ZPublication pub;
    uint32_t handle;
#ifdef DKCR_FULL6M
    bool actor_flags_clear;
#endif
    char name[513];
};
bool ref_name6l(Cpu *,uint64_t,char [513]);
bool ref_pose6l(uint64_t,uint64_t,uint64_t,uint64_t,uint32_t,struct RefFrame6l *);
bool ref_member6l(uint64_t,uint64_t,uint64_t,uint32_t,struct D4ZVoice6j *);
bool ref_owned6l(uint64_t,uint32_t,struct D4ZPublication *);
int ref_publish6l(Cpu *,uint64_t,uint64_t,uint64_t,struct RefFrame6l *);
#ifdef DKCR_FULL6M
unsigned dkcr6m_epoch(Cpu *);
bool dkcr6m_family(const Cpu *,struct D4ZEvent6j *,struct D4ZMaterial6j [256]);
void dkcr6m_node(Cpu *,const struct D4ZFamily *,uint64_t,uint64_t,unsigned);
void dkcr6m_op(Cpu *,unsigned,uint64_t,uint64_t,uint64_t);
void dkcr6m_parameter(Cpu *,unsigned,uint64_t,uint64_t,uint64_t);
bool ref_parameter6m(Cpu *,unsigned,uint64_t,uint64_t,uint64_t);
bool ref_event_current6m(const struct D4ZPlaying *,const struct D4ZEvent6j *);
bool ref_managed6m(const struct D4ZPlaying *,uint64_t,uint64_t,struct RefFrame6l *);
uint32_t ref_bass6m(uint64_t,uint64_t,uint32_t);
int ref_publish6m(Cpu *,uint64_t,uint64_t,uint64_t,struct RefFrame6l *,
                 const struct D4ZEvent6j *,enum D4ZRoute6j *);
#endif
