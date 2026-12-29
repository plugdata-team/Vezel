/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include "VZShader.h"
#include "VZBackend.h"
#include "VZShaders.h"

VZShader::VZShader(String const& name, String const& metalSource, String const& openGLSource, Fallback fallbackFunction)
    : fallback(std::move(fallbackFunction))
{
    jassert(name.isNotEmpty() && name.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"));
    jassert(fallback); // without this, it's invisible in SVG images and if there's no GPU

    auto& registry = getRegistry();
    if (registry.isClosed) {
        Logger::writeToLog("Vezel: shader \"" + name + "\" has to be created before the first VZSurface, so it always uses its fallback");
        jassertfalse;
        return;
    }

    if (registry.sources.size() == maxShaders) {
        Logger::writeToLog("Vezel: there are too many shaders, so \"" + name + "\" always uses its fallback");
        jassertfalse;
        return;
    }

    index = static_cast<int>(registry.sources.size());
    registry.sources.push_back({ name, metalSource, openGLSource });
}

VZShader::Registry& VZShader::getRegistry()
{
    static Registry registry;
    return registry;
}

bool VZBackend::compileShaders(bool const useMetal, std::function<String(String const& source)> const& compile)
{
    auto const& sources = VZShader::getRegistry().sources;
    shaders.assign(sources.size(), false);

    auto const getSource = [&](size_t const i) -> String const& { return useMetal ? sources[i].metal : sources[i].openGL; };
#if JUCE_OPENGL_ES
    auto const* const firstLine = "#line 1\n";
#else
    auto const* const firstLine = useMetal ? "#line 1\n" : "#line 0\n"; // old versions of GLSL count from the next line
#endif
    auto const compileCurrent = [&] {
        String functions, cases;
        for (size_t i = 0; i < sources.size(); i++) {
            if (shaders[i]) {
                functions << firstLine << getSource(i) << "\n";
                cases << "case " << static_cast<int>(VZPaintType::Custom) + static_cast<int>(i) << ": return " << sources[i].name << "();\n";
            }
        }
        return compile(String(shaderSource).replace("CUSTOM_FUNCTIONS\n", functions).replace("CUSTOM_CASES\n", cases));
    };

    for (size_t i = 0; i < sources.size(); i++)
        shaders[i] = getSource(i).isNotEmpty();
    if (compileCurrent().isEmpty())
        return true;

    // Add them one by one to find out which ones don't work
    shaders.assign(sources.size(), false);
    if (auto const error = compileCurrent(); error.isNotEmpty()) {
        Logger::writeToLog("Vezel: failed to compile the built-in shaders: " + error);
        return false;
    }
    for (size_t i = 0; i < sources.size(); i++) {
        if (getSource(i).isEmpty())
            continue;

        shaders[i] = true;
        if (auto const error = compileCurrent(); error.isNotEmpty()) {
            shaders[i] = false;
            Logger::writeToLog("Vezel: the " + String(useMetal ? "Metal" : "OpenGL") + " version of shader \"" + sources[i].name + "\" doesn't work, so it uses its fallback: " + error);
        }
    }
    return compileCurrent().isEmpty();
}
