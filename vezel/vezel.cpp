#include "vezel.h"

#if VEZEL_METAL
#    import <Foundation/Foundation.h>
#    import <Metal/Metal.h>
#    import <QuartzCore/CAMetalLayer.h>
#    import <objc/runtime.h>
#endif

#ifdef __GNUC__
#    pragma GCC diagnostic ignored "-Wsign-conversion"
#    pragma GCC diagnostic ignored "-Wfloat-conversion"
#    pragma GCC diagnostic ignored "-Wfloat-equal"
#    pragma GCC diagnostic ignored "-Wshadow"
#    pragma GCC diagnostic ignored "-Wswitch-enum"
#    pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#ifdef __clang__
#    pragma clang diagnostic ignored "-Wimplicit-int-float-conversion"
#    pragma clang diagnostic ignored "-Wimplicit-float-conversion"
#    pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"
#    pragma clang diagnostic ignored "-Wgnu-statement-expression"
#    pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#endif

// These aren't separate files to the compiler, so each of them can use everything above it
#include "source/VZEffects.cpp"
#include "source/VZBackend.cpp"
#include "source/VZShaders.cpp"
#include "source/VZRasterizer.cpp"
#include "source/VZBackendSoftware.cpp"
#include "source/VZShader.cpp"
#include "source/VZShadow.cpp"
#include "source/VZRenderer.cpp"
#include "source/VZSVGRenderer.cpp"
#include "source/VZGraphics.cpp"
#include "source/VZSVG.cpp"

#if VEZEL_GL
#    include "source/VZBackendGL.cpp"
#endif

#if VEZEL_METAL
#    include "source/VZBackendMetal.mm"
#endif

#if !JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
#    include "source/VZTypes.cpp"
#    include "source/VZFonts.cpp"
#    include "source/VZContext.cpp"
#endif
