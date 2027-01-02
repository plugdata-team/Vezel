/*
 // Copyright (c) 2026 Timothy Schoen
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

static std::string toStdString(auto const& text)
{
    if constexpr (requires { text.toStdString(); })
        return text.toStdString();
    else
        return text;
}

VZShader::VZShader(VZString const& shaderName, VZString const& metalSource, VZString const& openGLSource, Fallback fallbackFunction)
    : fallback(std::move(fallbackFunction))
{
    auto const name = toStdString(shaderName);
    jassert(!name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos);
    jassert(fallback); // without this, it's invisible in SVG images and if there's no GPU

    auto& registry = getRegistry();
    if (registry.isClosed) {
        writeToLog("Vezel: shader \"" + name + "\" has to be created before the first VZSurface or VZContext, so it always uses its fallback");
        jassertfalse;
        return;
    }

    if (registry.sources.size() == maxShaders) {
        writeToLog("Vezel: there are too many shaders, so \"" + name + "\" always uses its fallback");
        jassertfalse;
        return;
    }

    index = static_cast<int>(registry.sources.size());
    registry.sources.push_back({ name, toStdString(metalSource), toStdString(openGLSource) });
}

VZShader::Registry& VZShader::getRegistry()
{
    static Registry registry;
    return registry;
}

bool VZBackend::compileShaders(bool const useMetal, std::function<std::string(std::string const& source)> const& compile)
{
    auto const& sources = VZShader::getRegistry().sources;
    shaders.assign(sources.size(), false);

    auto const getSource = [&](size_t const i) -> std::string const& { return useMetal ? sources[i].metal : sources[i].openGL; };
#if VEZEL_GLES
    auto const* const firstLine = "#line 1\n";
#else
    auto const* const firstLine = useMetal ? "#line 1\n" : "#line 0\n"; // old versions of GLSL count from the next line
#endif
    auto const compileCurrent = [&] {
        auto source = "#define ACCURATE_EDGES " + std::to_string(VEZEL_ACCURATE_EDGES) + shaderSource;
        std::string functions, cases;
        for (size_t i = 0; i < sources.size(); i++) {
            if (shaders[i]) {
                functions += firstLine + getSource(i) + "\n";
                cases += "case " + std::to_string(static_cast<size_t>(VZPaintType::Custom) + i) + ": return " + sources[i].name + "();\n";
            }
        }
        for (auto const& [name, code] : { std::pair<std::string, std::string_view>("CUSTOM_FUNCTIONS\n", functions), { "CUSTOM_CASES\n", cases }, { "EFFECT_FUNCTIONS\n", effectShaderSource } })
            source.replace(source.find(name), name.size(), code);
        return compile(source);
    };

    for (size_t i = 0; i < sources.size(); i++)
        shaders[i] = !getSource(i).empty();
    if (compileCurrent().empty())
        return true;

    // Add them one by one to find out which ones don't work
    shaders.assign(sources.size(), false);
    if (auto const error = compileCurrent(); !error.empty()) {
        writeToLog("Vezel: failed to compile the built-in shaders: " + error);
        return false;
    }
    for (size_t i = 0; i < sources.size(); i++) {
        if (getSource(i).empty())
            continue;

        shaders[i] = true;
        if (auto const error = compileCurrent(); !error.empty()) {
            shaders[i] = false;
            writeToLog("Vezel: the " + std::string(useMetal ? "Metal" : "OpenGL") + " version of shader \"" + sources[i].name + "\" doesn't work, so it uses its fallback: " + error);
        }
    }
    return compileCurrent().empty();
}
