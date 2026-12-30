// Standalone functional surround arithmetic. Derived from our 4Z/5A panner
// design, not an instruction translation. No embedded game-specific tables.
#include "routing5b.h"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace {
bool unit(double v) noexcept {return std::isfinite(v) && v>=0 && v<=1;}
}
int route5b_hybrid(double center,double x,double projectedZ,double span,double level,double* out) noexcept {
    if(!out)return -1;
    if(!unit(center)||!std::isfinite(x)||!std::isfinite(projectedZ)||!std::isfinite(span)||!std::isfinite(level)||std::abs(level-1)>1e-6||std::abs(x*x+projectedZ*projectedZ-1)>2e-5||std::abs(span-projectedZ*level)>2e-5)return -3;
    if(std::abs(x)>1||std::abs(span)>1)return -4;
    // Linear directional weights; preserve total weight and keep the LFE silent.
    const double c=center<=.00001?0:center>=.99999?1:center;
    const double l=(1-x)/2,r=1-l,f=span>=.99999?1:span<=-.99999?0:(1+span)/2;
    const double m[6]={f*((1-c)*l+c*std::max(0.0,-x)),f*((1-c)*r+c*std::max(0.0,x)),f*c*(1-std::abs(x)),0,(1-f)*l,(1-f)*r};
    double sum=0;for(double a:m){if(!unit(a))return -4;sum+=a;}
    if(std::abs(sum-1)>=1e-8)return -4;
    std::memcpy(out,m,sizeof(m));return 0;
}
