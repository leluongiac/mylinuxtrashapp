#include "cube.hpp"
#include "gl_loader.hpp"
#include "math3d.hpp"
#include "renderer.hpp"
#include "solver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iostream>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

namespace {

struct QueuedMove {
    rubik::Move move = rubik::Move::U;
    float duration = 0.16f;
    bool recordHistory = true;
};

struct AppState {
    rubik::CubeState cube{};
    rubik::Solver solver{};
    rubik::Renderer renderer{};

    std::deque<QueuedMove> animQueue{};
    std::optional<QueuedMove> activeAnim = std::nullopt;
    float animElapsed = 0.0f;
    bool pendingSolve = false;
    bool isSolving = false;

    std::vector<rubik::Move> history{};

    float camYaw = 0.65f;
    float camPitch = 0.45f;
    float camDist = 5.2f;
    bool dragging = false;
    bool rightMouseDown = false;
    double lastMouseX = 0.0;
    double lastMouseY = 0.0;

    bool titleDirty = true;
};

constexpr std::array<rubik::math::Vec3, 6> kFaceNormals = {{
    { 0.f,  1.f,  0.f}, // U
    { 0.f, -1.f,  0.f}, // D
    { 1.f,  0.f,  0.f}, // R
    {-1.f,  0.f,  0.f}, // L
    { 0.f,  0.f,  1.f}, // F
    { 0.f,  0.f, -1.f}  // B
}};

std::string_view faceName(rubik::Face f) {
    static constexpr std::array<std::string_view, 6> names = {"U", "D", "R", "L", "F", "B"};
    return names.at(static_cast<size_t>(f));
}

rubik::Face oppositeFace(rubik::Face f) {
    return static_cast<rubik::Face>(static_cast<int>(f) ^ 1);
}

rubik::Move makeMove(rubik::Face f, bool ccw) {
    return static_cast<rubik::Move>(static_cast<int>(f) * 3 + (ccw ? 1 : 0));
}

struct RelativeFaces {
    rubik::Face up = rubik::Face::U;
    rubik::Face down = rubik::Face::D;
    rubik::Face right = rubik::Face::R;
    rubik::Face left = rubik::Face::L;
    rubik::Face front = rubik::Face::F;
    rubik::Face back = rubik::Face::B;
};

RelativeFaces computeRelativeFaces(float camYaw, float camPitch) {
    const float cy = std::cos(camPitch);
    const rubik::math::Vec3 camDir{cy * std::sin(camYaw), std::sin(camPitch), cy * std::cos(camYaw)};
    const rubik::math::Vec3 camRight{std::cos(camYaw), 0.0f, -std::sin(camYaw)};
    const rubik::math::Vec3 camUp = rubik::math::cross(camDir, camRight);

    auto bestFace = [](const rubik::math::Vec3& dir,
                       std::optional<rubik::Face> excl1,
                       std::optional<rubik::Face> excl2) -> rubik::Face {
        float bestDot = -1e9f;
        rubik::Face best = rubik::Face::U;
        for (size_t i = 0; i < 6; ++i) {
            const auto f = static_cast<rubik::Face>(i);
            if (excl1.has_value() && (f == *excl1 || f == oppositeFace(*excl1))) continue;
            if (excl2.has_value() && (f == *excl2 || f == oppositeFace(*excl2))) continue;
            const float d = rubik::math::dot(kFaceNormals.at(i), dir);
            if (d > bestDot) {
                bestDot = d;
                best = f;
            }
        }
        return best;
    };

    RelativeFaces rf{};
    rf.front = bestFace(camDir, std::nullopt, std::nullopt);
    rf.back = oppositeFace(rf.front);
    rf.right = bestFace(camRight, rf.front, std::nullopt);
    rf.left = oppositeFace(rf.right);
    rf.up = bestFace(camUp, rf.front, rf.right);
    rf.down = oppositeFace(rf.up);
    return rf;
}

void enqueueMove(AppState& app, rubik::Move m, float duration = 0.15f, bool record = true) {
    app.animQueue.push_back(QueuedMove{m, duration, record});
}

void triggerSolve(AppState& app) {
    if (app.activeAnim.has_value() || !app.animQueue.empty()) {
        app.pendingSolve = true;
        return;
    }
    app.pendingSolve = false;
    if (app.cube.isSolved()) {
        app.history.clear();
        app.titleDirty = true;
        std::cout << "Cube is already solved!\n";
        return;
    }
    app.history.clear();
    app.isSolving = true;
    app.titleDirty = true;

    const auto sol = app.solver.solve(app.cube);
    std::cout << "Optimal solution (" << sol.size() << " moves):";
    for (const auto m : sol) {
        std::cout << " " << rubik::moveToString(m);
        enqueueMove(app, m, 0.22f, false);
    }
    std::cout << "\n";
}

void updateWindowTitle(GLFWwindow* win, const AppState& app) {
    const RelativeFaces rf = computeRelativeFaces(app.camYaw, app.camPitch);
    std::ostringstream oss;
    oss << "Pockube | ";
    if (app.isSolving) {
        oss << "SOLVING...";
    } else if (app.cube.isSolved() && !app.activeAnim.has_value() && app.animQueue.empty()) {
        oss << "SOLVED";
    } else {
        oss << "Moves: " << app.history.size();
    }
    oss << " | W:" << faceName(rf.up)
        << " D:" << faceName(rf.right)
        << " E:" << faceName(rf.front)
        << " | [Space] Scramble [R] Solve [Z] Undo [X] Reset";
    glfwSetWindowTitle(win, oss.str().c_str());
}

void keyCallback(GLFWwindow* win, int key, int /*scancode*/, int action, int mods) {
    if (action != GLFW_PRESS) return;
    auto* app = static_cast<AppState*>(glfwGetWindowUserPointer(win));
    if (app == nullptr) return;

    if (key == GLFW_KEY_ESCAPE) {
        glfwSetWindowShouldClose(win, GLFW_TRUE);
        return;
    }

    const bool ccw = ((mods & GLFW_MOD_SHIFT) != 0) || app->rightMouseDown;
    const RelativeFaces rf = computeRelativeFaces(app->camYaw, app->camPitch);

    // Lock manual face turns while auto-solve is animating (allow X/Reset & C/Camera)
    if (!app->isSolving) {
        switch (key) {
            case GLFW_KEY_W: enqueueMove(*app, makeMove(rf.up, ccw)); return;
            case GLFW_KEY_S: enqueueMove(*app, makeMove(rf.down, ccw)); return;
            case GLFW_KEY_D: enqueueMove(*app, makeMove(rf.right, ccw)); return;
            case GLFW_KEY_A: enqueueMove(*app, makeMove(rf.left, ccw)); return;
            case GLFW_KEY_E: enqueueMove(*app, makeMove(rf.front, ccw)); return;
            case GLFW_KEY_Q: enqueueMove(*app, makeMove(rf.back, ccw)); return;
            default: break;
        }
    }

    switch (key) {
        case GLFW_KEY_SPACE: {
            if (app->isSolving) break;
            app->pendingSolve = false;
            app->history.clear();
            app->titleDirty = true;
            const auto scramble = rubik::generateScramble(14);
            std::cout << "Scramble:";
            for (const auto m : scramble) {
                std::cout << " " << rubik::moveToString(m);
                enqueueMove(*app, m, 0.08f, false);
            }
            std::cout << "\n";
            break;
        }

        case GLFW_KEY_R:
        case GLFW_KEY_ENTER:
        case GLFW_KEY_KP_ENTER: {
            if (!app->isSolving) {
                triggerSolve(*app);
            }
            break;
        }

        case GLFW_KEY_Z:
        case GLFW_KEY_BACKSPACE: {
            if (app->isSolving) break;
            app->pendingSolve = false;
            if (!app->activeAnim.has_value() && app->animQueue.empty() && !app->history.empty()) {
                const rubik::Move last = app->history.back();
                app->history.pop_back();
                enqueueMove(*app, rubik::inverseMove(last), 0.14f, false);
                app->titleDirty = true;
            }
            break;
        }

        case GLFW_KEY_X:
        case GLFW_KEY_DELETE: {
            app->pendingSolve = false;
            app->isSolving = false;
            app->animQueue.clear();
            app->activeAnim.reset();
            app->cube = rubik::CubeState();
            app->history.clear();
            app->renderer.resetVisuals();
            app->titleDirty = true;
            std::cout << "Reset cube.\n";
            break;
        }

        case GLFW_KEY_C: {
            app->camYaw = 0.65f;
            app->camPitch = 0.45f;
            app->camDist = 5.2f;
            app->titleDirty = true;
            break;
        }

        default: break;
    }
}

void mouseButtonCallback(GLFWwindow* win, int button, int action, int /*mods*/) {
    auto* app = static_cast<AppState*>(glfwGetWindowUserPointer(win));
    if (app == nullptr) return;
    if (button == GLFW_MOUSE_BUTTON_LEFT) {
        if (action == GLFW_PRESS) {
            app->dragging = true;
            glfwGetCursorPos(win, &app->lastMouseX, &app->lastMouseY);
        } else if (action == GLFW_RELEASE) {
            app->dragging = false;
        }
    } else if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        app->rightMouseDown = (action == GLFW_PRESS);
    }
}

