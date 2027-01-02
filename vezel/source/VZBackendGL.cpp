/*
 // Copyright (c) 2026 Timothy Schoen
 // Based on NanoVG, see "THIRD_PARTY_LICENSES.txt"
 // For information on usage and redistribution, and for a DISCLAIMER OF ALL
 // WARRANTIES, see the file, "LICENSE.txt," in this distribution.
 */

#if JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED
using namespace juce::gl;
#elif defined(VEZEL_GL_HEADER)
#    include VEZEL_GL_HEADER
#elif defined(__APPLE__)
#    define GL_SILENCE_DEPRECATION
#    include <OpenGL/gl3.h>
#elif VEZEL_GLES
#    include <GLES3/gl3.h>
#    include <GLES2/gl2ext.h>
#else
#    define GL_GLEXT_PROTOTYPES
#    include <GL/glcorearb.h>
#endif

#if (JUCE_LINUX || JUCE_BSD) && JUCE_MAJOR_VERSION >= 9
#    define EGL_NO_X11
#    include <EGL/egl.h>
#    include <EGL/eglext.h>
#endif

#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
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

static constexpr GLenum completionStatus = 0x91b1; // GL_COMPLETION_STATUS_KHR, which not all headers have
#if !VEZEL_GLES
static constexpr auto glslVersion = "#version 150 core\n";
static constexpr GLint requiredMinorVersion = 2;
static constexpr GLenum pixelFormat = GL_BGRA;
static constexpr GLenum timeElapsed = GL_TIME_ELAPSED;
#else
static constexpr auto glslVersion = "#version 300 es\n";
static constexpr GLint requiredMinorVersion = 0;
static constexpr GLenum pixelFormat = GL_RGBA; // doesn't always support BGRA, so we swap red and blue ourselves
static constexpr GLenum timeElapsed = GL_TIME_ELAPSED_EXT;
#endif

class GLBackend final : public VZBackend {
public:
    explicit GLBackend(bool const canUseBufferTexture = true)
    {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &screenFramebuffer);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxImageSize);
        limitPointCapacity(maxImageSize * pointsPerRow);

#if !VEZEL_GLES
        // Some drivers only support small ones
        GLint maxBufferTextureSize = 0;
        glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxBufferTextureSize);
        if (canUseBufferTexture && maxBufferTextureSize >= maxPointCapacity)
            pointTarget = GL_TEXTURE_BUFFER;
#else
        static_cast<void>(canUseBufferTexture); // needs a newer version than ES 3.0
