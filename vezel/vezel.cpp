#include "vezel.h"

#if VEZEL_GL
#    include <juce_opengl/juce_opengl.h>
#endif

#if JUCE_MAC || JUCE_IOS
// These come after the OpenGL headers of JUCE, because Apple has its own version of those. It also has another Point and Component
#    define Point CarbonDummyPointName
#    define Component CarbonDummyCompName
#    import <CoreText/CoreText.h>
#    import <Foundation/Foundation.h>
#    import <Metal/Metal.h>
#    import <QuartzCore/CAMetalLayer.h>
#    import <objc/runtime.h>
#    if JUCE_MAC
#        import <AppKit/AppKit.h>
#    else
#        import <UIKit/UIKit.h>
#    endif
#    undef Point
#    undef Component
#endif

using namespace juce;

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wsign-conversion", "-Wfloat-conversion", "-Wfloat-equal", "-Wshadow", "-Wswitch-enum")
#if JUCE_CLANG
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wimplicit-int-float-conversion", "-Wimplicit-float-conversion", "-Wnullable-to-nonnull-conversion", "-Wgnu-statement-expression", "-Wdeprecated-anon-enum-enum-conversion")
#endif

// These aren't separate files to the compiler, so each of them can use everything above it
#include "source/VZBackend.cpp"
#include "source/VZShaders.cpp"
#include "source/VZShader.cpp"
#include "source/VZRenderer.cpp"
#include "source/VZGraphicsContext.cpp"
#include "source/VZSoftwareRenderers.cpp"
#include "source/VZGraphics.cpp"
#include "source/VZSurface.cpp"

#if VEZEL_GL
#    include "source/VZBackendGL.cpp"
#endif

#if JUCE_MAC || JUCE_IOS
#    include "source/VZSystemOutlines.mm"
#endif

#if VEZEL_METAL
#    include "source/VZBackendMetal.mm"
#endif
