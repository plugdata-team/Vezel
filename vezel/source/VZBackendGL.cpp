/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#include <juce_opengl/juce_opengl.h>
using namespace juce::gl;

#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
#    define EGL_NO_X11
#    include <EGL/egl.h>
#    include <EGL/eglext.h>
#endif

#include "VZBackend.h"

#include <cstddef>
#include <cstring>
#include <string>
#include <unordered_map>

// Puts the framebuffer on the screen, with rounded bottom corners if the radius isn't 0. Metal doesn't need a shader for this
static constexpr auto blitShaderSource = R"(
#ifdef GL_ES
precision highp float;
#endif

#ifdef VERTEX_SHADER
in vec2 position;
out vec2 uv;

void main()
{
    uv = position * 0.5 + 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
}
#endif

#ifdef FRAGMENT_SHADER
uniform sampler2D tex;
uniform float radius;
in vec2 uv;
out vec4 outColour;

// 1 inside the corner and 0 outside, with 1px of antialiasing
float cornerCoverage(vec2 pos, vec2 centre)
{
    float d = length(pos - centre) - radius;
    float aa = fwidth(d) * 0.5;
    return clamp(0.5 - d / max(aa * 2.0, 0.0001), 0.0, 1.0);
}

void main()
{
    outColour = texture(tex, uv);
    if (radius > 0.0 && gl_FragCoord.y < radius) {
        float width = float(textureSize(tex, 0).x);
        if (gl_FragCoord.x < radius)
            outColour *= cornerCoverage(gl_FragCoord.xy, vec2(radius));
        else if (gl_FragCoord.x > width - radius)
            outColour *= cornerCoverage(gl_FragCoord.xy, vec2(width - radius, radius));
    }
}
#endif
)";

#if !JUCE_OPENGL_ES
static constexpr auto glslVersion = "#version 150 core\n";
static constexpr GLint requiredMinorVersion = 2;
static constexpr GLenum primitiveRestart = GL_PRIMITIVE_RESTART;
static constexpr GLenum pixelFormat = GL_BGRA;
static constexpr GLenum timeElapsed = GL_TIME_ELAPSED;
#else
static constexpr auto glslVersion = "#version 300 es\n";
static constexpr GLint requiredMinorVersion = 0;
static constexpr GLenum primitiveRestart = GL_PRIMITIVE_RESTART_FIXED_INDEX;
static constexpr GLenum pixelFormat = GL_RGBA; // doesn't always support BGRA, so we swap red and blue ourselves
static constexpr GLenum timeElapsed = GL_TIME_ELAPSED_EXT;
#endif

