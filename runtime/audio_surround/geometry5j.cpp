#include "geometry5j.h"
#include <algorithm>
#include <cmath>
namespace dkcr::audio5j {
namespace {
double dot(const Vec3& a,const Vec3& b) noexcept {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
bool finite(const Vec3& a) noexcept {return std::isfinite(a[0])&&std::isfinite(a[1])&&std::isfinite(a[2]);}
bool signed_unit(double a) noexcept {return std::isfinite(a)&&std::abs(a)<=1.;}
bool unit(double a) noexcept {return std::isfinite(a)&&a>=0.&&a<=1.;}
double weight(const Vec3& d,const Vec3& u,double near) noexcept {
    const double height=.95*dot(d,u);Vec3 plane{};
    for(unsigned i=0;i<3;i++)plane[i]=d[i]-height*u[i];
    const double dist2=dot(plane,plane),r=2.*near;
    if(!std::isfinite(dist2)||!std::isfinite(r*r))return -1.;
    return r>0&&dist2<r*r?dist2/(r*r):1.;
}
}
bool project(const Pose& p,bool partial,Projection& out) noexcept {
    if(!finite(p.origin)||!finite(p.position)||!finite(p.right)||!finite(p.up)||!finite(p.forward)||
       !unit(p.pan_level)||(!partial&&std::abs(p.pan_level-1.)>1e-6)||!signed_unit(p.native_pan)||!signed_unit(p.native_span)||
       !std::isfinite(p.radius)||p.radius<=1e-6||p.radius>1e6)return false;
    for(const Vec3* v:{&p.right,&p.up,&p.forward})if(std::abs(dot(*v,*v)-1.)>.02)return false;
    if(std::abs(dot(p.right,p.up))>.02||std::abs(dot(p.right,p.forward))>.02||std::abs(dot(p.up,p.forward))>.02)return false;
    Projection q{};Vec3 planar{};
    for(unsigned i=0;i<3;i++)q.delta[i]=p.position[i]-p.origin[i];
    const double uu=dot(p.up,p.up),du=dot(q.delta,p.up);
    for(unsigned i=0;i<3;i++)planar[i]=uu*q.delta[i]-du*p.up[i];
    const double norm=std::sqrt(dot(planar,planar));if(!std::isfinite(norm)||norm<1e-5)return false;
    for(double& v:planar)v/=norm;
    q.x=std::clamp(dot(planar,p.right),-1.,1.);q.z=std::clamp(dot(planar,p.forward),-1.,1.);
    if(std::abs(q.z*p.pan_level-p.native_span)>.02)return false;
    const double r2=p.radius*p.radius;
    const double gate=1.-std::clamp((dot(planar,planar)-r2)/(-.75*r2),0.,1.);
    q.native_x=q.x*gate*p.pan_level;
    if(std::abs(q.native_x-p.native_pan)>.03)return false;
    out=q;return true;
}
bool select_reference_axes(const Pose& p,const PositionPolicy& c,Axes& out) noexcept {
    if(c.admission==NearAdmission::unknown||!signed_unit(p.native_pan)||!signed_unit(p.native_span))return false;
    Projection q{};Axes a{};
    if(c.admission==NearAdmission::strict_verified){
        if(!c.original_metadata_verified||!std::isfinite(c.near)||c.near<0||!std::isfinite(c.cache)||c.cache<0||
           !std::isfinite(c.knot)||!std::isfinite(c.expected_knot)||c.knot!=c.expected_knot||
           (c.cache!=0&&c.cache!=c.expected_knot&&
            (!c.original_knot_verified||!std::isfinite(c.original_knot)||c.original_knot<0||c.cache!=c.original_knot))||!project(p,true,q))return false;
        const double w=weight(q.delta,p.up,c.near),cached=weight(q.delta,p.up,c.cache);
        if(!unit(w)||!unit(cached)||(p.pan_level!=1.&&std::abs(p.pan_level-cached)>.0001))return false;
        a={w*q.x,w*q.z};
    }else{
        // If a valid fully directional pose is present, preserve projected X.
        // For a known partial blend, use the original pan, not a guessed X.
        if(project(p,false,q))a={q.x,p.native_span};
        else if(project(p,true,q)&&std::abs(p.pan_level-1.)>1e-6)a={p.native_pan,p.native_span};
        else return false;
    }
    if(!signed_unit(a.pan)||!signed_unit(a.span))return false;
    out=a;return true;
}
}
