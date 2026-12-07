#define WLR_USE_UNSTABLE

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/Pass.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

#include <GLES3/gl32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <unordered_map>
#include <vector>

inline HANDLE PHANDLE = nullptr;

static CHyprSignalListener g_renderStageListener;

static GLuint g_capProg      = 0;
static GLuint g_capVAO       = 0;
static GLuint g_capVBO       = 0;
static GLint  g_capTexLoc    = -1;
static GLint  g_capAlphaLoc  = -1;

static GLuint g_chunkProg    = 0;
static GLuint g_chunkVAO     = 0;
static GLuint g_chunkVBO     = 0;

struct SGLStateGuard {
    GLint     prog = 0, activeTex = 0, tex2D = 0, vao = 0, vbo = 0, blendSrc = 0, blendDst = 0;
    GLboolean blend = GL_FALSE, cull = GL_FALSE, depth = GL_FALSE, scissor = GL_FALSE;

    SGLStateGuard() {
        glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &blendSrc);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &blendDst);
        blend   = glIsEnabled(GL_BLEND);
        cull    = glIsEnabled(GL_CULL_FACE);
        depth   = glIsEnabled(GL_DEPTH_TEST);
        scissor = glIsEnabled(GL_SCISSOR_TEST);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2D);
    }

    ~SGLStateGuard() {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex2D);
        glActiveTexture(activeTex);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glUseProgram(prog);
        if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        glBlendFunc(blendSrc, blendDst);
    }
};

static GLuint compileShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint linkProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static bool ensureSnowGL() {
    if (!g_capProg) {
        const char* vsSrc = R"(
            #version 300 es
            precision highp float;
            layout(location = 0) in vec2 aPos;
            layout(location = 1) in vec2 aUV;
            layout(location = 2) in float aWinU0;
            layout(location = 3) in float aWinU1;
            layout(location = 4) in float aSegW;
            layout(location = 5) in float aSeed;
            out vec2 vUV;
            out float vWinU;
            out float vSegW;
            out float vSeed;
            void main() {
                gl_Position = vec4(aPos, 0.0, 1.0);
                vUV = aUV;
                vWinU = mix(aWinU0, aWinU1, aUV.x);
                vSegW = aSegW;
                vSeed = aSeed;
            }
        )";
        const char* fsSrc = R"(
            #version 300 es
            precision highp float;
            uniform sampler2D uHeightTex;
            uniform float uAlpha;
            in vec2 vUV;
            in float vWinU;
            in float vSegW;
            in float vSeed;
            out vec4 fragColor;

            void main() {
                float hSample = texture(uHeightTex, vec2(vWinU, 0.5)).r;
                if (hSample < 0.02) discard;

                float edgeL = smoothstep(0.0, 18.0, vUV.x * vSegW);
                float edgeR = smoothstep(0.0, 18.0, (1.0 - vUV.x) * vSegW);
                float edgeFade = edgeL * edgeR;

                float topY = 0.86 - hSample * edgeFade * 0.78;
                float botY = 0.86 + 0.06 * sin(vWinU * 40.0 + vSeed) * edgeFade;

                float maskTop = smoothstep(topY - 0.11, topY + 0.07, vUV.y);
                float maskBot = 1.0 - smoothstep(botY - 0.05, botY + 0.09, vUV.y);
                float a = maskTop * maskBot * edgeFade * smoothstep(0.02, 0.15, hSample) * 0.94 * uAlpha;

                if (a < 0.01) discard;

                float shade = clamp((vUV.y - topY) / max(0.05, botY - topY), 0.0, 1.0);
                vec3 topCol  = vec3(0.99, 0.97, 0.99);
                vec3 baseCol = vec3(0.84, 0.83, 0.92);
                vec3 col = mix(topCol, baseCol, shade * 0.65);

                fragColor = vec4(col * a, a);
            }
        )";

        g_capProg = linkProgram(vsSrc, fsSrc);
        if (!g_capProg)
            return false;
        g_capTexLoc   = glGetUniformLocation(g_capProg, "uHeightTex");
        g_capAlphaLoc = glGetUniformLocation(g_capProg, "uAlpha");
    }

    if (!g_capVAO) {
        glGenVertexArrays(1, &g_capVAO);
        glGenBuffers(1, &g_capVBO);
        glBindVertexArray(g_capVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g_capVBO);

        const GLsizei stride = 8 * sizeof(float);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride, (void*)(4 * sizeof(float)));
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, stride, (void*)(5 * sizeof(float)));
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, (void*)(6 * sizeof(float)));
        glEnableVertexAttribArray(5);
        glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, stride, (void*)(7 * sizeof(float)));

        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }

    if (!g_chunkProg) {
        const char* vsSrc = R"(
            #version 300 es
            precision highp float;
            layout(location = 0) in vec2 aPos;
            layout(location = 1) in vec2 aUV;
            layout(location = 2) in float aAlpha;
            out vec2 vUV;
            out float vAlpha;
            void main() {
                gl_Position = vec4(aPos, 0.0, 1.0);
                vUV = aUV;
                vAlpha = aAlpha;
            }
        )";
        const char* fsSrc = R"(
            #version 300 es
            precision highp float;
            in vec2 vUV;
            in float vAlpha;
            out vec4 fragColor;
            void main() {
                float d = length(vUV * 2.0 - 1.0);
                float core = smoothstep(0.95, 0.15, d);
                float glow = smoothstep(1.0, 0.0, d) * 0.28;
                float a = (core + glow) * vAlpha;
                if (a < 0.01) discard;
                vec3 col = mix(vec3(0.86, 0.85, 0.94), vec3(0.99, 0.97, 0.99), core);
                fragColor = vec4(col * a, a);
            }
        )";
        g_chunkProg = linkProgram(vsSrc, fsSrc);
        if (!g_chunkProg)
            return false;
    }

    if (!g_chunkVAO) {
        glGenVertexArrays(1, &g_chunkVAO);
        glGenBuffers(1, &g_chunkVBO);
        glBindVertexArray(g_chunkVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g_chunkVBO);

        const GLsizei stride = 5 * sizeof(float);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, stride, (void*)(4 * sizeof(float)));

        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }

    return true;
}