class GLBackend final : public VZBackend {
public:
    GLBackend()
    {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &screenFramebuffer);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxImageSize);

        // Whole multiples of 16 satisfy any GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT
        GLint maxBlockSize = 16384;
        glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &maxBlockSize);
        callsPerBlock = std::min(maxBlockSize, 65536) / static_cast<int>(sizeof(Uniforms)) & ~15;

        juce::String shaderSource, error;
        bool const compiled = compileShaders(false, [&](juce::String const& source) {
            glDeleteProgram(normalShader.program);
            normalShader = createShader(shaderSource = source, "", error = {});
            return normalShader.program || error.isNotEmpty() ? error : juce::String("unknown error");
        });
        if (!compiled)
            return;

        singleShader = createShader(shaderSource, "#define SINGLE_CALL\n", error);
        solidShader = createShader(shaderSource, "#define SOLID_COLOUR\n", error);
        blitProgram = createProgram(blitShaderSource, {}, { "position" }, error);
        if (error.isNotEmpty()) {
            juce::Logger::writeToLog("Vezel: failed to compile OpenGL shaders: " + error);
            return;
        }

        glGenVertexArrays(1, &vertexArray);
        for (auto* buffer : { &vertexBuffer, &vertexCallBuffer, &indexBuffer, &uniformBuffer })
            glGenBuffers(1, &buffer->id);

        glBindVertexArray(vertexArray);
        for (int i = 0; i < 3; i++)
            glEnableVertexAttribArray(i);
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer.id);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(VZVertex), nullptr);
        glVertexAttribPointer(1, 4, GL_SHORT, GL_TRUE, sizeof(VZVertex), reinterpret_cast<void*>(offsetof(VZVertex, u)));
        glBindBuffer(GL_ARRAY_BUFFER, vertexCallBuffer.id);
        glVertexAttribIPointer(2, 1, GL_UNSIGNED_SHORT, 0, nullptr);

        constexpr float corners[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
        glGenVertexArrays(1, &blitVertexArray);
        glGenBuffers(1, &blitBuffer);
        glBindVertexArray(blitVertexArray);
        glBindBuffer(GL_ARRAY_BUFFER, blitBuffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindVertexArray(0);

        constexpr uint32_t transparent = 0;
        emptyTexture = createTexture(juce::Image::ARGB, 1, 1, 0, &transparent);
    }

    ~GLBackend() override
    {
        for (auto const program : { normalShader.program, singleShader.program, solidShader.program, blitProgram })
            glDeleteProgram(program);
        for (auto const buffer : { vertexBuffer.id, vertexCallBuffer.id, indexBuffer.id, uniformBuffer.id, blitBuffer })
            glDeleteBuffers(1, &buffer);
        for (auto const array : { vertexArray, blitVertexArray })
            glDeleteVertexArrays(1, &array);
        for (auto const& [id, texture] : textures)
            glDeleteTextures(1, &texture.texture);
        glDeleteTextures(1, &emptyTexture.texture);
        glDeleteQueries(1, &timerQuery);
        deleteFramebuffer(framebuffer);
        deleteFramebuffer(layerFramebuffer);
    }

    bool isValid() const { return emptyTexture.texture != 0; }

    void createImage(int const image, juce::Image::PixelFormat const format, int const width, int const height, int const flags, void const* data) override
    {
        auto const& texture = textures[image] = createTexture(format, width, height, flags, data);
        if (pixelFormat == GL_RGBA && format == juce::Image::ARGB && !(flags & VZImageFlags::RenderTarget)) {
            glBindTexture(GL_TEXTURE_2D, texture.texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
    }

    void updateImage(int const image, int const x, int const y, int const width, int const height, int const bytesPerRow, void const* data) override
    {
        auto const* texture = findImage(image);
        if (!texture)
            return;

        glBindTexture(GL_TEXTURE_2D, texture->texture);
        setUnpackRowLength(1, texture->format == juce::Image::SingleChannel ? bytesPerRow : bytesPerRow / 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, getFormat(texture->format), GL_UNSIGNED_BYTE, data);
        if (texture->flags & VZImageFlags::GenerateMipmaps)
            glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    void deleteImage(int const image) override
    {
        if (auto const it = textures.find(image); it != textures.end()) {
            glDeleteTextures(1, &it->second.texture);
            textures.erase(it);
        }
    }

    // JUCE sets this right before every frame
    juce::Rectangle<int> getWindowBounds() const override
    {
        GLint viewport[4] {};
        glGetIntegerv(GL_VIEWPORT, viewport);
        return { viewport[2], viewport[3] };
    }

    bool createFramebuffer(int const width, int const height) override
    {
        Framebuffer newFramebuffer { .texture = createTexture(juce::Image::ARGB, width, height, 0, nullptr).texture };
        glGenFramebuffers(1, &newFramebuffer.id);
        glBindFramebuffer(GL_FRAMEBUFFER, newFramebuffer.id);
        glGenRenderbuffers(1, &newFramebuffer.stencil);
        glBindRenderbuffer(GL_RENDERBUFFER, newFramebuffer.stencil);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, newFramebuffer.texture, 0);

        // Some graphics cards need a depth buffer along with the stencil
        bool complete = false;
        for (auto const& [format, attachment] : { std::pair<GLenum, GLenum>(GL_STENCIL_INDEX8, GL_STENCIL_ATTACHMENT), std::pair<GLenum, GLenum>(GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL_ATTACHMENT) }) {
            glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, newFramebuffer.stencil);
            complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            if (complete)
                break;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);

        if (complete) {
            std::swap(framebuffer, newFramebuffer);
            framebufferBounds = { width, height };
        }

        // This is the old one now, unless something went wrong
        deleteFramebuffer(newFramebuffer);
        return complete;
    }

    void readPixels(juce::Rectangle<int> const area, uint32_t* pixels) override
    {
        auto const width = area.getWidth(), height = area.getHeight();
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer.id);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(area.getX(), framebufferBounds.getHeight() - area.getBottom(), width, height, pixelFormat, GL_UNSIGNED_BYTE, pixels);
        glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);

        // OpenGL starts at the bottom
        for (int row = 0; row < height / 2; row++)
            std::swap_ranges(pixels + row * width, pixels + (row + 1) * width, pixels + (height - 1 - row) * width);

        // Swap red and blue
        if (pixelFormat == GL_RGBA) {
            for (auto& pixel : std::span(pixels, static_cast<size_t>(width) * height))
                pixel = (pixel & 0xff00ff00) | (pixel & 0xff) << 16 | (pixel >> 16 & 0xff);
        }
    }

    void present(int const width, int const height, float const cornerRadius, juce::Colour const background) override
    {
        glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);
        glViewport(0, 0, width, height);
        if (!framebuffer.id) {
            clear(background);
            return;
        }

        if (std::exchange(presentedCornerRadius, cornerRadius) != cornerRadius)
            addDamage({ &framebufferBounds, 1 });

        bool const sameSize = framebufferBounds == juce::Rectangle<int>(width, height);
        auto const areas = takeDamage(sameSize ? getBufferAge() : 0, 64 * 64);

        glDisable(GL_BLEND); // replaces what was there, so the corners stay transparent
        glUseProgram(blitProgram);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, framebuffer.texture);
        glUniform1i(glGetUniformLocation(blitProgram, "tex"), 0);
        glUniform1f(glGetUniformLocation(blitProgram, "radius"), cornerRadius);
        glBindVertexArray(blitVertexArray);
        for (auto const& area : areas) {
            if (area == framebufferBounds) {
                clear(juce::Colours::transparentBlack); // so the GPU doesn't have to load the old frame
            } else {
                glEnable(GL_SCISSOR_TEST);
                setScissor(area);
            }
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        glBindVertexArray(0);
    }

    void beginFrame(float const width, float const height, bool const shouldClear) override
    {
        viewSize[0] = width;
        viewSize[1] = height;
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer.id);
        glViewport(0, 0, framebufferBounds.getWidth(), framebufferBounds.getHeight());
        if (shouldClear)
            clear(juce::Colours::transparentBlack);
    }

    void endFrame(std::span<juce::Rectangle<int> const> const areas) override
    {
        if (hasBatches()) {
            glEnable(GL_SCISSOR_TEST);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_STENCIL_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glActiveTexture(GL_TEXTURE0);

            if (hasStencilFills())
                clearStencil(areas);

            // The bound range always spans a whole uniform block, so the buffer has to as well
            auto const blockSize = callsPerBlock * sizeof(Uniforms);
            auto const numBlocks = (uniforms.size() + callsPerBlock - 1) / callsPerBlock;
            uniformBuffer.upload(GL_UNIFORM_BUFFER, uniforms.data(), uniforms.size() * sizeof(Uniforms), numBlocks * blockSize);

            glBindVertexArray(vertexArray);
            arrangedIndices.resize(getNumIndices());
            arrangeIndices(arrangedIndices.data());
            indexBuffer.upload(GL_ELEMENT_ARRAY_BUFFER, arrangedIndices.data(), arrangedIndices.size() * sizeof(uint32_t));
            vertexCallBuffer.upload(GL_ARRAY_BUFFER, vertexCalls.data(), numVertices * sizeof(uint16_t));
            vertexBuffer.upload(GL_ARRAY_BUFFER, vertices.data(), numVertices * sizeof(VZVertex));

            glEnable(primitiveRestart);
#if !JUCE_OPENGL_ES
            glPrimitiveRestartIndex(stripEnd); // GLES always takes the highest index
#endif

            drawLayers([&](Pass const& pass) {
                juce::Rectangle<int> const bounds(pass.width, pass.height);
                bindLayerFramebuffer(findImage(pass.image)->texture, bounds);
                clear(juce::Colours::transparentBlack);
                glEnable(GL_SCISSOR_TEST);
                drawPass(pass, bounds, { &bounds, 1 });
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer.id);
            });
            drawPass(passes.front(), framebufferBounds, areas);

            glBlendEquation(GL_FUNC_ADD);
            glDisable(primitiveRestart);
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDisable(GL_CULL_FACE);
            glUseProgram(0);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        clearBatches();
        addDamage(areas);
        uniforms.clear();
        numVertices = 0;
    }

    // Measures one frame at a time, because the result arrives later
    void beginTimer() override
    {
        if (!timerQuery && isTimerSupported())
            glGenQueries(1, &timerQuery);

        if (timerQuery && timerState == TimerState::Idle) {
            glBeginQuery(timeElapsed, timerQuery);
            timerState = TimerState::Active;
        }
    }

    void endTimer() override
    {
        if (timerState == TimerState::Active) {
            glEndQuery(timeElapsed);
            timerState = TimerState::Pending;
        }
    }

    std::optional<double> getTimerResult() override
    {
        GLuint available = GL_FALSE, nanoseconds = 0;
        if (timerState == TimerState::Pending)
            glGetQueryObjectuiv(timerQuery, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            return std::nullopt;

        glGetQueryObjectuiv(timerQuery, GL_QUERY_RESULT, &nanoseconds);
        timerState = TimerState::Idle;
        return nanoseconds / 1.0e6;
    }

private:
    struct Texture {
        juce::Image::PixelFormat format;
        int flags;
        GLuint texture = 0;
    };

    struct Framebuffer {
        GLuint id = 0, texture = 0, stencil = 0;
    };

    struct Shader {
        GLuint program = 0;
        GLint viewSize = -1, texture = -1, singleCall = -1, colour = -1;
    };

    struct Buffer {
        GLuint id = 0;
        size_t capacity = 0;

        // Only reallocates if the data doesn't fit in the current buffer
        void upload(GLenum const target, void const* data, size_t const size, size_t const sizeNeeded = 0)
        {
            glBindBuffer(target, id);
            if (auto const needed = std::max(size, sizeNeeded); needed > capacity) {
                glBufferData(target, needed, nullptr, GL_DYNAMIC_DRAW);
                capacity = needed;
            }
            glBufferSubData(target, 0, size, data);
        }
    };

    Shader createShader(juce::String const& source, std::string const& option, juce::String& error) const
    {
        auto const program = createProgram(source.toRawUTF8(), "#define CALLS_PER_BLOCK " + std::to_string(callsPerBlock) + "\n" + option, { "position", "tcoord", "call" }, error);
        if (!program)
            return {};

        glUniformBlockBinding(program, glGetUniformBlockIndex(program, "Calls"), 0);
        return {
            .program = program,
            .viewSize = glGetUniformLocation(program, "viewSize"),
            .texture = glGetUniformLocation(program, "tex"),
            .singleCall = glGetUniformLocation(program, "singleCall"),
            .colour = glGetUniformLocation(program, "solidColour")
        };
    }

    static GLuint createProgram(char const* source, std::string const& defines, std::initializer_list<char const*> attributes, juce::String& error)
    {
        auto const program = glCreateProgram();
        GLint success = GL_TRUE;
        GLchar log[1024] = "";

        for (auto const type : { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER }) {
            char const* sources[] = { glslVersion, defines.c_str(), type == GL_VERTEX_SHADER ? "#define VERTEX_SHADER\n" : "#define FRAGMENT_SHADER\n", source };
            auto const shader = glCreateShader(type);
            glShaderSource(shader, static_cast<GLsizei>(std::size(sources)), sources, nullptr);
            glCompileShader(shader);
            glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
            if (!success) {
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                error = juce::String::fromUTF8(log);
            }
            glAttachShader(program, shader);
            glDeleteShader(shader);
            if (!success)
                break;
        }

        if (success) {
            GLuint index = 0;
            for (auto const* attribute : attributes)
                glBindAttribLocation(program, index++, attribute);

            glLinkProgram(program);
            glGetProgramiv(program, GL_LINK_STATUS, &success);
            if (!success) {
                glGetProgramInfoLog(program, sizeof(log), nullptr, log);
                error = juce::String::fromUTF8(log);
            }
        }

        if (success)
            return program;

        glDeleteProgram(program);
        return 0;
    }

    static bool isTimerSupported()
    {
#if JUCE_OPENGL_ES
        return juce::OpenGLHelpers::isExtensionSupported("GL_EXT_disjoint_timer_query");
#else
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        return major > 3 || (major == 3 && minor >= 3) || juce::OpenGLHelpers::isExtensionSupported("GL_ARB_timer_query") || juce::OpenGLHelpers::isExtensionSupported("GL_EXT_timer_query");
#endif
    }

    static GLenum getFormat(juce::Image::PixelFormat const format)
    {
        return format == juce::Image::SingleChannel ? GLenum(GL_RED) : pixelFormat;
    }

    // The row length is in pixels
    static void setUnpackRowLength(int const alignment, int const rowLength)
    {
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    }

    static Texture createTexture(juce::Image::PixelFormat const format, int const width, int const height, int const flags, void const* data)
    {
        Texture texture { format, flags };
        glGenTextures(1, &texture.texture);
        glBindTexture(GL_TEXTURE_2D, texture.texture);
        setUnpackRowLength(4, 0);

        auto const internalFormat = format == juce::Image::SingleChannel ? GL_R8 : GL_RGBA8;
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, height, 0, getFormat(format), GL_UNSIGNED_BYTE, data);

        bool const mipmapped = flags & VZImageFlags::GenerateMipmaps;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmapped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        for (auto const direction : { GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T })
            glTexParameteri(GL_TEXTURE_2D, direction, flags & VZImageFlags::Repeat ? GLint(GL_REPEAT) : GL_CLAMP_TO_EDGE);
        if (mipmapped)
            glGenerateMipmap(GL_TEXTURE_2D);

        glBindTexture(GL_TEXTURE_2D, 0);
        return texture;
    }

    static void deleteFramebuffer(Framebuffer const& framebuffer)
    {
        glDeleteFramebuffers(1, &framebuffer.id);
        glDeleteRenderbuffers(1, &framebuffer.stencil);
        glDeleteTextures(1, &framebuffer.texture);
    }

    // Only EGL can tell us which frame is in the back buffer, JUCE 8 uses GLX
    static int getBufferAge()
    {
#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
        EGLint age = 0;
        if (eglQuerySurface(eglGetCurrentDisplay(), eglGetCurrentSurface(EGL_DRAW), EGL_BUFFER_AGE_EXT, &age))
            return age;
#endif
        return 0;
    }

    static void clear(juce::Colour const colour)
    {
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(colour.getFloatRed(), colour.getFloatGreen(), colour.getFloatBlue(), colour.getFloatAlpha());
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }

    // glClear() makes some tile-based GPUs load and store the whole framebuffer, even with a scissor
    void clearStencil(std::span<juce::Rectangle<int> const> const areas)
    {
        glEnable(GL_STENCIL_TEST);
        glStencilMask(0xff);
        glStencilFunc(GL_ALWAYS, 0, 0xff);
        glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

        glUseProgram(blitProgram);
        glBindTexture(GL_TEXTURE_2D, emptyTexture.texture);
        glBindVertexArray(blitVertexArray);
        for (auto const& area : areas) {
            setScissor(area);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }

        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_STENCIL_TEST);
    }

    Texture const* findImage(int const image) const
    {
        auto const it = textures.find(image);
        return it != textures.end() ? &it->second : nullptr;
    }

    uint32_t addVertices(std::span<VZVertex const> const newVertices) override
    {
        auto const first = numVertices;
        numVertices += static_cast<int>(newVertices.size());
        if (static_cast<size_t>(numVertices) > vertices.size()) {
            vertices.resize(numVertices * 2 + 4096);
            vertexCalls.resize(vertices.size());
        }

        std::memcpy(vertices.data() + first, newVertices.data(), newVertices.size_bytes());
        std::fill_n(vertexCalls.data() + first, newVertices.size(), static_cast<uint16_t>(uniforms.size() % callsPerBlock));
        return first;
    }

    std::pair<Uniforms&, int> addUniforms(Batch& batch) override
    {
        auto const call = static_cast<int>(uniforms.size());
        uniforms.emplace_back();

        batch.uniformBlock = call / callsPerBlock;
        return { uniforms.back(), call % callsPerBlock };
    }

    static std::pair<GLenum, GLenum> getBlendFactors(juce::BlendMode const mode)
    {
        switch (mode) {
        case juce::BlendMode::sourceOver:
            return { GL_ONE, GL_ONE_MINUS_SRC_ALPHA };
        case juce::BlendMode::destinationIn:
            return { GL_ZERO, GL_SRC_ALPHA };
        case juce::BlendMode::destinationOut:
            return { GL_ZERO, GL_ONE_MINUS_SRC_ALPHA };
        case juce::BlendMode::source:
        default:
            return { GL_ONE, GL_ZERO };
        }
    }

    void setScissor(juce::Rectangle<int> const area) override
    {
        glScissor(area.getX(), targetHeight - area.getBottom(), area.getWidth(), area.getHeight());
    }

    void drawPass(Pass const& pass, juce::Rectangle<int> const bounds, std::span<juce::Rectangle<int> const> const areas)
    {
        glViewport(0, 0, bounds.getWidth(), bounds.getHeight());
        for (auto const* shader : { &solidShader, &singleShader, &normalShader }) {
            glUseProgram(shader->program);
            glUniform1i(shader->texture, 0);
            glUniform2f(shader->viewSize, static_cast<float>(bounds.getWidth()) * getPixelWidth(), static_cast<float>(bounds.getHeight()) * getPixelHeight());
        }

        bound = {};
        targetHeight = bounds.getHeight();
        for (auto const& area : areas)
            drawBatches(pass, area);
        targetHeight = framebufferBounds.getHeight();
    }

    void bindLayerFramebuffer(GLuint const texture, juce::Rectangle<int> const bounds)
    {
        auto& target = layerFramebuffer;
        if (!target.id) {
            glGenFramebuffers(1, &target.id);
            glGenRenderbuffers(1, &target.stencil);
        }

        glBindFramebuffer(GL_FRAMEBUFFER, target.id);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        if (!layerStencilBounds.contains(bounds)) {
            layerStencilBounds = layerStencilBounds.getUnion(bounds);
            glBindRenderbuffer(GL_RENDERBUFFER, target.stencil);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, layerStencilBounds.getWidth(), layerStencilBounds.getHeight());
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, target.stencil);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
        }
    }

    void prepareToDraw(Batch const& batch) override
    {
        if (bound.blendMode != batch.blendMode) {
            bound.blendMode = batch.blendMode;
            auto const [source, destination] = getBlendFactors(batch.blendMode);
            glBlendFunc(source, destination);
            glBlendEquation(batch.blendMode == maximumBlendMode ? GL_MAX : GL_FUNC_ADD);

            // Without blending, the GPU can skip what is behind it
            if (batch.blendMode == juce::BlendMode::source)
                glDisable(GL_BLEND);
            else
                glEnable(GL_BLEND);
        }

        if (bound.uniformBlock != batch.uniformBlock) {
            bound.uniformBlock = batch.uniformBlock;
            auto const blockSize = callsPerBlock * sizeof(Uniforms);
            glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniformBuffer.id, batch.uniformBlock * blockSize, blockSize);
        }

        auto const program = (batch.solidColour ? solidShader : batch.singleCall >= 0 ? singleShader : normalShader).program;
        if (bound.program != program) {
            bound.program = program;
            glUseProgram(program);
        }

        if (bound.image != batch.image) {
            bound.image = batch.image;
            auto const* texture = findImage(batch.image);
            glBindTexture(GL_TEXTURE_2D, texture ? texture->texture : emptyTexture.texture);
        }
    }

    static void drawIndices(Batch const& batch, int const part = 0)
    {
        auto const offset = batch.offsets[part] * sizeof(uint32_t);
        glDrawElements(GL_TRIANGLE_STRIP, batch.offsets[part + 1] - batch.offsets[part], GL_UNSIGNED_INT, reinterpret_cast<void*>(offset));
    }

    void draw(Batch const& batch) override
    {
        if (auto const& colour = batch.solidColour)
            glUniform4f(solidShader.colour, colour->getFloatRed(), colour->getFloatGreen(), colour->getFloatBlue(), 1.0f);
        else if (batch.singleCall >= 0)
            glUniform1i(singleShader.singleCall, batch.singleCall);
        drawIndices(batch);
    }

    void drawStencilFills(Batch const& batch) override
    {
        // Count how many times the shapes go around every pixel, without drawing anything
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_ALWAYS, 0, 0xff);
        glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
        glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDisable(GL_CULL_FACE);
        drawIndices(batch, 0);
        glEnable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        // Draw the fringes, but only outside of the shapes
        GLuint const mask = batch.evenOdd ? 1 : 0xff;
        glStencilFunc(GL_EQUAL, 0, mask);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        drawIndices(batch, 1);

        // Fill the shapes, and set the stencil back to 0
        glStencilFunc(GL_NOTEQUAL, 0, mask);
        glStencilOp(GL_ZERO, GL_ZERO, GL_ZERO);
        drawIndices(batch, 2);

        glDisable(GL_STENCIL_TEST);
    }

    Shader normalShader, singleShader, solidShader;
    Buffer vertexBuffer, vertexCallBuffer, indexBuffer, uniformBuffer;
    GLuint vertexArray = 0;
    GLuint blitProgram = 0, blitVertexArray = 0, blitBuffer = 0;
    GLint screenFramebuffer = 0;
    int callsPerBlock = 0; // how many uniforms fit in a uniform block

    Framebuffer framebuffer, layerFramebuffer;
    juce::Rectangle<int> layerStencilBounds;
    int targetHeight = 0; // of what we're drawing to now
    float presentedCornerRadius = 0.0f;
    std::unordered_map<int, Texture> textures;
    Texture emptyTexture; // is bound when a batch doesn't have an image, not all platforms allow a sampler without a texture

    GLuint timerQuery = 0;
    enum class TimerState { Idle, Active, Pending } timerState = TimerState::Idle;

    // The frame we're currently drawing
    std::vector<VZVertex> vertices;
    std::vector<uint16_t> vertexCalls; // for every vertex, the index of its uniforms within the block
    std::vector<uint32_t> arrangedIndices; // in the order of the batches
    std::vector<Uniforms> uniforms;
    int numVertices = 0;

    struct {
        std::optional<juce::BlendMode> blendMode;
        int uniformBlock = -1;
        int image = -1;
        GLuint program = 0;
    } bound;
};

