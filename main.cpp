// Enhanced Visuals for Android (LeviLauncher), damage effects only.
// Port of EnhancedVisuals by CreativeMD and AriaFreeze (LGPL-3.0).
// The script-message hook is adapted from TACZ-Bedrock-Android (GPL-3.0). GPL-3.0.
#include <jni.h>
#include <link.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>
#include <pl/ModMenu.hpp>
#include <pl/memory/Hook.hpp>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
#include "textures.h"

namespace {
constexpr const char* kModule = "enhanced_visuals";
// Values for Minecraft 1.26.71 only.
constexpr uint8_t kBuildId[20] = {0xfe,0x42,0xaf,0x05,0x77,0x97,0x17,0x40,0xc9,0x2f,
                                  0xf1,0x8c,0xd3,0x29,0x78,0xef,0x42,0x87,0xd8,0x24};
constexpr uintptr_t kExecRva = 0xec667fc, kGuard = 0x48;
constexpr uint32_t kWords[8] = {0xaa1703f5,0xaa0003f6,0x52800502,0x38420ea8,
                                0x2a1f03e3,0xa940a6aa,0xaa1f03e4,0xd341fd0b};

using ExecFn = void (*)(const void*, const void*, void*);
ExecFn gOrig = nullptr;
void* gTarget = nullptr;

struct Splat { int image; float x, y, size; double born, life; };
std::mutex gMutex;
std::vector<Splat> gSplats;
std::mt19937 gRandom{std::random_device{}()};
std::atomic<bool> gRun{false}, gEnabled{true}, gHeard{false};
std::thread gThread;

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
float rnd(float a, float b) { return std::uniform_real_distribution<float>(a, b)(gRandom); }

void addDamage(int kind, float damage, float health) {
    // Original rule: splats = damage x (3 at no health, 1.5 at 12 health or more).
    const float scale = 3.0f - 1.5f * std::clamp(health / 12.0f, 0.0f, 1.0f);
    const int count = std::clamp(static_cast<int>(damage * scale), 0, 60);
    std::vector<int> choices;
    for (int i = 0; i < kTextureCount; ++i)
        if (kTextures[i].kind == kind) choices.push_back(i);
    if (choices.empty()) return;
    std::lock_guard lock(gMutex);
    for (int i = 0; i < count && gSplats.size() < 150; ++i) {
        const int image = choices[gRandom() % choices.size()];
        gSplats.push_back({image, rnd(0, 1), rnd(0, 1), rnd(0.2f, 1.0f), now(), rnd(0.5f, 1.5f)});
    }
}

void detour(const void* self, const void* origin, void* output) {
    const auto* s = static_cast<const uint8_t*>(self) + 0x20;  // message id (libc++ string)
    size_t len = s[0] >> 1;
    const char* text = reinterpret_cast<const char*>(s + 1);
    if (s[0] & 1) {
        std::memcpy(&len, s + 8, sizeof(len));
        std::memcpy(&text, s + 16, sizeof(text));
    }
    if (text && len > 8 && len < 64 && std::memcmp(text, "ev:hurt_", 8) == 0) {
        const std::string id(text, len);
        int kind = 0, damage = 0, health = 0;
        if (std::sscanf(id.c_str(), "ev:hurt_%d_%d_%d", &kind, &damage, &health) == 3) {
            gHeard = true;
            addDamage(kind, damage / 10.0f, health / 10.0f);
        }
    }
    gOrig(self, origin, output);
}

int findEngine(dl_phdr_info* info, size_t, void* out) {
    if (!info->dlpi_name || !std::strstr(info->dlpi_name, "libminecraftpe.so")) return 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        const auto* p = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
        for (size_t o = 0; o + sizeof(kBuildId) <= ph.p_memsz; ++o)
            if (std::memcmp(p + o, kBuildId, sizeof(kBuildId)) == 0)
                *static_cast<uintptr_t*>(out) = info->dlpi_addr;
    }
    return 1;
}