static float frand(float a, float b) {
    return a + (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX)) * (b - a);
}

static constexpr int CAP_COLS = 256;

struct SWinCap {
    void*              ptr       = nullptr;
    float              x         = 0.0f;
    float              y         = 0.0f;
    float              w         = 0.0f;
    float              h         = 0.0f;
    float              seed      = 0.0f;
    std::vector<float> baseH;
    std::vector<float> curH;
    GLuint             tex       = 0;
    bool               dirty     = true;
    bool               seenFrame = true;

    void initProfile(float width, float s) {
        seed = s;
        baseH.resize(CAP_COLS);
        curH.resize(CAP_COLS);

        static std::mt19937 rng(std::random_device{}());
        std::uniform_real_distribution<float> u01(0.0f, 1.0f);

        // Randomize thin base crust + distinct localized snow piles of varying height & width
        float baseCrust = 0.04f + u01(rng) * 0.08f;
        for (int i = 0; i < CAP_COLS; ++i)
            baseH[i] = baseCrust;

        int numPiles = 7 + static_cast<int>(width / 130.0f) + (rng() % 6);
        for (int p = 0; p < numPiles; ++p) {
            float center = 0.03f + u01(rng) * 0.94f;
            float sigma  = 0.009f + u01(rng) * 0.032f;
            float amp    = 0.18f + u01(rng) * 0.78f;
            for (int i = 0; i < CAP_COLS; ++i) {
                float u = static_cast<float>(i) / static_cast<float>(CAP_COLS - 1);
                float d = (u - center) / sigma;
                float v = baseCrust + amp * std::exp(-0.5f * d * d);
                baseH[i] = std::max(baseH[i], v);
            }
        }

        // Carve random wind-swept dips / bare spots
        int numGaps = 2 + (rng() % 4);
        for (int g = 0; g < numGaps; ++g) {
            float center = 0.06f + u01(rng) * 0.88f;
            float sigma  = 0.012f + u01(rng) * 0.028f;
            float depth  = 0.55f + u01(rng) * 0.40f;
            for (int i = 0; i < CAP_COLS; ++i) {
                float u = static_cast<float>(i) / static_cast<float>(CAP_COLS - 1);
                float d = (u - center) / sigma;
                baseH[i] *= (1.0f - depth * std::exp(-0.5f * d * d));
            }
        }

        // Gentle organic undulation (no jagged high-freq spikes)
        float p1 = u01(rng) * 6.28f;
        for (int i = 0; i < CAP_COLS; ++i) {
            float u  = static_cast<float>(i) / static_cast<float>(CAP_COLS - 1);
            float px = u * width;
            float wave = 0.03f * std::sin(px * 0.05f + p1);
            baseH[i] = std::clamp(baseH[i] + wave, 0.02f, 0.96f);
        }
        smoothProfile(baseH, 6);
        curH = baseH;
        dirty = true;
    }

