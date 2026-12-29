#include "vezel.h"

using namespace juce;

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wsign-conversion", "-Wfloat-conversion", "-Wfloat-equal", "-Wshadow", "-Wswitch-enum")
#if JUCE_CLANG
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wimplicit-int-float-conversion", "-Wimplicit-float-conversion", "-Wnullable-to-nonnull-conversion", "-Wgnu-statement-expression", "-Wdeprecated-anon-enum-enum-conversion")
#endif

#include "source/VZShader.cpp"
#include "source/VZGraphics.cpp"
#include "source/VZRenderer.cpp"
#include "source/VZSurface.cpp"
