#pragma once
#include "AioraTypes.h"

namespace aiora::operator_drag {
// Point drags use nonnegative IDs, -1/-2 are idle/empty graph,
// and -10..-13 are operator sliders. Keep the two wave-edit
// control banks disjoint, including overtones 51..55.
inline constexpr int harmonicBase=-50;
inline constexpr int textureBase=-200;
inline constexpr int harmonicCount=static_cast<int>(kEditableHarmonics);
inline constexpr int textureCount=5;
constexpr int harmonic(int index) noexcept {return harmonicBase-index;}
constexpr int texture(int index) noexcept {return textureBase-index;}
constexpr bool isHarmonic(int id) noexcept {
    return id<=harmonicBase&&id>harmonicBase-harmonicCount;
}
constexpr bool isTexture(int id) noexcept {
    return id<=textureBase&&id>textureBase-textureCount;
}
constexpr int harmonicIndex(int id) noexcept {return harmonicBase-id;}
constexpr int textureIndex(int id) noexcept {return textureBase-id;}
static_assert(harmonicBase-harmonicCount+1>textureBase,
    "Harmonic and texture drag IDs must not overlap");
static_assert(harmonicBase<-13,"Wave targets must not overlap operator sliders");
}