    static void smoothProfile(std::vector<float>& arr, int passes) {
        if (arr.size() < 3)
            return;
        std::vector<float> tmp(arr.size());
        for (int p = 0; p < passes; ++p) {
            tmp[0] = arr[0];
            tmp[arr.size() - 1] = arr[arr.size() - 1];
            for (size_t i = 1; i + 1 < arr.size(); ++i)
                tmp[i] = 0.25f * arr[i - 1] + 0.5f * arr[i] + 0.25f * arr[i + 1];
            arr.swap(tmp);
        }
    }

    void randomizeRegion(float uCenter, float uRadius) {
        static std::mt19937 rng(std::random_device{}());
        std::uniform_real_distribution<float> u01(0.0f, 1.0f);

        float newAmp = (u01(rng) < 0.20f) ? (0.04f + u01(rng) * 0.14f) : (0.25f + u01(rng) * 0.70f);
        float sigma  = std::max(0.022f, uRadius * (0.95f + u01(rng) * 0.90f));
        int   i0     = std::max(0, static_cast<int>((uCenter - sigma * 2.5f) * (CAP_COLS - 1)));
        int   i1     = std::min(CAP_COLS - 1, static_cast<int>((uCenter + sigma * 2.5f) * (CAP_COLS - 1)));

        for (int k = i0; k <= i1; ++k) {
            float u = static_cast<float>(k) / static_cast<float>(CAP_COLS - 1);
            float d = (u - uCenter) / sigma;
            float w = std::exp(-0.5f * d * d);
            baseH[k] = std::clamp(baseH[k] * (1.0f - w) + newAmp * w, 0.02f, 0.96f);
        }
        smoothProfile(baseH, 4);
    }

    void uploadTex() {
        if (!tex) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            glBindTexture(GL_TEXTURE_2D, tex);
        }
        uint8_t buf[CAP_COLS];
        for (int i = 0; i < CAP_COLS; ++i)
            buf[i] = static_cast<uint8_t>(std::clamp(curH[i], 0.0f, 1.0f) * 255.0f);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, CAP_COLS, 1, 0, GL_RED, GL_UNSIGNED_BYTE, buf);
        dirty = false;
    }
};

struct SSnowChunk {
    float x     = 0.0f;
    float y     = 0.0f;
    float vx    = 0.0f;
    float vy    = 0.0f;
    float r     = 3.0f;
    float alpha = 0.9f;
    float spin  = 0.0f;
};

struct SSeg {
    float x0;
    float x1;
};

struct SMonitorState {
    std::unordered_map<void*, SWinCap>    caps;
    std::vector<SSnowChunk>               chunks;
    PHLWORKSPACE                          lastWs     = nullptr;
    float                                 lastMouseX = -1000.0f;
    float                                 lastMouseY = -1000.0f;
    std::chrono::steady_clock::time_point lastTime;
    bool                                  inited     = false;
};

static std::unordered_map<void*, SMonitorState> g_monStates;

static void spawnDropAvalanche(const SWinCap& cap, std::vector<SSnowChunk>& chunks) {
    if (cap.y < 14.0f || cap.w < 40.0f)
        return;

    float startX = cap.x + 12.0f;
    float endX   = cap.x + cap.w - 12.0f;
    float span   = endX - startX;
    if (span < 20.0f)
        return;

    // Spawn dense snow avalanche right where the snowdrift was resting on the roof
    int numChunks = std::clamp(static_cast<int>(span / 3.5f), 45, 420);
    for (int k = 0; k < numChunks; ++k) {
        float u   = (static_cast<float>(k) + frand(0.0f, 1.0f)) / static_cast<float>(numChunks);
        int   idx = std::clamp(static_cast<int>(u * (CAP_COLS - 1)), 0, CAP_COLS - 1);
        float h   = cap.curH[idx];
        if (h < 0.08f)
            continue;

        SSnowChunk c;
        c.x     = startX + u * span + frand(-4.0f, 4.0f);
        c.y     = cap.y - frand(0.0f, 8.5f * h);
        c.vx    = frand(-38.0f, 38.0f);
        c.vy    = frand(5.0f, 95.0f);
        c.r     = frand(2.4f, 6.0f) * (0.65f + 0.45f * h);
        c.alpha = frand(0.78f, 0.98f);
        chunks.push_back(c);
    }
}

