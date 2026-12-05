#include "../Handoff.h"
#include <cassert>
#include <cmath>
#include <iostream>
int main() {
    using namespace handoff;
    Detector d;
    Band band{true, 94.0, 68.0, 121.0};
    double time=0;
    bool firedTooEarly=false;
    double arrived=-1;
    for (int i=0;i<100;++i) { time+=0.04; d.push(time, 35.0); if(d.isNear(band,time)) firedTooEarly=true; }
    assert(!firedTooEarly);
    const double nearStart=time;
    for (int i=0;i<100;++i) { time+=0.04; d.push(time, 70.0+(i%11)*5.0); if(d.isNear(band,time)&&arrived<0) arrived=time-nearStart; }
    std::cout << "arrived after "<<arrived<<" s\n";
    assert(arrived>=1.20 && arrived<=2.20);
    bool left=false;
    for(int i=0;i<60;++i) { time+=0.04;d.push(time,35.0); if(!d.isNear(band,time)) left=true; }
    assert(left);
    d.resetHold();
    bool falsePositive=false;
    // Sparse interference: 1/5 samples resemble the notch; 4/5 remain out of band.
    for(int i=0;i<120;++i) {time+=0.04;d.push(time,(i%5==0)?87.0:30.0); if(d.isNear(band,time))falsePositive=true;}
    assert(!falsePositive);
    std::cout<<"detector tests passed\n";
}