void cursorPosCallback(GLFWwindow* win, double xpos, double ypos) {
    auto* app = static_cast<AppState*>(glfwGetWindowUserPointer(win));
    if (app == nullptr || !app->dragging) return;

    const double dx = xpos - app->lastMouseX;
    const double dy = ypos - app->lastMouseY;
    app->lastMouseX = xpos;
    app->lastMouseY = ypos;

    app->camYaw -= static_cast<float>(dx) * 0.008f;
    app->camPitch += static_cast<float>(dy) * 0.008f;
    constexpr float maxPitch = rubik::math::radians(85.0f);
    app->camPitch = std::clamp(app->camPitch, -maxPitch, maxPitch);
    app->titleDirty = true;
}

void scrollCallback(GLFWwindow* win, double /*xoffset*/, double yoffset) {
    auto* app = static_cast<AppState*>(glfwGetWindowUserPointer(win));
    if (app == nullptr) return;
    app->camDist -= static_cast<float>(yoffset) * 0.35f;
    app->camDist = std::clamp(app->camDist, 3.0f, 10.0f);
}

void printControls() {
    std::cout << "=== Pockube Native Linux (View-Relative Left-Hand Controls) ===\n"
              << "  Mouse Left Drag : Orbit camera\n"
              << "  Mouse Scroll    : Zoom in/out\n"
              << "  W / S           : View-Relative Up / Down\n"
              << "  D / A           : View-Relative Right / Left\n"
              << "  E / Q           : View-Relative Front / Back\n"
              << "  Shift or RMB    : Hold to turn Counter-Clockwise (')\n"
              << "  Space           : Scramble (14 moves)\n"
              << "  R / Enter       : Auto-Solve (optimal IDA*)\n"
              << "  Z               : Undo last move\n"
              << "  X               : Reset cube\n"
              << "  C               : Reset camera\n"
              << "  Esc             : Quit\n"
              << "=================================================================\n";
}

} // namespace