bool installHook() {
    if (gTarget) return true;
    uintptr_t base = 0;
    dl_iterate_phdr(findEngine, &base);
    if (!base) return false;
    if (std::memcmp(reinterpret_cast<const void*>(base + kExecRva + kGuard), kWords, sizeof(kWords)) != 0) return false;
    void* target = reinterpret_cast<void*>(base + kExecRva);
    void* original = nullptr;
    if (pl::memory::hook(target, reinterpret_cast<void*>(&detour), &original,
                         pl::memory::HookPriority::Normal) != 0 || !original) return false;
    gOrig = reinterpret_cast<ExecFn>(original);
    gTarget = target;
    return true;
}

std::string textureId(int i) { return "ev_texture_" + std::to_string(i); }

void loadTextures() {
    for (int i = 0; i < kTextureCount; ++i) {
        int w = 0, h = 0, n = 0;
        unsigned char* rgba = stbi_load_from_memory(kTextures[i].data, kTextures[i].size, &w, &h, &n, 4);
        if (!rgba) continue;
        pl::modmenu::registerImage(textureId(i), std::span<const unsigned char>(rgba, w * h * 4), w, h);
        stbi_image_free(rgba);
    }
}

void drawLoop(bool hooked) {
    bool drew = false;
    while (gRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
        const auto surface = pl::modmenu::getHudSurfaceSize();
        const float w = surface.width > 64 ? surface.width : 1280.0f;
        const float h = surface.height > 64 ? surface.height : 720.0f;
        std::vector<pl::modmenu::DrawCommand> cmds;
        if (gEnabled) {
            std::lock_guard lock(gMutex);
            const double t = now();
            std::erase_if(gSplats, [t](const Splat& s) { return t - s.born >= s.life; });
            for (const auto& s : gSplats) {
                const float left = 1.0f - static_cast<float>((t - s.born) / s.life);
                pl::modmenu::DrawCommand c{};
                c.type = pl::modmenu::DrawCommandType::Image;
                c.w = c.h = s.size * h * 0.4f;
                c.x = s.x * w - c.w / 2;
                c.y = s.y * h - c.h / 2;
                // Original blood colour: red 0.3, green and blue 0.01, opacity 0.7.
                c.color = (static_cast<uint32_t>(179.0f * left) << 24) | 0x004D0303u;
                c.imageId = textureId(s.image);
                cmds.push_back(c);
            }
            if (!gHeard) {  // status line, disappears after the first hit
                pl::modmenu::DrawCommand c{};
                c.type = pl::modmenu::DrawCommandType::Text;
                c.x = 20;
                c.y = h * 0.2f;
                c.size = h * 0.03f;
                c.color = 0xFFFFFF00u;
                c.text = hooked ? "Enhanced Visuals ready: take damage" : "Enhanced Visuals: wrong Minecraft version";
                cmds.push_back(c);
            }
        }
        if (cmds.empty() && !drew) continue;
        drew = !cmds.empty();
        pl::modmenu::submitDrawCommands(kModule, cmds);
    }
}

void stop() {
    gRun = false;
    if (gThread.joinable()) gThread.join();
    if (gTarget) pl::memory::unhook(gTarget, reinterpret_cast<void*>(&detour));
    gTarget = nullptr;
    pl::modmenu::unregisterModule(kModule);
}
}  // namespace

#define EXPORT extern "C" __attribute__((visibility("default")))
EXPORT bool PLMod_Load(JavaVM*, const void*) { return true; }
EXPORT bool PLMod_Enable() {
    if (gRun) return true;
    pl::modmenu::ModuleInfo info{};
    info.moduleId = kModule;
    info.displayName = "Enhanced Visuals";
    info.description = "Blood on the screen when you are hurt.";
    info.modId = "Enhanced Visuals";
    info.defaultEnabled = true;
    info.hideInHudEditor = true;
    info.onToggle = [](std::string_view, bool enabled) { gEnabled = enabled; };
    pl::modmenu::registerModule(info);
    loadTextures();
    const bool hooked = installHook();
    gRun = true;
    gThread = std::thread(drawLoop, hooked);
    return true;
}
EXPORT bool PLMod_Disable() { stop(); return true; }
EXPORT bool PLMod_Unload() { stop(); return true; }