static void updateAndRenderSnow(PHLMONITOR mon) {
    if (!mon)
        return;

    float monW = static_cast<float>(mon->m_size.x);
    float monH = static_cast<float>(mon->m_size.y);
    if (monW <= 1.0f || monH <= 1.0f)
        return;

    auto& ms  = g_monStates[mon.get()];
    auto  now = std::chrono::steady_clock::now();
    if (!ms.inited) {
        ms.inited   = true;
        ms.lastTime = now;
        ms.lastWs   = mon->m_activeWorkspace;
    }

    float dt = std::chrono::duration<float>(now - ms.lastTime).count();
    ms.lastTime = now;
    dt = std::clamp(dt, 0.001f, 0.05f);

    // Mouse coordinates & velocity relative to monitor
    Vector2D mouseGlobal = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D(-1000, -1000);
    float    mx          = static_cast<float>(mouseGlobal.x - mon->m_position.x);
    float    my          = static_cast<float>(mouseGlobal.y - mon->m_position.y);
    float    mvx         = (ms.lastMouseX > -500.0f) ? (mx - ms.lastMouseX) / dt : 0.0f;
    float    mvy         = (ms.lastMouseY > -500.0f) ? (my - ms.lastMouseY) / dt : 0.0f;
    ms.lastMouseX        = mx;
    ms.lastMouseY        = my;
    mvx                  = std::clamp(mvx, -1600.0f, 1600.0f);
    mvy                  = std::clamp(mvy, -1600.0f, 1600.0f);
    float mouseSpeed     = std::hypot(mvx, mvy);

    auto     activeWs    = mon->m_activeWorkspace;
    bool     wsChanged   = (activeWs != ms.lastWs);
    ms.lastWs            = activeWs;
    Vector2D wsOffset    = (activeWs && activeWs->m_renderOffset) ? activeWs->m_renderOffset->value() : Vector2D{0.0, 0.0};
    float    wsAlpha     = (activeWs && activeWs->m_alpha) ? activeWs->m_alpha->value() : 1.0f;
    bool     wsAnimating = (activeWs && activeWs->m_renderOffset && activeWs->m_renderOffset->isBeingAnimated());

    // Mark old caps unseen
    for (auto& [ptr, cap] : ms.caps)
        cap.seenFrame = false;

    // Collect current visible windows in z-order
    struct SWinOrder {
        void* ptr;
        float x, y, w, h, alpha;
    };
    std::vector<SWinOrder> wins;

    if (Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w || !w->mapped() || w->isHidden())
                continue;
            if (w->m_monitor.lock() != mon)
                continue;
            if (w->m_workspace != activeWs)
                continue;

            auto pos  = w->positionAnimation()->value() + wsOffset - mon->m_position;
            auto size = w->sizeAnimation()->value();
            if (size.x < 60.0 || size.y < 40.0)
                continue;

            float winAlpha = std::clamp(wsAlpha * w->alpha().value(), 0.0f, 1.0f);
            SWinOrder wo{w.get(), static_cast<float>(pos.x), static_cast<float>(pos.y),
                         static_cast<float>(size.x), static_cast<float>(size.y), winAlpha};
            wins.push_back(wo);

            auto it = ms.caps.find(wo.ptr);
            if (it == ms.caps.end()) {
                SWinCap cap;
                cap.ptr = wo.ptr;
                cap.x   = wo.x;
                cap.y   = wo.y;
                cap.w   = wo.w;
                cap.h   = wo.h;
                float s = static_cast<float>((reinterpret_cast<uintptr_t>(wo.ptr) >> 4) % 1000) * 0.17f;
                cap.initProfile(wo.w, s);
                ms.caps.emplace(wo.ptr, std::move(cap));
            } else {
                auto& cap = it->second;
                // If window was shaken violently (not by workspace slide), knock some chunks off
                float winVx = (wo.x - cap.x) / dt;
                float winVy = (wo.y - cap.y) / dt;
                if (!wsAnimating && std::hypot(winVx, winVy) > 1100.0f && ms.chunks.size() < 1400) {
                    for (int k = 0; k < 24; ++k) {
                        int idx = std::rand() % CAP_COLS;
                        if (cap.curH[idx] > 0.25f) {
                            cap.curH[idx] *= 0.45f;
                            cap.dirty = true;
                            float u   = static_cast<float>(idx) / static_cast<float>(CAP_COLS - 1);
                            cap.randomizeRegion(u, 0.05f);
                            SSnowChunk c;
                            c.x     = wo.x + 12.0f + u * (wo.w - 24.0f);
                            c.y     = wo.y - 3.0f;
                            c.vx    = winVx * 0.25f + frand(-65.0f, 65.0f);
                            c.vy    = winVy * 0.15f + frand(10.0f, 75.0f);
                            c.r     = frand(2.4f, 5.2f);
                            c.alpha = 0.92f;
                            ms.chunks.push_back(c);
                        }
                    }
                }
                cap.x         = wo.x;
                cap.y         = wo.y;
                cap.w         = wo.w;
                cap.h         = wo.h;
                cap.seenFrame = true;
            }
        }
    }

    // Any window that vanished (workspace switched / window closed / minimized) drops its snowdrift!
    std::vector<void*> toErase;
    for (auto& [ptr, cap] : ms.caps) {
        if (!cap.seenFrame) {
            spawnDropAvalanche(cap, ms.chunks);
            if (cap.tex)
                glDeleteTextures(1, &cap.tex);
            toErase.push_back(ptr);
        }
    }
    for (void* p : toErase)
        ms.caps.erase(p);

    // Mouse interaction with visible snow caps + slow natural regeneration
    bool needAnim = !ms.chunks.empty() || wsChanged;

    for (size_t i = 0; i < wins.size(); ++i) {
        const auto& wr  = wins[i];
        auto&       cap = ms.caps[wr.ptr];
        if (cap.y < 14.0f)
            continue;

        float startX = cap.x + 12.0f;
        float endX   = cap.x + cap.w - 12.0f;
        float span   = endX - startX;
        if (span < 20.0f)
            continue;

        // Check if mouse is brushing this window's roof
        if (mx >= startX - 18.0f && mx <= endX + 18.0f &&
            my >= cap.y - 16.0f && my <= cap.y + 10.0f && mouseSpeed > 45.0f) {

            // Verify mouse point isn't occluded by a higher window
            bool occluded = false;
            for (size_t j = i + 1; j < wins.size(); ++j) {
                const auto& top = wins[j];
                if (mx >= top.x && mx <= top.x + top.w && my >= top.y && my <= top.y + top.h) {
                    occluded = true;
                    break;
                }
            }

            if (!occluded) {
                float uCenter = (mx - startX) / span;
                float uRadius = 28.0f / span;
                int   i0      = std::max(0, static_cast<int>((uCenter - uRadius) * (CAP_COLS - 1)));
                int   i1      = std::min(CAP_COLS - 1, static_cast<int>((uCenter + uRadius) * (CAP_COLS - 1)));
                bool  brushed = false;

                for (int k = i0; k <= i1; ++k) {
                    float u    = static_cast<float>(k) / static_cast<float>(CAP_COLS - 1);
                    float dist = std::abs(u - uCenter) / std::max(0.001f, uRadius);
                    if (dist < 1.0f && cap.curH[k] > 0.08f) {
                        float falloff = 1.0f - dist * dist;
                        float removed = cap.curH[k] * std::min(0.92f, falloff * 0.78f);
                        cap.curH[k]   = std::max(0.0f, cap.curH[k] - removed);
                        cap.dirty     = true;
                        brushed       = true;

                        if (removed > 0.05f && ms.chunks.size() < 1400) {
                            int count = 2 + (std::rand() % 2);
                            for (int n = 0; n < count; ++n) {
                                SSnowChunk c;
                                c.x     = startX + u * span + frand(-4.0f, 4.0f);
                                c.y     = cap.y - frand(1.0f, 7.0f);
                                c.vx    = mvx * 0.48f + frand(-110.0f, 110.0f);
                                c.vy    = mvy * 0.34f - frand(40.0f, 145.0f);
                                c.r     = frand(2.0f, 5.4f);
                                c.alpha = frand(0.80f, 0.98f);
                                ms.chunks.push_back(c);
                            }
                        }
                    }
                }
                if (brushed) {
                    SWinCap::smoothProfile(cap.curH, 2);
                    cap.randomizeRegion(std::clamp(uCenter, 0.0f, 1.0f), uRadius);
                }
            }
        }

        // Slowly regrow dented snowdrifts over ~12 seconds
        for (int k = 0; k < CAP_COLS; ++k) {
            if (cap.curH[k] < cap.baseH[k]) {
                cap.curH[k] = std::min(cap.baseH[k], cap.curH[k] + dt * 0.08f);
                cap.dirty   = true;
                needAnim    = true;
            }
        }
    }

    // Update falling snow chunks with gravity & air drag
    if (!ms.chunks.empty()) {
        needAnim = true;
        std::vector<SSnowChunk> nextChunks;
        nextChunks.reserve(ms.chunks.size());

        for (auto& c : ms.chunks) {
            c.vy += 520.0f * dt; // Gravity
            c.vx *= std::max(0.0f, 1.0f - 1.6f * dt); // Air resistance
            c.x  += c.vx * dt;
            c.y  += c.vy * dt;

            if (c.y > monH - 40.0f) {
                c.alpha -= dt * 2.5f;
            }
            if (c.y <= monH + 16.0f && c.alpha > 0.02f) {
                nextChunks.push_back(c);
            }
        }
        ms.chunks = std::move(nextChunks);
    }

    if (!ensureSnowGL())
        return;

    SGLStateGuard guard;
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);

    // 1. Render window snow caps
    if (!wins.empty()) {
        glUseProgram(g_capProg);
        if (g_capTexLoc >= 0)
            glUniform1i(g_capTexLoc, 0);
        glBindVertexArray(g_capVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g_capVBO);

        for (size_t i = 0; i < wins.size(); ++i) {
            const auto& wr  = wins[i];
            auto&       cap = ms.caps[wr.ptr];
            if (cap.y < 2.0f || wr.alpha < 0.02f)
                continue;

            if (g_capAlphaLoc >= 0)
                glUniform1f(g_capAlphaLoc, wr.alpha);

            float baseStart = cap.x + 12.0f;
            float baseEnd   = cap.x + cap.w - 12.0f;
            float totalSpan = baseEnd - baseStart;
            if (totalSpan < 24.0f)
                continue;

            if (cap.dirty)
                cap.uploadTex();
            else
                glBindTexture(GL_TEXTURE_2D, cap.tex);

            // Subtract occluded segments from windows above wr
            std::vector<SSeg> segs = {{baseStart, baseEnd}};
            for (size_t j = i + 1; j < wins.size(); ++j) {
                const auto& top = wins[j];
                if (top.y <= cap.y + 4.0f && (top.y + top.h) >= cap.y - 10.0f) {
                    std::vector<SSeg> next;
                    for (const auto& s : segs) {
                        if (top.x >= s.x1 || (top.x + top.w) <= s.x0) {
                            next.push_back(s);
                        } else {
                            if (top.x > s.x0 + 4.0f)
                                next.push_back({s.x0, top.x});
                            if (top.x + top.w < s.x1 - 4.0f)
                                next.push_back({top.x + top.w, s.x1});
                        }
                    }
                    segs = std::move(next);
                }
            }

            std::vector<float> verts;
            auto pushCapVert = [&](float px, float py, float u, float v, float u0, float u1, float segW) {
                verts.push_back((px / monW) * 2.0f - 1.0f);
                verts.push_back((py / monH) * 2.0f - 1.0f);
                verts.push_back(u);
                verts.push_back(v);
                verts.push_back(u0);
                verts.push_back(u1);
                verts.push_back(segW);
                verts.push_back(cap.seed);
            };

            float y0 = cap.y - 16.0f;
            float y1 = cap.y + 3.0f;

            for (const auto& s : segs) {
                float segW = s.x1 - s.x0;
                if (segW < 20.0f)
                    continue;
                float u0 = (s.x0 - baseStart) / totalSpan;
                float u1 = (s.x1 - baseStart) / totalSpan;

                pushCapVert(s.x0, y0, 0.0f, 0.0f, u0, u1, segW);
                pushCapVert(s.x1, y0, 1.0f, 0.0f, u0, u1, segW);
                pushCapVert(s.x1, y1, 1.0f, 1.0f, u0, u1, segW);

                pushCapVert(s.x0, y0, 0.0f, 0.0f, u0, u1, segW);
                pushCapVert(s.x1, y1, 1.0f, 1.0f, u0, u1, segW);
                pushCapVert(s.x0, y1, 0.0f, 1.0f, u0, u1, segW);
            }

            if (!verts.empty()) {
                glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
                glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size() / 8));
            }
        }
    }

    // 2. Render falling / scattered snow chunks
    if (!ms.chunks.empty()) {
        std::vector<float> cverts;
        cverts.reserve(ms.chunks.size() * 6 * 5);

        auto pushChunkVert = [&](float px, float py, float u, float v, float a) {
            cverts.push_back((px / monW) * 2.0f - 1.0f);
            cverts.push_back((py / monH) * 2.0f - 1.0f);
            cverts.push_back(u);
            cverts.push_back(v);
            cverts.push_back(a);
        };

        for (const auto& c : ms.chunks) {
            float x0 = c.x - c.r;
            float x1 = c.x + c.r;
            float y0 = c.y - c.r;
            float y1 = c.y + c.r;

            pushChunkVert(x0, y0, 0.0f, 0.0f, c.alpha);
            pushChunkVert(x1, y0, 1.0f, 0.0f, c.alpha);
            pushChunkVert(x1, y1, 1.0f, 1.0f, c.alpha);

            pushChunkVert(x0, y0, 0.0f, 0.0f, c.alpha);
            pushChunkVert(x1, y1, 1.0f, 1.0f, c.alpha);
            pushChunkVert(x0, y1, 0.0f, 1.0f, c.alpha);
        }

        glUseProgram(g_chunkProg);
        glBindVertexArray(g_chunkVAO);
        glBindBuffer(GL_ARRAY_BUFFER, g_chunkVBO);
        glBufferData(GL_ARRAY_BUFFER, cverts.size() * sizeof(float), cverts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(cverts.size() / 5));
    }

    if (needAnim && g_pHyprRenderer)
        g_pHyprRenderer->damageMonitor(mon);
}