int main() {
    if (glfwInit() == GLFW_FALSE) {
        std::cerr << "Failed to initialize GLFW\n";
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4);
#ifdef GLFW_WAYLAND_APP_ID
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "pockube");
#endif
#ifdef GLFW_X11_CLASS_NAME
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "pockube");
#endif
#ifdef GLFW_X11_INSTANCE_NAME
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "pockube");
#endif

    GLFWwindow* window = glfwCreateWindow(900, 700, "Pockube OpenGL", nullptr, nullptr);
    if (window == nullptr) {
        std::cerr << "Failed to create GLFW window\n";
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    if (!rubik::gl::loadFunctions()) {
        std::cerr << "Failed to load OpenGL 3.3 Core functions\n";
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    glEnable(GL_MULTISAMPLE);

    // Scoped block ensures AppState / Renderer::~Renderer() runs while GL context is still alive
    {
        AppState app;
        if (!app.renderer.init()) {
            std::cerr << "Failed to initialize renderer\n";
            glfwDestroyWindow(window);
            glfwTerminate();
            return 1;
        }

        glfwSetWindowUserPointer(window, &app);
        glfwSetKeyCallback(window, keyCallback);
        glfwSetMouseButtonCallback(window, mouseButtonCallback);
        glfwSetCursorPosCallback(window, cursorPosCallback);
        glfwSetScrollCallback(window, scrollCallback);

        printControls();
        updateWindowTitle(window, app);

        double lastTime = glfwGetTime();
        while (glfwWindowShouldClose(window) == GLFW_FALSE) {
            const double now = glfwGetTime();
            const float dt = std::min(static_cast<float>(now - lastTime), 0.05f);
            lastTime = now;

            if (!app.activeAnim.has_value() && !app.animQueue.empty()) {
                app.activeAnim = app.animQueue.front();
                app.animQueue.pop_front();
                app.animElapsed = 0.0f;
            }

            float progress = 0.0f;
            std::optional<rubik::Move> activeMove = std::nullopt;
            if (app.activeAnim.has_value()) {
                activeMove = app.activeAnim->move;
                app.animElapsed += dt;
                progress = std::min(1.0f, app.animElapsed / app.activeAnim->duration);
                if (app.animElapsed >= app.activeAnim->duration) {
                    app.cube.applyMove(app.activeAnim->move);
                    app.renderer.applyMoveToVisuals(app.activeAnim->move);
                    if (app.activeAnim->recordHistory) {
                        app.history.push_back(app.activeAnim->move);
                    }
                    app.activeAnim.reset();
                    activeMove.reset();
                    app.titleDirty = true;

                    if (app.animQueue.empty()) {
                        if (app.isSolving) {
                            app.isSolving = false;
                        }
                        if (app.pendingSolve) {
                            triggerSolve(app);
                        }
                    }
                }
            }

            if (app.titleDirty) {
                updateWindowTitle(window, app);
                app.titleDirty = false;
            }

            int width = 0;
            int height = 0;
            glfwGetFramebufferSize(window, &width, &height);
            app.renderer.render(width, height,
                                app.camYaw, app.camPitch, app.camDist,
                                activeMove, progress);

            glfwSwapBuffers(window);
            glfwPollEvents();
        }
    }

    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