#endif

        // Whole multiples of 16 satisfy any GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT
        GLint maxBlockSize = 16384;
        glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &maxBlockSize);
        callsPerBlock = std::min(maxBlockSize, 65536) / static_cast<int>(sizeof(Uniforms)) & ~15;

        startShader(PathShader);
        startShader(OpaqueShader);
        blitProgram = startProgram(blitShaderSource, {});
        if (auto const error = finishShader(PathShader) + finishShader(OpaqueShader) + getError(blitProgram); !error.empty()) {
            writeToLog("Vezel: failed to compile OpenGL shaders: " + error);
            return;
        }

        // Only has indices, the shader finds everything else
        glGenBuffers(1, &uniformBuffer.id);
        glGenBuffers(1, &indexBuffer);
        glGenVertexArrays(1, &vertexArray);
        glBindVertexArray(vertexArray);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        auto const indices = getIndices();
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(uint16_t)), indices.data(), GL_STATIC_DRAW);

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
        emptyTexture = createTexture(VZPixelFormat::ARGB, 1, 1, 0, &transparent);
        canCompileInBackground = startCompilerThreads();
    }

    ~GLBackend() override
    {
        for (auto const& shader : builtInShaders)
            glDeleteProgram(shader.program);
        for (auto const& [source, shader] : customShaders)
            glDeleteProgram(shader.program);
        for (auto const program : newPrograms)
            glDeleteProgram(program);
        glDeleteProgram(blitProgram);
        for (auto const buffer : { indexBuffer, uniformBuffer.id, blitBuffer, pointBuffer })
            glDeleteBuffers(1, &buffer);
        for (auto const array : { vertexArray, blitVertexArray })
            glDeleteVertexArrays(1, &array);
        for (auto const& [id, texture] : textures)
            glDeleteTextures(1, &texture.texture);
        glDeleteTextures(1, &emptyTexture.texture);
        glDeleteTextures(1, &pointTexture);
        glDeleteQueries(1, &timerQuery);
        deleteFramebuffer(framebuffer);
        glDeleteFramebuffers(1, &layerFramebuffer);
        glDeleteRenderbuffers(1, &depthBuffer);
    }

    bool isValid() const
    {
        return emptyTexture.texture != 0;
    }

    // For tests and benchmarks, so they don't depend on when the driver is ready
    void finishShaders()
    {
        for (int i = 0; i < NumShaders; i++) {
            auto const type = static_cast<ShaderType>(i);
            if (needsShader(type))
                startShader(type);
            if (newPrograms[type])
                addShader(type);
        }
    }

    void createImage(int const image, VZPixelFormat const format, int const width, int const height, int const flags, void const* data) override
    {
        auto const& texture = textures[image] = createTexture(format, width, height, flags, data);
        if (pixelFormat == GL_RGBA && format == VZPixelFormat::ARGB && !(flags & VZImageFlags::RenderTarget)) {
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
        setUnpackRowLength(1, texture->format == VZPixelFormat::SingleChannel ? bytesPerRow : bytesPerRow / 4);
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
    VZRectangle<int> getWindowBounds() const override
    {
        GLint viewport[4] {};
        glGetIntegerv(GL_VIEWPORT, viewport);
        return { viewport[2], viewport[3] };
    }

    bool createFramebuffer(int const width, int const height) override
    {
        Framebuffer newFramebuffer { .texture = createTexture(VZPixelFormat::ARGB, width, height, 0, nullptr).texture };
        glGenFramebuffers(1, &newFramebuffer.id);
        glBindFramebuffer(GL_FRAMEBUFFER, newFramebuffer.id);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, newFramebuffer.texture, 0);
        auto const complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);

        if (complete) {
            std::swap(framebuffer, newFramebuffer);
            framebufferBounds = { width, height };
        }

        // This is the old one now, unless something went wrong
        deleteFramebuffer(newFramebuffer);
        return complete;
    }

    void present(int const width, int const height, float const cornerRadius, VZColour const background) override
    {
        glBindFramebuffer(GL_FRAMEBUFFER, screenFramebuffer);
        glViewport(0, 0, width, height);
        if (!framebuffer.id) {
            clear(background);
            return;
        }

        if (std::exchange(presentedCornerRadius, cornerRadius) != cornerRadius)
            addDamage({ &framebufferBounds, 1 });

        bool const sameSize = framebufferBounds == VZRectangle<int>(width, height);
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
                clear(VZColours::transparentBlack); // so the GPU doesn't have to load the old frame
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
            clear(VZColours::transparentBlack);
    }

    void endFrame(std::span<VZRectangle<int> const> const areas) override
    {
        if (!isEmpty()) {
            glEnable(GL_SCISSOR_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_DEPTH_TEST);
            glDepthFunc(GL_LEQUAL);
            glDepthMask(GL_TRUE);
            glDisable(GL_STENCIL_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glActiveTexture(GL_TEXTURE0);

            // The bound range always spans a whole uniform block, so the buffer has to as well
            auto const blockSize = callsPerBlock * sizeof(Uniforms);
            auto const numBlocks = (uniforms.size() + callsPerBlock - 1) / callsPerBlock;
            uniformBuffer.upload(GL_UNIFORM_BUFFER, uniforms.data(), uniforms.size() * sizeof(Uniforms), numBlocks * blockSize);

            arrange(areas);
            updateShaders();
            uploadPointTexture();
            glBindVertexArray(vertexArray);

            drawLayers([&](Pass const& pass, bool const shouldClear) {
                VZRectangle<int> const bounds(pass.width, pass.height);
                bindLayerFramebuffer(findImage(pass.image)->texture);
                if (shouldClear)
                    clear(VZColours::transparentBlack);
                glEnable(GL_SCISSOR_TEST);
                drawPass(pass, bounds, { &bounds, 1 });
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer.id);
            });
            if (auto const background = passes.front().background) {
                clear(*background);
                glEnable(GL_SCISSOR_TEST);
            }
            drawPass(passes.front(), framebufferBounds, areas);

            glBlendEquation(GL_FUNC_ADD);
            glBindVertexArray(0);
            glUseProgram(0);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(pointTarget, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        clearBatches();
        addDamage(areas);
        uniforms.clear();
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
        VZPixelFormat format;
        int flags;
        GLuint texture = 0;
    };

    struct Framebuffer {
        GLuint id = 0, texture = 0;
    };

    struct Shader {
        GLuint program = 0;
        bool hasFailed = false;
        GLint view = -1, texture = -1, singleCall = -1, colour = -1, points = -1, firstChunk = -1, firstArea = -1, secondTexture = -1, effectValues = -1;
    };

    struct Buffer {
        GLuint id = 0;
        size_t capacity = 0;

        // Only reallocates if it's larger than the current buffer
        void upload(GLenum const target, void const* data, size_t const size, size_t const sizeNeeded)
        {
            glBindBuffer(target, id);
            if (sizeNeeded > capacity) {
                glBufferData(target, sizeNeeded, nullptr, GL_DYNAMIC_DRAW);
                capacity = sizeNeeded;
            }
            glBufferSubData(target, 0, size, data);
        }
    };

    enum ShaderType { PathShader, OpaqueShader, NormalShader, SingleShader, SolidShader, SimpleShader, SimplePathShader, SimpleSingleShader, EffectShader, NumShaders };

    void startShader(ShaderType const type)
    {
        static constexpr char const* options[] = { "#define PATHS\n", "#define OPAQUE_AREAS\n", "", "#define SINGLE_CALL\n", "#define SOLID_COLOUR\n", "#define SIMPLE\n", "#define SIMPLE\n#define PATHS\n", "#define SIMPLE\n#define SINGLE_CALL\n", "#define EFFECTS\n" };
        newPrograms[type] = startProgram(getShaderSource(), getOptions() + options[type]);
    }

    std::string getOptions() const
    {
        return "#define CALLS_PER_BLOCK " + std::to_string(callsPerBlock) + "\n#define POINTS_PER_ROW " + std::to_string(pointsPerRow) + "\n" + (pointTarget != GL_TEXTURE_2D ? "#define POINT_BUFFER\n" : "") + getDriverOptions();
    }

    std::string finishShader(ShaderType const type)
    {
        return finishShader(builtInShaders[type], std::exchange(newPrograms[type], 0));
    }

    // Waits for the driver if it isn't ready, and returns what's wrong with the shader
    static std::string finishShader(Shader& shader, GLuint const program)
    {
        if (auto const error = getError(program); !error.empty()) {
            glDeleteProgram(program);
            shader.hasFailed = true; // so it doesn't try again in every frame
            return error;
        }

        if (auto const block = glGetUniformBlockIndex(program, "Calls"); block != GL_INVALID_INDEX)
            glUniformBlockBinding(program, block, 0);
        shader = {
            .program = program,
            .view = glGetUniformLocation(program, "view"),
            .texture = glGetUniformLocation(program, "tex"),
            .singleCall = glGetUniformLocation(program, "singleCall"),
            .colour = glGetUniformLocation(program, "solidColour"),
            .points = glGetUniformLocation(program, "points"),
            .firstChunk = glGetUniformLocation(program, "firstChunk"),
            .firstArea = glGetUniformLocation(program, "firstArea"),
            .secondTexture = glGetUniformLocation(program, "tex2"),
            .effectValues = glGetUniformLocation(program, "values")
        };
        return {};
    }

    static char const* getDriverOptions()
    {
        if (std::string_view(reinterpret_cast<char const*>(glGetString(GL_VENDOR))).starts_with("Intel")) {
#ifdef __APPLE__
            // For every number in an array of structs, the driver of the Iris 6100 returns the first one of its vec4
            return "#extension GL_ARB_shader_bit_encoding : require\n#define VECTOR_CALLS\n#define FLAT_CALLS\n";
#else
            return "#define FLAT_CALLS\n"; // two to four times as fast on the HD 4400
#endif
        }
        return "";
    }

    static GLuint startProgram(std::string const& source, std::string const& defines)
    {
        auto const program = glCreateProgram();
        for (auto const type : { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER }) {
            char const* sources[] = { glslVersion, defines.c_str(), type == GL_VERTEX_SHADER ? "#define VERTEX_SHADER\n" : "#define FRAGMENT_SHADER\n", source.c_str() };
            auto const shader = glCreateShader(type);
            glShaderSource(shader, static_cast<GLsizei>(std::size(sources)), sources, nullptr);
            glCompileShader(shader);
            glAttachShader(program, shader);
            glDeleteShader(shader);
        }

        glBindAttribLocation(program, 0, "position"); // only blitShaderSource has one
        glLinkProgram(program);
        return program;
    }

    static std::string getError(GLuint const program)
    {
        GLint success = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &success);
        if (success)
            return {};

        GLchar log[1024] = "";
        GLuint shaders[2] {};
        GLsizei numShaders = 0;
        glGetAttachedShaders(program, 2, &numShaders, shaders);
        for (auto const shader : std::span(shaders, static_cast<size_t>(numShaders))) {
            glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
            if (!success) {
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                return *log ? log : "unknown error";
            }
        }
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        return *log ? log : "unknown error";
    }

    // Mesa has this extension too, but a window still has to wait there
    static bool startCompilerThreads()
    {
#if JUCE_WINDOWS
        using Function = void(KHRONOS_APIENTRY*)(GLuint);
        auto const setMaxThreads = reinterpret_cast<Function>(juce::OpenGLHelpers::getExtensionFunction("glMaxShaderCompilerThreadsKHR"));
        if (setMaxThreads && hasExtension("GL_KHR_parallel_shader_compile")) {
            setMaxThreads(0xffffffff); // without this, NVIDIA's driver waits for all shaders if you ask whether one is ready
            return true;
        }
#endif
        return false;
    }

    static bool hasExtension(std::string_view const name)
    {
        GLint num = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &num);
        for (GLint i = 0; i < num; i++)
            if (name == reinterpret_cast<char const*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))))
                return true;
        return false;
    }

    static bool isTimerSupported()
    {
#if VEZEL_GLES
        return hasExtension("GL_EXT_disjoint_timer_query");
#else
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        return major > 3 || (major == 3 && minor >= 3) || hasExtension("GL_ARB_timer_query") || hasExtension("GL_EXT_timer_query");
#endif
    }

    static GLenum getFormat(VZPixelFormat const format)
    {
        return format == VZPixelFormat::SingleChannel ? GLenum(GL_RED) : pixelFormat;
    }

    // The row length is in pixels
    static void setUnpackRowLength(int const alignment, int const rowLength)
    {
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    }

    static Texture createTexture(VZPixelFormat const format, int const width, int const height, int const flags, void const* data)
    {
        Texture texture { format, flags };
        glGenTextures(1, &texture.texture);
        glBindTexture(GL_TEXTURE_2D, texture.texture);
        setUnpackRowLength(4, 0);

        GLint const internalFormat = format == VZPixelFormat::SingleChannel ? GLint(GL_R8) : GLint(GL_RGBA8);
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, width, height, 0, getFormat(format), GL_UNSIGNED_BYTE, data);

        bool const mipmapped = flags & VZImageFlags::GenerateMipmaps;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmapped ? GLint(GL_LINEAR_MIPMAP_LINEAR) : GLint(GL_LINEAR));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        for (auto const direction : { GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T })
            glTexParameteri(GL_TEXTURE_2D, direction, flags & VZImageFlags::Repeat ? GLint(GL_REPEAT) : GLint(GL_CLAMP_TO_EDGE));
        if (mipmapped)
            glGenerateMipmap(GL_TEXTURE_2D);

        glBindTexture(GL_TEXTURE_2D, 0);
        return texture;
    }

    // A shader can only read textures here, not buffers
    void resizePoints(int const capacity) override
    {
        std::vector<VZPathPoint> newPoints(static_cast<size_t>(capacity));
        movePoints(newPoints.data(), capacity);
        pointCopy = std::move(newPoints);
    }

    // Only the new points
    void uploadPointTexture()
    {
        glActiveTexture(GL_TEXTURE1);
        if (!pointTexture) {
            glGenTextures(1, &pointTexture);
            glBindTexture(pointTarget, pointTexture);
            if (pointTarget != GL_TEXTURE_2D)
                glGenBuffers(1, &pointBuffer);
            else
                for (auto const filter : { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER })
                    glTexParameteri(GL_TEXTURE_2D, filter, GL_NEAREST);
        }

        glBindTexture(pointTarget, pointTexture);
#if !VEZEL_GLES
        if (pointTarget == GL_TEXTURE_BUFFER)
            uploadToBufferTexture();
        else
#endif
            uploadToTexture();
        glActiveTexture(GL_TEXTURE0);
    }