class CSnowPassElement : public IPassElement {
  public:
    PHLMONITOR m_mon;
    explicit CSnowPassElement(PHLMONITOR mon) : m_mon(mon) {}

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override {
        updateAndRenderSnow(m_mon);
        return {};
    }

    bool                needsLiveBlur(Render::CRenderContext&) override { return false; }
    bool                needsPrecomputeBlur(Render::CRenderContext&) override { return false; }
    const char*         passName() override { return "CSnowPassElement"; }
    ePassElementType    type() override { return EK_CUSTOM; }
    bool                undiscardable(Render::CRenderContext&) override { return true; }
    std::optional<CBox> boundingBox(Render::CRenderContext&) override {
        if (!m_mon)
            return std::nullopt;
        return CBox{0, 0, m_mon->m_size.x, m_mon->m_size.y};
    }
};

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    g_renderStageListener = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent ev) {
        if (ev.stage == RENDER_LAST_MOMENT && ev.monitor && ev.context.has_value()) {
            Render::IHyprRenderer::currentPass(ev.context->get()).add(makeUnique<CSnowPassElement>(ev.monitor));
        }
    });

    if (g_pHyprRenderer && Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            if (w) {
                if (auto m = w->m_monitor.lock())
                    g_pHyprRenderer->damageMonitor(m);
            }
        }
    }

    return {"snow-physics", "Interactive destructible snow caps on window roofs", "arch", "3.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_renderStageListener.reset();
    for (auto& [mptr, ms] : g_monStates) {
        for (auto& [wptr, cap] : ms.caps) {
            if (cap.tex)
                glDeleteTextures(1, &cap.tex);
        }
    }
    g_monStates.clear();

    if (g_pHyprRenderer && Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            if (w) {
                if (auto m = w->m_monitor.lock())
                    g_pHyprRenderer->damageMonitor(m);
            }
        }
    }
    if (g_capVAO) { glDeleteVertexArrays(1, &g_capVAO); g_capVAO = 0; }
    if (g_capVBO) { glDeleteBuffers(1, &g_capVBO); g_capVBO = 0; }
    if (g_capProg) { glDeleteProgram(g_capProg); g_capProg = 0; }
    if (g_chunkVAO) { glDeleteVertexArrays(1, &g_chunkVAO); g_chunkVAO = 0; }
    if (g_chunkVBO) { glDeleteBuffers(1, &g_chunkVBO); g_chunkVBO = 0; }
    if (g_chunkProg) { glDeleteProgram(g_chunkProg); g_chunkProg = 0; }
}
