#include "OperatorDragTargets.h"
#include <cassert>
#include <cstdio>
using namespace aiora::operator_drag;
int main(){
    for(int i=0;i<harmonicCount;++i){
        const int id=harmonic(i);
        assert(isHarmonic(id)&&!isTexture(id));
        assert(harmonicIndex(id)==i);
        for(int j=0;j<harmonicCount;++j)assert((harmonic(j)==id)==(i==j));
    }
    for(int i=0;i<textureCount;++i){
        const int id=texture(i);
        assert(isTexture(id)&&!isHarmonic(id)&&textureIndex(id)==i);
    }
    for(int id:{-1,-2,-10,-11,-12,0,1,63,harmonicBase-harmonicCount,textureBase-textureCount})
        assert(!isHarmonic(id)&&!isTexture(id));
    for(int i=50;i<=54;++i)assert(isHarmonic(harmonic(i))&&!isTexture(harmonic(i)));
    std::printf("PASS: %d overtone and %d texture targets are disjoint; harmonics 51-55 route correctly\n",harmonicCount,textureCount);
}