#if !VEZEL_GLES
    void uploadToBufferTexture()
    {
        constexpr auto pointSize = static_cast<GLsizeiptr>(sizeof(VZPathPoint));
        glBindBuffer(GL_TEXTURE_BUFFER, pointBuffer);
        if (std::exchange(textureCapacity, pointCapacity) != pointCapacity) {
            glBufferData(GL_TEXTURE_BUFFER, pointCapacity * pointSize, nullptr, GL_DYNAMIC_DRAW);
            glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, pointBuffer);
        }
        uploadPoints([this](int const first, int const n) { glBufferSubData(GL_TEXTURE_BUFFER, first * pointSize, n * pointSize, pointCopy.data() + first); });
        glBindBuffer(GL_TEXTURE_BUFFER, 0);
    }
#endif

    void uploadToTexture()
    {
        setUnpackRowLength(4, 0);
        if (std::exchange(textureCapacity, pointCapacity) != pointCapacity)
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, pointsPerRow, pointCapacity / pointsPerRow, 0, GL_RGBA, GL_FLOAT, nullptr);

        uploadPoints([this](int first, int n) {
            while (n > 0) {
                // A part of a row, or as many whole ones as possible
                auto const x = first % pointsPerRow, rows = x == 0 ? std::max(1, n / pointsPerRow) : 1;
                auto const width = std::min(n, pointsPerRow - x);
                glTexSubImage2D(GL_TEXTURE_2D, 0, x, first / pointsPerRow, width, rows, GL_RGBA, GL_FLOAT, pointCopy.data() + first);
                first += width * rows;
                n -= width * rows;
            }
        });
    }

    static void deleteFramebuffer(Framebuffer const& framebuffer)
    {
        glDeleteFramebuffers(1, &framebuffer.id);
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

    static void clear(VZColour const colour)
    {
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(colour.getFloatRed(), colour.getFloatGreen(), colour.getFloatBlue(), colour.getFloatAlpha());
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }

    Texture const* findImage(int const image) const
    {
        auto const it = textures.find(image);
        return it != textures.end() ? &it->second : nullptr;
    }

    std::pair<Uniforms&, int> addUniforms(Batch& batch) override
    {
        auto const call = static_cast<int>(uniforms.size());
        uniforms.emplace_back();

        batch.uniformBlock = call / callsPerBlock;
        return { uniforms.back(), call % callsPerBlock };
    }

    static std::pair<GLenum, GLenum> getBlendFactors(VZBlendMode const mode)
    {
        switch (mode) {
        case VZBlendMode::sourceOver:
            return { GL_ONE, GL_ONE_MINUS_SRC_ALPHA };
        case VZBlendMode::destinationIn:
            return { GL_ZERO, GL_SRC_ALPHA };
        case VZBlendMode::destinationOut:
            return { GL_ZERO, GL_ONE_MINUS_SRC_ALPHA };
        case VZBlendMode::source:
        default:
            return { GL_ONE, GL_ZERO };
        }
    }

    void setScissor(VZRectangle<int> const area) override
    {
        glScissor(area.getX(), targetHeight - area.getBottom(), area.getWidth(), area.getHeight());
    }

    void drawPass(Pass const& pass, VZRectangle<int> const bounds, std::span<VZRectangle<int> const> const areas)
    {
        auto const width = static_cast<float>(bounds.getWidth()), height = static_cast<float>(bounds.getHeight());
        glViewport(0, 0, bounds.getWidth(), bounds.getHeight());
        auto const prepare = [&](Shader const& shader) {
            if (shader.program)
                useShader(shader, width * getPixelWidth(), height * getPixelHeight(), 1.0f / width, 1.0f / height);
        };
        for (auto const& shader : builtInShaders)
            prepare(shader);
        for (auto const& [source, shader] : customShaders)
            prepare(shader);

        if (pass.usesDepth)
            startDepthTest(bounds.getWidth(), bounds.getHeight());

        bound = {};
        targetHeight = bounds.getHeight();
        for (auto const& area : areas)
            drawBatches(pass, area);
        targetHeight = framebufferBounds.getHeight();

        // drawOpaque() also turns off depth writes without a depth buffer. The next clear needs them on
        if (pass.numOpaque > 0)
            glDepthMask(GL_TRUE);
        if (pass.usesDepth) {
            glDisable(GL_DEPTH_TEST);
#if VEZEL_GLES
            constexpr GLenum attachment = GL_DEPTH_ATTACHMENT;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment); // so mobile GPUs don't have to save it
#endif
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        }
    }

    void startDepthTest(int const width, int const height)
    {
        if (!depthBuffer)
            glGenRenderbuffers(1, &depthBuffer);
        if (depthSize.x < width || depthSize.y < height) {
            depthSize = { std::max(depthSize.x, width), std::max(depthSize.y, height) };
            glBindRenderbuffer(GL_RENDERBUFFER, depthBuffer);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, depthSize.x, depthSize.y);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
        }
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthBuffer);
        glDisable(GL_SCISSOR_TEST);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glEnable(GL_DEPTH_TEST);
    }

    void bindLayerFramebuffer(GLuint const texture)
    {
        if (!layerFramebuffer)
            glGenFramebuffers(1, &layerFramebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, layerFramebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    }

    void prepareToDraw(Batch const& batch) override
    {
        if (bound.blendMode != batch.blendMode) {
            bound.blendMode = batch.blendMode;
            auto const [source, destination] = getBlendFactors(batch.blendMode);
            glBlendFunc(source, destination);
            glBlendEquation(batch.blendMode == VZBlendMode::maximum ? GLenum(GL_MAX) : GLenum(GL_FUNC_ADD));

            // Without blending, the GPU can skip what is behind it
            if (batch.blendMode == VZBlendMode::source)
                glDisable(GL_BLEND);
            else
                glEnable(GL_BLEND);
        }

        if (bound.uniformBlock != batch.uniformBlock) {
            bound.uniformBlock = batch.uniformBlock;
            auto const blockSize = callsPerBlock * sizeof(Uniforms);
            glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniformBuffer.id, batch.uniformBlock * blockSize, blockSize);
        }

        auto const& shader = getShader(batch);
        if (bound.program != shader.program) {
            bound.program = shader.program;
            glUseProgram(shader.program);
        }

        if (bound.image != batch.image) {
            bound.image = batch.image;
            auto const* texture = findImage(batch.image);
            glBindTexture(GL_TEXTURE_2D, texture ? texture->texture : emptyTexture.texture);
        }
    }

    void drawOpaque(int const firstPoint, int const numAreas) override
    {
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glUseProgram(builtInShaders[OpaqueShader].program);
        glUniform1i(builtInShaders[OpaqueShader].firstArea, firstPoint);
        glDrawElements(GL_TRIANGLES, numAreas * 6, GL_UNSIGNED_SHORT, reinterpret_cast<void*>(getFirstIndex({ .chunkSize = maxChunkSize }) * sizeof(uint16_t)));
        glDepthMask(GL_FALSE); // everything after this only gets tested
        bound.blendMode.reset();
        bound.program = 0;
    }

    static void useShader(Shader const& shader, float const width, float const height, float const pixelWidth, float const pixelHeight)
    {
        glUseProgram(shader.program);
        glUniform1i(shader.texture, 0);
        glUniform1i(shader.points, 1);
        glUniform1i(shader.secondTexture, 2);
        glUniform4f(shader.view, width, height, pixelWidth, pixelHeight);
    }

    // The fastest shader that can draw this
    static ShaderType getBestShader(Batch const& batch)
    {
        if (batch.effect >= 0)
            return EffectShader;
        if (batch.solidColour)
            return SolidShader;
        if (batch.singleCall >= 0)
            return batch.isSimple ? SimpleSingleShader : SingleShader;
        if (batch.hasPaths)
            return batch.isSimple ? SimplePathShader : PathShader;
        return batch.isSimple ? SimpleShader : NormalShader;
    }

    // The shader for paths can draw everything except effects and custom shaders, so that's the only built-in one a window has to wait for.
    // Every one of them can take half a second, or much longer on a Raspberry Pi. So the others get made one at a time, in the background if
    // the driver can do that. Otherwise never in the first frame, or together with one that we have to wait for
    void updateShaders()
    {
        for (int type = 0; type < NumShaders; type++) {
            GLint isReady = GL_FALSE;
            if (newPrograms[type])
                glGetProgramiv(newPrograms[type], completionStatus, &isReady);
            if (isReady)
                addShader(static_cast<ShaderType>(type));
        }

        bool isBusy = (std::exchange(isFirstFrame, false) && !canCompileInBackground) || std::ranges::any_of(newPrograms, [](GLuint const program) { return program != 0; });
        for (auto const& pass : passes) {
            for (auto const& batch : pass.batches) {
                if (batch.shader && !customShaders.contains(batch.shader)) {
                    addCustomShader(batch.shader);
                    isBusy = true;
                } else if (batch.effect >= 0 && needsShader(EffectShader)) {
                    startShader(EffectShader);
                    addShader(EffectShader);
                    isBusy = true;
                }
            }
        }
        for (auto const& pass : passes) {
            for (auto const& batch : pass.batches) {
                auto const type = getBestShader(batch);
                if (isBusy || batch.shader || !needsShader(type))
                    continue;
                startShader(type);
                if (!canCompileInBackground)
                    addShader(type);
                isBusy = true;
            }
        }
    }

    void addCustomShader(std::shared_ptr<VZShader::Source const> const& source)
    {
        std::erase_if(customShaders, [](auto const& item) {
            auto const isUnused = item.first.expired();
            if (isUnused)
                glDeleteProgram(item.second.program);
            return isUnused;
        });
        auto const* const firstLine = VEZEL_GLES ? "#line 1\n" : "#line 0\n"; // old versions of GLSL count from the next line
        auto const program = startProgram(getShaderSource(source->name, firstLine + source->openGL.text + "\n"), getOptions());
        if (auto const error = finishShader(customShaders[source], program); !error.empty())
            addBrokenShader(*source, error);
    }

    VZShader::Source::Code const* getCode(VZShader::Source const& shader) const override
    {
        return &shader.openGL;
    }

    bool needsShader(ShaderType const type) const
    {
        return !builtInShaders[type].program && !builtInShaders[type].hasFailed && !newPrograms[type];
    }

    void addShader(ShaderType const type)
    {
        if (auto const error = finishShader(type); !error.empty())
            writeToLog("Vezel: failed to compile an OpenGL shader: " + error);
    }

    Shader const& getShader(Batch const& batch) const
    {
        if (batch.shader)
            return customShaders.find(batch.shader)->second;
        auto const& best = builtInShaders[getBestShader(batch)];
        return best.program || batch.effect >= 0 ? best : builtInShaders[PathShader];
    }

    void draw(Batch const& batch) override
    {
        auto const& shader = getShader(batch);
        if (!shader.program)
            return;

        if (auto const& colour = batch.solidColour) {
            glUniform4fv(shader.colour, 1, getPremultiplied(*colour).data());
        } else if (batch.effect >= 0) {
            auto const& effect = effects[batch.effect];
            auto const* secondImage = findImage(effect.secondImage);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, secondImage ? secondImage->texture : emptyTexture.texture);
            glActiveTexture(GL_TEXTURE0);
            glUniform4fv(shader.effectValues, static_cast<GLsizei>(effect.numValues), &effect.values[0].x);
        } else if (batch.singleCall >= 0) {
            glUniform1i(shader.singleCall, batch.singleCall);
        }

        for (int i = 0; i < batch.numChunks; i += chunksPerDraw) {
            auto const numIndices = std::min(batch.numChunks - i, chunksPerDraw) * batch.chunkSize * 6;
            auto* const indices = reinterpret_cast<void*>(getFirstIndex(batch) * sizeof(uint16_t));
#if VEZEL_GLES
            glUniform1i(shader.firstChunk, batch.firstChunk + i);
            glDrawElements(GL_TRIANGLES, numIndices, GL_UNSIGNED_SHORT, indices);
#else
            // Faster than a uniform that changes in every batch
            glDrawElementsBaseVertex(GL_TRIANGLES, numIndices, GL_UNSIGNED_SHORT, indices, (batch.firstChunk + i) * maxChunkSize * 4);
#endif
        }
    }

    static constexpr int pointsPerRow = 2048; // every GPU supports textures that are this wide

    std::array<Shader, NumShaders> builtInShaders; // the simple ones can only draw colours, layers and tiles
    std::array<GLuint, NumShaders> newPrograms {}; // that the driver is still compiling
    std::map<std::weak_ptr<VZShader::Source const>, Shader, std::owner_less<>> customShaders;
    bool canCompileInBackground = false;
    bool isFirstFrame = true;
    Buffer uniformBuffer;
    GLuint vertexArray = 0, indexBuffer = 0;
    GLenum pointTarget = GL_TEXTURE_2D; // or GL_TEXTURE_BUFFER, then the texture reads from pointBuffer
    GLuint pointTexture = 0, pointBuffer = 0;
    int textureCapacity = 0;
    std::vector<VZPathPoint> pointCopy; // what is in the texture
    GLuint blitProgram = 0, blitVertexArray = 0, blitBuffer = 0;
    GLint screenFramebuffer = 0;
    int callsPerBlock = 0; // how many uniforms fit in a uniform block

    Framebuffer framebuffer;
    GLuint layerFramebuffer = 0; // its texture is that of the layers that get drawn now
    GLuint depthBuffer = 0;
    VZPoint<int> depthSize; // can be larger than what we're drawing to
    int targetHeight = 0; // of what we're drawing to now
    float presentedCornerRadius = 0.0f;
    std::unordered_map<int, Texture> textures;
    Texture emptyTexture; // is bound when a batch doesn't have an image, not all platforms allow a sampler without a texture

    GLuint timerQuery = 0;
    enum class TimerState { Idle, Active, Pending } timerState = TimerState::Idle;

    // The frame we're currently drawing
    std::vector<Uniforms> uniforms;

    struct {
        std::optional<VZBlendMode> blendMode;
        int uniformBlock = -1;
        int image = -1;
        GLuint program = 0;
    } bound;
};
