#include "vezel.h"

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wsign-conversion", "-Wfloat-conversion", "-Wfloat-equal", "-Wshadow", "-Wswitch-enum")
#if JUCE_CLANG
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wimplicit-int-float-conversion", "-Wimplicit-float-conversion", "-Wnullable-to-nonnull-conversion", "-Wgnu-statement-expression", "-Wdeprecated-anon-enum-enum-conversion")
#endif

#if VEZEL_GL
#    include "source/VZBackendGL.cpp"
#endif
