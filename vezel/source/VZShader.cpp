/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <atomic>

static std::string toStdString(auto const& text)
{
    if constexpr (requires { text.toStdString(); })
        return text.toStdString();
    else
        return text;
}

struct VZShader::Source {
    // For one graphics API
    struct Code {
        std::string const text;
        mutable std::atomic<bool> works = !text.empty(); // until it turns out that it doesn't compile
    };

    std::string const name;
    Code const metal, openGL;
};

VZShader::VZShader(VZString const& name, VZString const& metalSource, VZString const& openGLSource, Fallback fallbackFunction)
    : source(new Source { toStdString(name), { toStdString(metalSource) }, { toStdString(openGLSource) } })
    , fallback(std::move(fallbackFunction))
{
    jassert(!source->name.empty() && source->name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos);
    jassert(fallback); // without this, it's invisible in SVG images and if there's no GPU
}
