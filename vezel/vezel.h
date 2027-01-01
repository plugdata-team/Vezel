/*
 // Copyright (c) 2021-2026 Timothy Schoen and contributors, see "README.md"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#pragma once
#define VEZEL_H_INCLUDED

#ifdef __APPLE__
#    include <TargetConditionals.h>
#endif

/** Config: VEZEL_METAL
    Adds the Metal renderer, for macOS and iOS.
*/
#ifndef VEZEL_METAL
#    ifdef __APPLE__
#        define VEZEL_METAL 1
#    else
#        define VEZEL_METAL 0
#    endif
#endif

/** Config: VEZEL_GL
    Adds the OpenGL renderer.
*/
#ifndef VEZEL_GL
#    if TARGET_OS_IPHONE
#        define VEZEL_GL 0
#    else
#        define VEZEL_GL 1
#    endif
#endif

/** Config: VEZEL_GLES
    Uses OpenGL ES 3 instead of OpenGL 3.2. By default, it does that on Android and if JUCE does (on Linux with NEEDS_OPENGL_ES).
*/
#ifndef VEZEL_GLES
#    if JUCE_OPENGL_ES || defined(__ANDROID__)
#        define VEZEL_GLES 1
#    else
#        define VEZEL_GLES 0
#    endif
#endif

/** Config: VEZEL_FREETYPE
    Reads fonts with FreeType, and lays out text with libraqm and HarfBuzz. Without this, derive from VZTypeface to draw text with
    another library. This doesn't do anything with JUCE, because that has its own fonts.
*/
#ifndef VEZEL_FREETYPE
#    define VEZEL_FREETYPE 1
#endif

/** Config: VEZEL_ACCURATE_LAYERS
    Draws transparency layers to a texture first if their shapes can overlap, so they look like they do in JUCE. Without this, every
    shape gets the opacity of the layer, so you can see through the ones that overlap. Blend modes in a layer then also change what is
    behind it.
*/
#ifndef VEZEL_ACCURATE_LAYERS
#    define VEZEL_ACCURATE_LAYERS 1
#endif

/** Config: VEZEL_ACCURATE_CLIPS
    Clips to paths, images and lists of rectangles with a texture. Without this, it clips to their bounds. Rectangles and round
    corners don't need it, unless they're rotated or stick out of each other. Lists of up to 8 rectangles on whole pixels don't either.
*/
#ifndef VEZEL_ACCURATE_CLIPS
#    define VEZEL_ACCURATE_CLIPS 1
#endif

/** Config: VEZEL_ACCURATE_STROKES
    Draws transparent lines that cross themselves to a texture first, or fills their outline if they are large, so they look like they do
    in JUCE. Without this, they are less transparent where they cross.
*/
#ifndef VEZEL_ACCURATE_STROKES
#    define VEZEL_ACCURATE_STROKES 1
#endif

/** Config: VEZEL_ACCURATE_EDGES
    Calculates how much of each pixel is inside of lines, circles, rounded rectangles and round clip regions, instead of estimating it.
    Without this, slanted edges are up to 4% too light or too dark, and lines of one pixel up to 9%.
*/
#ifndef VEZEL_ACCURATE_EDGES
#    define VEZEL_ACCURATE_EDGES 0
#endif

#include "source/VZTypes.h"
#include "source/VZShader.h"
#include "source/VZEffects.h"
#include "source/VZGraphics.h"

#if !JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
#    include "source/VZContext.h"
#endif