class GLContext final : public VZBackendContext
    , private juce::OpenGLRenderer
    , private juce::Timer
    , private juce::AsyncUpdater {
public:
    GLContext(juce::Component& c, Callbacks& cb)
        : component(c)
        , callbacks(cb)
        , vblank(&c, [this](double) {
            hasDrawnThisRefresh = false;
            if (renderRequested) {
                // The other vblank callbacks and the repaints they cause go first, so that they end up in this frame
                numUpdatesToWait = 1;
                triggerAsyncUpdate();
            }
        })
    {
        context.setRenderer(this);
        context.setComponentPaintingEnabled(false);
        context.setPixelFormat(juce::OpenGLPixelFormat(8, 8, 0, 0));
#if !JUCE_OPENGL_ES && JUCE_MAJOR_VERSION >= 9
        context.setPreferredProfile(juce::OpenGLProfile::core);
        context.setPreferredVersion(juce::OpenGLVersion(3, 2));
#elif !JUCE_OPENGL_ES
        context.setOpenGLVersionRequired(juce::OpenGLContext::openGL3_2);
#endif
        context.attachTo(component);
        startTimer(100);
    }

    ~GLContext() override
    {
        cancelPendingUpdate();
        context.detach();
    }

    // Draws at most once for every vblank, because JUCE would also draw the frames that the screen can't show
    void triggerRender(bool const immediately) override
    {
        JUCE_ASSERT_MESSAGE_THREAD;

        renderRequested = true;
        if (immediately)
            hasDrawnThisRefresh = false;
        renderIfPossible();
    }

    float getScale() override { return scale; }

    void setVsyncEnabled(bool const shouldBeEnabled) override { swapInterval = shouldBeEnabled ? 1 : 0; }

private:
    void renderIfPossible()
    {
        if (renderRequested && !hasDrawnThisRefresh) {
            renderRequested = false;
            hasDrawnThisRefresh = true;
            context.triggerRepaint();
        }
    }

    void handleAsyncUpdate() override
    {
        if (numUpdatesToWait-- > 0)
            triggerAsyncUpdate();
        else
            renderIfPossible();
    }

    // JUCE doesn't tell us if it can't create a context
    void timerCallback() override
    {
        constexpr int maxChecks = 50;
        if (isCreated) {
            stopTimer();
        } else if (component.isShowing() && (!context.isAttached() || ++numChecks == maxChecks)) {
            stopTimer();
            callbacks.contextCreated(nullptr);
        }
    }

    void newOpenGLContextCreated() override
    {
        isCreated = true;
        callbacks.contextCreated(createBackend());
    }

    void renderOpenGL() override
    {
        if (auto const interval = swapInterval.load(); context.getSwapInterval() != interval)
            context.setSwapInterval(interval);

        // JUCE only updates this right before it calls us
        if (auto const newScale = static_cast<float>(context.getRenderingScale()); newScale > 0.0f)
            scale = newScale;

        // JUCE swaps the buffers after every call, so there always has to be something in them
        callbacks.renderFrame(scale, true);
    }

    void openGLContextClosing() override { callbacks.contextClosing(); }

    static bool isVersionSupported()
    {
        // These stay 0 on versions before 3.0
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        return major > 3 || (major == 3 && minor >= requiredMinorVersion);
    }

    static std::unique_ptr<VZBackend> createBackend()
    {
        if (!isVersionSupported())
            return nullptr;

        auto backend = std::make_unique<GLBackend>();
        return backend->isValid() ? std::move(backend) : nullptr;
    }

    juce::Component& component;
    Callbacks& callbacks;
    juce::OpenGLContext context;
    std::atomic<float> scale = 0.0f;
    std::atomic<bool> isCreated = false;
    std::atomic<int> swapInterval = 0;
    int numChecks = 0;

    // Only for the message thread. If the render thread cleared the request, it could be the one for the next frame
    bool renderRequested = false;
    bool hasDrawnThisRefresh = false;
    int numUpdatesToWait = 0;

    juce::VBlankAttachment vblank;
};

std::unique_ptr<VZBackendContext> VZBackend::createGLContext(juce::Component& component, VZBackendContext::Callbacks& callbacks)
{
    return std::make_unique<GLContext>(component, callbacks);
}
