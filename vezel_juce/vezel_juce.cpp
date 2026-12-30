#define JUCE_GRAPHICS_INCLUDE_RENDERING_HELPERS 1 // for the threaded renderer
#include "vezel_juce.h"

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

// Compiles Vezel itself as well, with the classes of JUCE
#include "../vezel/vezel.cpp"

using namespace juce;

#include "source/VZFallbackRenderers.cpp"
#include "source/VZGraphicsContext.cpp"
#include "source/VZSurface.cpp"

#if VEZEL_GL
#    include "source/VZGLContext.cpp"
#endif

#if VEZEL_METAL
#    include "source/VZMetalContext.mm"
#endif
