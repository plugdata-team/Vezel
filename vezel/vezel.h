/*
 // Copyright (c) 2021-2026 Timothy Schoen and contributors, see "README.md"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

/*******************************************************************************
 BEGIN_JUCE_MODULE_DECLARATION

  ID:                 vezel
  vendor:             Timothy Schoen
  version:            0.1.0
  name:               Vezel
  description:        Draws JUCE components on the GPU with Metal or OpenGL, with your own shaders
  license:            MIT
  minimumCppStandard: 20

  dependencies:       juce_gui_basics, juce_opengl
  OSXFrameworks:      CoreText Metal QuartzCore
  iOSFrameworks:      CoreText Metal QuartzCore

 END_JUCE_MODULE_DECLARATION
*******************************************************************************/

#pragma once
#define VEZEL_H_INCLUDED

#include <juce_gui_basics/juce_gui_basics.h>

#if JUCE_VERSION < 0x80009
#    error "Vezel needs JUCE 8.0.9 or newer"
#endif

/** Config: VEZEL_METAL
    Adds the Metal renderer, for macOS and iOS.
*/
#ifndef VEZEL_METAL
#    define VEZEL_METAL (JUCE_MAC || JUCE_IOS)
#endif

/** Config: VEZEL_GL
    Adds the OpenGL renderer. It uses OpenGL ES 3 if JUCE does (always on Android, on Linux with NEEDS_OPENGL_ES), and OpenGL 3.2 otherwise.
*/
#ifndef VEZEL_GL
#    define VEZEL_GL (!JUCE_IOS)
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

/** Config: VEZEL_REPAINT_DEBUG
    Draws a random colour on top of everything that gets repainted.
*/
#ifndef VEZEL_REPAINT_DEBUG
#    define VEZEL_REPAINT_DEBUG 0
#endif

#if VEZEL_METAL && !(JUCE_MAC || JUCE_IOS)
#    error "Metal only works on macOS and iOS"
#endif

#include "source/VZShader.h"
#include "source/VZGraphics.h"
#include "source/VZSurface.h"
