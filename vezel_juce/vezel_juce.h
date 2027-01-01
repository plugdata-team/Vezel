/*
 // Copyright (c) 2021-2026 Timothy Schoen and contributors, see "README.md"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

/*******************************************************************************
 BEGIN_JUCE_MODULE_DECLARATION

  ID:                 vezel_juce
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

#include <juce_gui_basics/juce_gui_basics.h>

#if JUCE_VERSION < 0x80009
#    error "Vezel needs JUCE 8.0.9 or newer"
#endif

/** Config: VEZEL_REPAINT_DEBUG
    Draws a random colour on top of everything that gets repainted.
*/
#ifndef VEZEL_REPAINT_DEBUG
#    define VEZEL_REPAINT_DEBUG 0
#endif

// The other options are in here
#include "../vezel/vezel.h"

#include "source/VZSurface.h"
