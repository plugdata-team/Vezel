// Draws the demo without JUCE, in a window from GLFW with OpenGL. Press S to save an SVG image
#include <vezel/vezel.h>

#include <cstdio>
#include <fstream>

#include "demo.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

static bool shouldSave = false;

static void keyPressed(GLFWwindow* window, int const key, int, int const action, int)
{
    if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS)
        glfwSetWindowShouldClose(window, GLFW_TRUE);
    if (key == GLFW_KEY_S && action == GLFW_PRESS)
        shouldSave = true;
}

int main()
{
    if (!glfwInit())
        return 1;

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    auto* window = glfwCreateWindow(1040, 680, "Vezel", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwSetKeyCallback(window, keyPressed);
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    auto context = VZContext::createGL();
    if (!context) {
        std::fprintf(stderr, "Vezel needs OpenGL 3.2\n");
        glfwTerminate();
        return 1;
    }
    Demo demo({ VZTypeface::createFromFile(FONT_FOLDER "Roboto-Regular.ttf"), 14.0f }, { VZTypeface::createFromFile(FONT_FOLDER "Roboto-Bold.ttf"), 14.0f });

    while (!glfwWindowShouldClose(window)) {
        double mouseX, mouseY;
        int width, height, pixelWidth, pixelHeight;
        glfwGetCursorPos(window, &mouseX, &mouseY);
        glfwGetWindowSize(window, &width, &height);
        glfwGetFramebufferSize(window, &pixelWidth, &pixelHeight);

        auto const draw = [&, time = static_cast<float>(glfwGetTime())](VZGraphics& g) {
            demo.draw(g, VZRectangle<int>(width, height).toFloat(), { static_cast<float>(mouseX), static_cast<float>(mouseY) }, time);
        };
        if (std::exchange(shouldSave, false))
            std::ofstream("demo.svg") << VZGraphics::createSVG({ width, height }, draw);

        if (width > 0 && height > 0) { // it's empty when minimised
            draw(context->beginFrame(static_cast<float>(width), static_cast<float>(height), static_cast<float>(pixelWidth) / static_cast<float>(width)));
            context->endFrame();
        }
        glfwSwapBuffers(window);
        glfwPollEvents();
    }

    context.reset(); // needs the OpenGL context of the window
    glfwTerminate();
}
