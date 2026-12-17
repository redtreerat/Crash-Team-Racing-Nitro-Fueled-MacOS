// bbport: the game window. Created by the VideoOut driver on first open; the
// event pump runs on the port's window thread (see window.cpp).
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "common/types.h"

struct SDL_Window;

namespace Frontend {

enum class WindowSystemType : u8 { Headless, Windows, X11, Wayland, Metal, Android };

struct WindowSystemInfo {
    void* display_connection = nullptr;
    void* render_surface = nullptr;
    float render_surface_scale = 1.0f;
    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
public:
    WindowSDL(s32 width, s32 height, const char* title);
    ~WindowSDL();
    s32 GetWidth() const { return width.load(std::memory_order_relaxed); }
    s32 GetHeight() const { return height.load(std::memory_order_relaxed); }
    SDL_Window* GetSDLWindow() const { return window; }
    WindowSystemInfo GetWindowInfo() const { return window_info; }
#ifdef __ANDROID__
    /// The ANativeWindow presented to, with a reference for the caller (ANativeWindow_release), or
    /// null while the app is in the background. Each surface Android hands out has its own number.
    void* AcquireNativeWindow(u64& generation);
#endif
    bool IsOpen() const { return is_open.load(std::memory_order_relaxed); }
    bool IsShown() const { return shown.load(std::memory_order_acquire); }
    /// Processes pending window events. Returns false once the user closed the window.
    bool PollEvents();
    /// Shows the window (and enters fullscreen if configured) once GPU initialization completes.
    void Reveal();
    /// Keyboard text entry for the system IME dialog; typed text shows in the title bar.
    /// sacredfire: the window icon from a PNG file (the game's sce_sys/icon0.png); 8-bit RGB/RGBA.
    void SetIcon(const char* png_path);
    void BeginTextInput(const std::string& initial, const std::string& prompt);
    /// 0 while typing, 1 confirmed (Enter), 2 cancelled (Escape); text is UTF-8.
    int PollTextInput(std::string& text);

private:
    std::atomic<s32> width, height;
    std::atomic<bool> is_open{true};
    std::mutex text_mutex;
    bool text_requested{}, text_active{};
    int text_state{};
    std::string text, text_prompt, base_title;
    void UpdateTextTitle();
    void UpdateCursor();
    u64 last_mouse_motion_ms{}; ///< SDL_GetTicks of the last mouse motion (UpdateCursor)
    bool cursor_hidden{};
    bool deferred_fullscreen{};
    std::atomic<bool> shown{true};
    SDL_Window* window{};
    WindowSystemInfo window_info{};
#ifdef __ANDROID__
    void RefreshNativeWindow(bool renew);
    std::mutex native_mutex;
    void* native_window{};
    u64 native_generation{};
#endif
};

} // namespace Frontend
