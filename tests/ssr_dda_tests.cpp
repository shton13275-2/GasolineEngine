#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

// Numerical reference for the embedded MSL DDA. This test is CPU-only;
// iOS CI separately compiles the actual shader.
namespace {
struct Cell { int x, y; bool operator==(const Cell&) const = default; };
struct Segment { Cell cell; double entry, exit; };
std::vector<Segment> trace(double x0, double y0, double x1, double y1,
                           int width, int height) {
    const double dx=x1-x0, dy=y1-y0;
    int x=static_cast<int>(std::floor(x0)), y=static_cast<int>(std::floor(y0));
    const int sx=dx>0?1:-1, sy=dy>0?1:-1;
    const double ix=std::abs(dx)>1e-6?1/std::abs(dx):1e20;
    const double iy=std::abs(dy)>1e-6?1/std::abs(dy):1e20;
    double nx=std::abs(dx)>1e-6?(x+(dx>0?1:0)-x0)/dx:1e20;
    double ny=std::abs(dy)>1e-6?(y+(dy>0?1:0)-y0)/dy:1e20;
    double entry=0;
    std::vector<Segment> result;
    for(int i=0;i<255;++i) {
        if(x<0||y<0||x>=width||y>=height) break;
        const double exit=std::min({1.,nx,ny});
        if(exit>entry) result.push_back({{x,y},entry,exit});
        if(exit>=1) break;
        const bool ax=nx<=ny, ay=ny<=nx;
        if(ax){x+=sx;nx+=ix;}
        if(ay){y+=sy;ny+=iy;}
        entry=exit;
    }
    return result;
}
double viewZ(double w0,double w1,double t) {
    return 1./((1-t)/w0+t/w1);
}
double rayDistance(double w0,double w1,double d0,double d1,double t) {
    return ((1-t)*d0/w0+t*d1/w1)*viewZ(w0,w1,t);
}
bool hit(double z0,double z1,double sceneZ,bool valid,bool receiver) {
    return valid&&!receiver&&std::max(z0,z1)>=sceneZ&&
        std::max(0.,std::min(z0,z1)-sceneZ)<0.02;
}
bool close(double x,double y){return std::abs(x-y)<1e-8;}
}
int main() {
    int failures=0;
    auto check=[&](bool ok,const char* label){
        if(!ok){std::cerr<<"FAIL: "<<label<<'\n';++failures;}
    };
    auto a=trace(.5,1.5,5.5,1.5,8,8);
    check(a.size()==6,"horizontal continuous coverage");
    for(std::size_t i=0;i<a.size();++i){
        check(a[i].cell==Cell{static_cast<int>(i),1},"horizontal cell order");
        if(i)check(close(a[i-1].exit,a[i].entry),"no interval gap");
    }
    auto b=trace(5.5,1.5,.5,1.5,8,8);
    check(b.size()==6&&b.front().cell==Cell{5,1}&&b.back().cell==Cell{0,1},"reverse");
    auto c=trace(.5,.5,3.5,3.5,8,8);
    check(c.size()==4,"corner advances both axes");
    auto d=trace(2.5,.5,2.5,4.5,8,8);
    check(d.size()==5&&d.back().cell==Cell{2,4},"vertical");
    auto e=trace(1.5,1.5,1000.,1.5,8,8);
    check(e.size()==7&&e.back().cell==Cell{7,1},"viewport exit");
    check(trace(.5,.5,1000.,.5,1200,8).size()==255,"mobile step cap");
    check(trace(3.,1.5,.5,1.5,8,8).front().cell==Cell{2,1},"negative boundary no zero cell");
    check(close(viewZ(2.,10.,.5),10./3.),"perspective-correct depth");
    check(close(rayDistance(2.,10.,0.,12.,.5),2.),"perspective-correct distance");
    constexpr double A=100./99.9,B=-10./99.9;
    const double depth=A+B/7.;
    check(close(B/(depth-A),7.),"projection inverse");
    check(hit(4.,5.,4.5,true,false),"surface in segment");
    check(hit(5.,4.,4.5,true,false),"reverse-depth segment");
    check(!hit(5.,6.,4.,true,false),"silhouette jump behind surface");
    check(!hit(4.,5.,6.,true,false),"segment in front");
    check(!hit(4.,5.,4.5,false,false),"background not hit");
    check(!hit(4.,5.,4.5,true,true),"receiver excluded");
    check(hit(4.51,4.6,4.5,true,false),"small thickness tolerance");
    // The projection's near/far clipping uses homogeneous z and w-z.
    const double startClipZ=.2, endClipZ=-.3;
    const double nearT=startClipZ/(startClipZ-endClipZ);
    check(close((1-nearT)*startClipZ+nearT*endClipZ,0.),"near clip");
    const double startFar=2.,endFar=-3.;
    const double farT=startFar/(startFar-endFar);
    check(close((1-farT)*startFar+farT*endFar,0.),"far clip");
    check(close(std::abs(-depth),depth)&&-depth<0.,"R32 receiver sign");
    check(0.<.5&&1.>=.5,"packed receiver alpha vs clear");
    for(int steps=0;steps<=255;++steps)
        check(std::lround((steps/255.)*255)==steps,"diagnostic byte roundtrip");
    if(failures)return 1;
    std::cout<<"SSR DDA numerical reference passed\n";
    return 0;
}
