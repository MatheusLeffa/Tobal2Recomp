/*
 * Tobal 2 Recompiled: In-game ESC pause modal (Visual B: Dark Graphite + Amber/Red)
 * with confirmation dialogs for "Return to Launcher" and "Exit Game".
 *
 * Uses psxrecomp's official PsxMenuProvider contract (psx_menu_host.h) so no
 * changes or patches to the psxrecomp / recomp-ui submodules are needed.
 */
#if defined(__has_include)
#if __has_include("psx_menu_host.h") && __has_include("imgui.h") && defined(RECOMP_LAUNCHER)
#define TOBAL2_HAS_ESC_MENU 1
#endif
#endif

#if defined(TOBAL2_HAS_ESC_MENU)

#include "psx_menu_host.h"
#include "host_overlay.h"

#include "imgui.h"
#include "imgui_impl_opengl3.h"

#if defined(PSX_SDL3) || defined(LNG_SDL3)
#define TOBAL2_SDL3 1
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif
#endif

namespace {

enum class MenuPage {
    Main = 0,
    ConfirmLauncher = 1,
    ConfirmExit = 2,
};

std::mutex g_mu;
const PsxMenuHost* g_host = nullptr;
SDL_Window* g_sdl_window = nullptr;
int g_win_w = 0;
int g_win_h = 0;

extern "C" void debug_server_poll(void);

bool g_open = false;
bool g_paused = false;
MenuPage g_page = MenuPage::Main;
int g_main_sel = 0;     // 0 = Resume, 1 = Return to Launcher, 2 = Exit Game
int g_confirm_sel = 1;  // 0 = Confirm action, 1 = Cancel (safe default)

// Mouse state (in window coordinates, converted to framebuffer pixels in draw)
float g_mouse_win_x = -10000.0f;
float g_mouse_win_y = -10000.0f;
bool g_mouse_has_baseline = false;
bool g_mouse_moved = false;
bool g_mouse_down = false;
int g_mouse_pressed_idx = -1;
bool g_pending_click = false;
float g_click_win_x = -10000.0f;
float g_click_win_y = -10000.0f;

// Controller state (main thread)
unsigned g_pad_held = 0;
int g_axis_x_dir = 0;
int g_axis_y_dir = 0;

// GL / ImGui state (GL thread)
ImGuiContext* g_imgui_ctx = nullptr;
bool g_gl_ready = false;
ImFont* g_font_bold = nullptr;
ImFont* g_font_regular = nullptr;
uint64_t g_last_counter = 0;

// Relaunch-to-launcher flag handled after shutdown_runtime() via std::atexit.
volatile bool g_relaunch_to_launcher = false;
bool g_atexit_registered = false;

#if defined(_WIN32)
char* wide_to_utf8_alloc(const wchar_t* s) {
    if (!s) return nullptr;
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return nullptr;
    char* out = static_cast<char*>(std::malloc(static_cast<size_t>(n)));
    if (out && WideCharToMultiByte(CP_UTF8, 0, s, -1, out, n, nullptr, nullptr) <= 0) {
        std::free(out);
        return nullptr;
    }
    return out;
}

wchar_t* utf8_to_wide_alloc(const char* s) {
    if (!s) return nullptr;
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return nullptr;
    wchar_t* out = static_cast<wchar_t*>(std::malloc(sizeof(wchar_t) * static_cast<size_t>(n)));
    if (out && MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) <= 0) {
        std::free(out);
        return nullptr;
    }
    return out;
}
#endif

bool is_skip_launcher_arg(const char* arg) {
    if (!arg) return false;
    return std::strcmp(arg, "--no-launcher") == 0 ||
           std::strcmp(arg, "--skip-launcher") == 0;
}

void relaunch_to_launcher_atexit() {
    if (!g_relaunch_to_launcher) return;
    g_relaunch_to_launcher = false;

#if defined(_WIN32)
    _wputenv_s(L"PSX_NO_LAUNCHER", L"");
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc <= 0) return;

    std::vector<char*> owned;
    std::vector<const char*> filtered;
    owned.reserve(static_cast<size_t>(wargc) + 1);
    filtered.reserve(static_cast<size_t>(wargc) + 1);

    for (int i = 0; i < wargc; ++i) {
        char* u = wide_to_utf8_alloc(wargv[i]);
        if (!u) continue;
        owned.push_back(u);
        if (i > 0 && is_skip_launcher_arg(u)) continue;
        filtered.push_back(u);
    }
    LocalFree(wargv);

    filtered.push_back("--launcher");
    char* joined = psx_win_cmdline_join(static_cast<int>(filtered.size()), filtered.data());
    for (char* p : owned) std::free(p);
    if (!joined) return;

    wchar_t* wline = utf8_to_wide_alloc(joined);
    std::free(joined);
    if (!wline) return;

    DWORD cap = MAX_PATH;
    wchar_t* exe = nullptr;
    for (;;) {
        std::free(exe);
        exe = static_cast<wchar_t*>(std::malloc(sizeof(wchar_t) * cap));
        if (!exe) break;
        const DWORD got = GetModuleFileNameW(nullptr, exe, cap);
        if (got > 0 && got < cap) break;
        if (!got || cap >= 32768) {
            std::free(exe);
            exe = nullptr;
            break;
        }
        cap *= 2;
    }

    if (exe) {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::fflush(nullptr);
        if (CreateProcessW(exe, wline, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    std::free(wline);
    std::free(exe);
#else
    unsetenv("PSX_NO_LAUNCHER");
    std::vector<std::string> raw_args;
    char exe_path[4096] = {0};

#if defined(__APPLE__)
    {
        uint32_t cap = sizeof(exe_path);
        if (_NSGetExecutablePath(exe_path, &cap) != 0) exe_path[0] = '\0';
        int* pargc = _NSGetArgc();
        char*** pargv = _NSGetArgv();
        if (pargc && pargv && *pargv) {
            for (int i = 0; i < *pargc; ++i) {
                if ((*pargv)[i]) raw_args.emplace_back((*pargv)[i]);
            }
        }
    }
#elif defined(__linux__)
    {
        const ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
        exe_path[n > 0 ? n : 0] = '\0';
        if (FILE* f = std::fopen("/proc/self/cmdline", "rb")) {
            std::string cur;
            int ch;
            while ((ch = std::fgetc(f)) != EOF) {
                if (ch == '\0') {
                    raw_args.push_back(cur);
                    cur.clear();
                } else {
                    cur.push_back(static_cast<char>(ch));
                }
            }
            if (!cur.empty()) raw_args.push_back(cur);
            std::fclose(f);
        }
    }
#endif

    if (raw_args.empty() && exe_path[0]) raw_args.emplace_back(exe_path);
    if (raw_args.empty()) return;

    std::vector<std::string> kept;
    kept.reserve(raw_args.size() + 1);
    for (size_t i = 0; i < raw_args.size(); ++i) {
        if (i > 0 && is_skip_launcher_arg(raw_args[i].c_str())) continue;
        kept.push_back(raw_args[i]);
    }
    kept.emplace_back("--launcher");

    std::vector<char*> argv_exec;
    argv_exec.reserve(kept.size() + 1);
    for (std::string& s : kept) argv_exec.push_back(s.data());
    argv_exec.push_back(nullptr);

    struct itimerval off{};
    setitimer(ITIMER_REAL, &off, nullptr);
    setitimer(ITIMER_VIRTUAL, &off, nullptr);
    setitimer(ITIMER_PROF, &off, nullptr);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);

    std::fflush(nullptr);
    execv(exe_path[0] ? exe_path : argv_exec[0], argv_exec.data());
#endif
}

int current_item_count_locked() {
    return g_page == MenuPage::Main ? 3 : 2;
}

int& current_selection_locked() {
    return g_page == MenuPage::Main ? g_main_sel : g_confirm_sel;
}

void reset_pointer_baseline_locked() {
    g_mouse_has_baseline = false;
    g_mouse_moved = false;
    g_mouse_pressed_idx = -1;
}

void set_menu_open_locked(bool want_open) {
    if (want_open == g_open) return;
    g_open = want_open;
    reset_pointer_baseline_locked();
    g_mouse_down = false;
    g_pending_click = false;

    if (g_open) {
        g_page = MenuPage::Main;
        g_main_sel = 0;
        g_confirm_sel = 1;
        g_paused = false;
        if (g_host && g_host->set_paused) {
            g_paused = g_host->set_paused(1) != 0;
        }
    } else {
        if (g_paused && g_host && g_host->set_paused) {
            g_host->set_paused(0);
        }
        g_paused = false;
    }
}

void move_selection_locked(int delta) {
    const int count = current_item_count_locked();
    int& sel = current_selection_locked();
    sel = (sel + delta) % count;
    if (sel < 0) sel += count;
    g_mouse_moved = false;
}

void activate_item_locked(int idx) {
    if (!g_host) return;
    if (g_page == MenuPage::Main) {
        if (idx == 0) {
            set_menu_open_locked(false);
        } else if (idx == 1) {
            g_main_sel = 1;
            g_page = MenuPage::ConfirmLauncher;
            g_confirm_sel = 1;  // Safe default: Cancel
            reset_pointer_baseline_locked();
        } else if (idx == 2) {
            g_main_sel = 2;
            g_page = MenuPage::ConfirmExit;
            g_confirm_sel = 1;  // Safe default: Cancel
            reset_pointer_baseline_locked();
        }
    } else if (g_page == MenuPage::ConfirmLauncher) {
        if (idx == 0) {
            set_menu_open_locked(false);
            g_relaunch_to_launcher = true;
            g_host->request_exit(PSX_MENU_EXIT_QUIT);
        } else {
            g_page = MenuPage::Main;
            reset_pointer_baseline_locked();
        }
    } else if (g_page == MenuPage::ConfirmExit) {
        if (idx == 0) {
            set_menu_open_locked(false);
            g_relaunch_to_launcher = false;
            g_host->request_exit(PSX_MENU_EXIT_QUIT);
        } else {
            g_page = MenuPage::Main;
            reset_pointer_baseline_locked();
        }
    }
}

void handle_back_locked() {
    if (g_page != MenuPage::Main) {
        g_page = MenuPage::Main;
        reset_pointer_baseline_locked();
    } else {
        set_menu_open_locked(false);
    }
}

int p_attach(void*, void* sdl_window, void*, const PsxMenuHost* host) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!host || host->abi_version != PSX_MENU_ABI_VERSION) return 0;
    if (!g_atexit_registered) {
        std::atexit(relaunch_to_launcher_atexit);
        g_atexit_registered = true;
    }
    g_host = host;
    g_sdl_window = static_cast<SDL_Window*>(sdl_window);
    g_win_w = 0;
    g_win_h = 0;
    if (g_sdl_window) {
        SDL_GetWindowSize(g_sdl_window, &g_win_w, &g_win_h);
    }
    g_open = false;
    g_paused = false;
    g_page = MenuPage::Main;
    g_main_sel = 0;
    g_confirm_sel = 1;
    g_pad_held = 0;
    return 1;
}

int p_event(void*, const void* raw_ev) {
    if (!raw_ev) return 0;
    const SDL_Event& e = *static_cast<const SDL_Event*>(raw_ev);
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_host) return 0;

#if defined(TOBAL2_SDL3)
    if (e.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Keycode k = e.key.key;
        const SDL_Keymod mod = e.key.mod;
        const bool has_sys_mod = (mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;

        if (!g_open) {
            if (!e.key.repeat && !has_sys_mod && k == SDLK_ESCAPE) {
                set_menu_open_locked(true);
                return 1;
            }
            return 0;
        }

        if (!e.key.repeat && (k == SDLK_ESCAPE || k == SDLK_BACKSPACE)) {
            handle_back_locked();
            return 1;
        }
        if (k == SDLK_UP || k == SDLK_LEFT || k == SDLK_W || k == SDLK_A) {
            move_selection_locked(-1);
        } else if (k == SDLK_DOWN || k == SDLK_RIGHT || k == SDLK_S || k == SDLK_D) {
            move_selection_locked(+1);
        } else if (!e.key.repeat &&
                   (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE)) {
            activate_item_locked(current_selection_locked());
        }
        return 1;
    }

    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        const unsigned btn = static_cast<unsigned>(e.gbutton.button);
        const unsigned bit = btn < 31u ? (1u << btn) : 0u;
        const bool down = (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        const unsigned before = g_pad_held;
        g_pad_held = down ? (g_pad_held | bit) : (g_pad_held & ~bit);

        constexpr unsigned kChord =
            (1u << SDL_GAMEPAD_BUTTON_BACK) | (1u << SDL_GAMEPAD_BUTTON_LEFT_STICK);
        const bool chord_just_pressed =
            down && (g_pad_held & kChord) == kChord && (before & kChord) != kChord;
        const bool guide_just_pressed = down && (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE);

        if (!g_open) {
            if (chord_just_pressed || guide_just_pressed) {
                set_menu_open_locked(true);
                return 1;
            }
            return 0;
        }

        if (chord_just_pressed || guide_just_pressed) {
            set_menu_open_locked(false);
            return 1;
        }
        if (down) {
            switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP:
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
                move_selection_locked(-1);
                break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
                move_selection_locked(+1);
                break;
            case SDL_GAMEPAD_BUTTON_SOUTH:
                activate_item_locked(current_selection_locked());
                break;
            case SDL_GAMEPAD_BUTTON_EAST:
                handle_back_locked();
                break;
            case SDL_GAMEPAD_BUTTON_START:
                if (g_page == MenuPage::Main) set_menu_open_locked(false);
                break;
            default:
                break;
            }
        }
        return 1;
    }

    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            const int v = e.gaxis.value;
            int& prev_dir = (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) ? g_axis_y_dir : g_axis_x_dir;
            if (v < -24000) {
                if (prev_dir != -1) {
                    prev_dir = -1;
                    if (g_open) move_selection_locked(-1);
                }
            } else if (v > 24000) {
                if (prev_dir != +1) {
                    prev_dir = +1;
                    if (g_open) move_selection_locked(+1);
                }
            } else if (v > -12000 && v < 12000) {
                prev_dir = 0;
            }
        }
        return g_open ? 1 : 0;
    }

    if (!g_open) return 0;

    if (g_sdl_window) {
        SDL_GetWindowSize(g_sdl_window, &g_win_w, &g_win_h);
    }

    if (e.type == SDL_EVENT_MOUSE_MOTION) {
        if (!g_mouse_has_baseline) {
            g_mouse_win_x = e.motion.x;
            g_mouse_win_y = e.motion.y;
            g_mouse_has_baseline = true;
        } else if (std::fabs(e.motion.x - g_mouse_win_x) >= 1.5f ||
                   std::fabs(e.motion.y - g_mouse_win_y) >= 1.5f) {
            g_mouse_win_x = e.motion.x;
            g_mouse_win_y = e.motion.y;
            g_mouse_moved = true;
        }
        return 1;
    }
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (e.button.button == SDL_BUTTON_LEFT) {
            g_mouse_win_x = e.button.x;
            g_mouse_win_y = e.button.y;
            g_mouse_moved = true;
            g_mouse_down = true;
        } else if (e.button.button == SDL_BUTTON_RIGHT) {
            handle_back_locked();
        }
        return 1;
    }
    if (e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (e.button.button == SDL_BUTTON_LEFT && g_mouse_down) {
            g_mouse_down = false;
            g_click_win_x = e.button.x;
            g_click_win_y = e.button.y;
            g_pending_click = true;
        }
        return 1;
    }

    switch (e.type) {
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_MOUSE_WHEEL:
        return 1;
    default:
        return 0;
    }
#else
    // SDL2 compatibility path
    if (e.type == SDL_KEYDOWN) {
        const SDL_Keycode k = e.key.keysym.sym;
        const Uint16 mod = e.key.keysym.mod;
        const bool has_sys_mod = (mod & (KMOD_ALT | KMOD_CTRL | KMOD_GUI)) != 0;

        if (!g_open) {
            if (!e.key.repeat && !has_sys_mod && k == SDLK_ESCAPE) {
                set_menu_open_locked(true);
                return 1;
            }
            return 0;
        }

        if (!e.key.repeat && (k == SDLK_ESCAPE || k == SDLK_BACKSPACE)) {
            handle_back_locked();
            return 1;
        }
        if (k == SDLK_UP || k == SDLK_LEFT || k == SDLK_w || k == SDLK_a) {
            move_selection_locked(-1);
        } else if (k == SDLK_DOWN || k == SDLK_RIGHT || k == SDLK_s || k == SDLK_d) {
            move_selection_locked(+1);
        } else if (!e.key.repeat &&
                   (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE)) {
            activate_item_locked(current_selection_locked());
        }
        return 1;
    }

    if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
        const unsigned btn = static_cast<unsigned>(e.cbutton.button);
        const unsigned bit = btn < 31u ? (1u << btn) : 0u;
        const bool down = (e.type == SDL_CONTROLLERBUTTONDOWN);
        const unsigned before = g_pad_held;
        g_pad_held = down ? (g_pad_held | bit) : (g_pad_held & ~bit);

        constexpr unsigned kChord =
            (1u << SDL_CONTROLLER_BUTTON_BACK) | (1u << SDL_CONTROLLER_BUTTON_LEFTSTICK);
        const bool chord_just_pressed =
            down && (g_pad_held & kChord) == kChord && (before & kChord) != kChord;
        const bool guide_just_pressed = down && (e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE);

        if (!g_open) {
            if (chord_just_pressed || guide_just_pressed) {
                set_menu_open_locked(true);
                return 1;
            }
            return 0;
        }

        if (chord_just_pressed || guide_just_pressed) {
            set_menu_open_locked(false);
            return 1;
        }
        if (down) {
            switch (e.cbutton.button) {
            case SDL_CONTROLLER_BUTTON_DPAD_UP:
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                move_selection_locked(-1);
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                move_selection_locked(+1);
                break;
            case SDL_CONTROLLER_BUTTON_A:
                activate_item_locked(current_selection_locked());
                break;
            case SDL_CONTROLLER_BUTTON_B:
                handle_back_locked();
                break;
            case SDL_CONTROLLER_BUTTON_START:
                if (g_page == MenuPage::Main) set_menu_open_locked(false);
                break;
            default:
                break;
            }
        }
        return 1;
    }

    if (!g_open) return 0;

    if (g_sdl_window) {
        SDL_GetWindowSize(g_sdl_window, &g_win_w, &g_win_h);
    }

    if (e.type == SDL_MOUSEMOTION) {
        const float nx = static_cast<float>(e.motion.x);
        const float ny = static_cast<float>(e.motion.y);
        if (!g_mouse_has_baseline) {
            g_mouse_win_x = nx;
            g_mouse_win_y = ny;
            g_mouse_has_baseline = true;
        } else if (std::fabs(nx - g_mouse_win_x) >= 1.5f ||
                   std::fabs(ny - g_mouse_win_y) >= 1.5f) {
            g_mouse_win_x = nx;
            g_mouse_win_y = ny;
            g_mouse_moved = true;
        }
        return 1;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN) {
        if (e.button.button == SDL_BUTTON_LEFT) {
            g_mouse_win_x = static_cast<float>(e.button.x);
            g_mouse_win_y = static_cast<float>(e.button.y);
            g_mouse_moved = true;
            g_mouse_down = true;
        } else if (e.button.button == SDL_BUTTON_RIGHT) {
            handle_back_locked();
        }
        return 1;
    }
    if (e.type == SDL_MOUSEBUTTONUP) {
        if (e.button.button == SDL_BUTTON_LEFT && g_mouse_down) {
            g_mouse_down = false;
            g_click_win_x = static_cast<float>(e.button.x);
            g_click_win_y = static_cast<float>(e.button.y);
            g_pending_click = true;
        }
        return 1;
    }

    switch (e.type) {
    case SDL_KEYUP:
    case SDL_TEXTINPUT:
    case SDL_CONTROLLERAXISMOTION:
    case SDL_MOUSEWHEEL:
        return 1;
    default:
        return 0;
    }
#endif
}

int p_is_open(void*) {
#if defined(PSX_NO_DEBUG_TOOLS)
    debug_server_poll();
#endif
    std::lock_guard<std::mutex> lk(g_mu);
    return g_open ? 1 : 0;
}

void p_set_open(void*, int open) {
    std::lock_guard<std::mutex> lk(g_mu);
    set_menu_open_locked(open != 0);
}

void ensure_fonts_loaded() {
    ImGuiIO& io = ImGui::GetIO();
    if (g_font_bold && g_font_regular) return;

    std::string assets = (g_host && g_host->assets_dir) ? g_host->assets_dir : "";
    if (!assets.empty() && assets.back() != '/' && assets.back() != '\\') {
        assets.push_back('/');
    }
    const std::string bold_path = assets + "fonts/LatoLatin-Bold.ttf";
    const std::string reg_path = assets + "fonts/LatoLatin-Regular.ttf";

    ImFontConfig cfg_bold;
    cfg_bold.OversampleH = 3;
    cfg_bold.OversampleV = 2;
    cfg_bold.PixelSnapH = false;

    ImFontConfig cfg_reg;
    cfg_reg.OversampleH = 3;
    cfg_reg.OversampleV = 2;
    cfg_reg.PixelSnapH = false;

    static const ImWchar k_glyph_ranges[] = {
        0x0020, 0x00FF,  // Basic Latin + Latin-1 Supplement
        0x2010, 0x2027,  // General Punctuation (includes U+2022 bullet •)
        0,
    };

    if (FILE* fb = std::fopen(bold_path.c_str(), "rb")) {
        std::fclose(fb);
        g_font_bold = io.Fonts->AddFontFromFileTTF(bold_path.c_str(), 44.0f, &cfg_bold, k_glyph_ranges);
    }
    if (FILE* fr = std::fopen(reg_path.c_str(), "rb")) {
        std::fclose(fr);
        g_font_regular = io.Fonts->AddFontFromFileTTF(reg_path.c_str(), 32.0f, &cfg_reg, k_glyph_ranges);
    }

    if (!g_font_bold && !g_font_regular) {
        ImFont* def = io.Fonts->AddFontDefault();
        g_font_bold = def;
        g_font_regular = def;
    } else if (!g_font_bold) {
        g_font_bold = g_font_regular;
    } else if (!g_font_regular) {
        g_font_regular = g_font_bold;
    }
}

ImVec2 measure_text(ImFont* font, float size_px, const char* text) {
    if (!font) return ImGui::CalcTextSize(text);
    return font->CalcTextSizeA(size_px, 10000.0f, 0.0f, text);
}

void p_draw(void*, int fb_w, int fb_h) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_open || fb_w <= 0 || fb_h <= 0) return;

    ImGuiContext* prev = ImGui::GetCurrentContext();
    if (!g_imgui_ctx) {
        g_imgui_ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(g_imgui_ctx);
        ImGui::GetIO().IniFilename = nullptr;
        ensure_fonts_loaded();
    }
    ImGui::SetCurrentContext(g_imgui_ctx);
    if (!g_gl_ready) g_gl_ready = ImGui_ImplOpenGL3_Init(nullptr);
    if (!g_gl_ready) {
        ImGui::SetCurrentContext(prev);
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(fb_w), static_cast<float>(fb_h));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    const uint64_t now = SDL_GetPerformanceCounter();
    const uint64_t freq = SDL_GetPerformanceFrequency();
    io.DeltaTime = (g_last_counter && now > g_last_counter && freq)
                       ? static_cast<float>(static_cast<double>(now - g_last_counter) /
                                            static_cast<double>(freq))
                       : (1.0f / 60.0f);
    g_last_counter = now;

    // Map window logical coordinates to framebuffer pixel coordinates for crisp HiDPI mouse clicks
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    if (g_win_w > 0 && g_win_h > 0) {
        scale_x = static_cast<float>(fb_w) / static_cast<float>(g_win_w);
        scale_y = static_cast<float>(fb_h) / static_cast<float>(g_win_h);
    }
    const float mx = g_mouse_win_x * scale_x;
    const float my = g_mouse_win_y * scale_y;
    const float cx_click = g_click_win_x * scale_x;
    const float cy_click = g_click_win_y * scale_y;

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float s = std::clamp(static_cast<float>(fb_h) / 720.0f, 0.72f, 3.0f);

    // 1. Dimmed arena backdrop (48% dark scrim)
    dl->AddRectFilled(ImVec2(0.0f, 0.0f),
                      ImVec2(static_cast<float>(fb_w), static_cast<float>(fb_h)),
                      IM_COL32(6, 6, 10, 128));

    // Content strings for active page
    const char* title = "Tobal 2 Recompiled";
    const char* subtitle = "Paused";
    const char* footer = "Esc: Resume   \xE2\x80\xA2   Enter / Cross: Select";
    const char* labels[3] = {"Resume", "Return to Launcher", "Exit Game"};
    int btn_count = 3;

    if (g_page == MenuPage::ConfirmLauncher) {
        title = "Return to Launcher?";
        subtitle = "Any unsaved progress will be lost.";
        footer = "Esc / Circle: Back   \xE2\x80\xA2   Enter / Cross: Confirm";
        labels[0] = "Return to Launcher";
        labels[1] = "Cancel";
        btn_count = 2;
    } else if (g_page == MenuPage::ConfirmExit) {
        title = "Exit Game?";
        subtitle = "Any unsaved progress will be lost.";
        footer = "Esc / Circle: Back   \xE2\x80\xA2   Enter / Cross: Confirm";
        labels[0] = "Exit Game";
        labels[1] = "Cancel";
        btn_count = 2;
    }

    const float title_px = std::round(22.0f * s);
    const float sub_px = std::round(13.5f * s);
    const float btn_font_px = std::round(15.5f * s);
    const float foot_px = std::round(12.0f * s);

    const float card_w = std::round(344.0f * s);
    const float pad_x = std::round(24.0f * s);
    const float pad_top = std::round(22.0f * s);
    const float pad_bot = std::round(18.0f * s);
    const float accent_bar_h = std::round(3.0f * s);
    const float btn_h = std::round(42.0f * s);
    const float btn_gap = std::round(10.0f * s);

    const ImVec2 title_sz = measure_text(g_font_bold, title_px, title);
    const ImVec2 sub_sz = measure_text(g_font_regular, sub_px, subtitle);
    const ImVec2 foot_sz = measure_text(g_font_regular, foot_px, footer);

    const float header_h = title_sz.y + std::round(5.0f * s) + sub_sz.y;
    const float buttons_block_h =
        static_cast<float>(btn_count) * btn_h + static_cast<float>(btn_count - 1) * btn_gap;
    const float card_h = std::round(pad_top + header_h + std::round(20.0f * s) +
                                    buttons_block_h + std::round(18.0f * s) + foot_sz.y + pad_bot);

    const float card_x = std::round((static_cast<float>(fb_w) - card_w) * 0.5f);
    const float card_y = std::round((static_cast<float>(fb_h) - card_h) * 0.5f);
    const ImVec2 cmin(card_x, card_y);
    const ImVec2 cmax(card_x + card_w, card_y + card_h);
    const float card_round = std::round(14.0f * s);

    // 2. Soft drop shadow behind card
    for (int ring = 3; ring >= 1; --ring) {
        const float expand = static_cast<float>(ring) * 4.5f * s;
        const float y_off = static_cast<float>(ring) * 2.0f * s;
        const int alpha = (ring == 1) ? 72 : (ring == 2 ? 40 : 18);
        dl->AddRectFilled(ImVec2(cmin.x - expand, cmin.y - expand + y_off),
                          ImVec2(cmax.x + expand, cmax.y + expand + y_off),
                          IM_COL32(0, 0, 0, alpha), card_round + expand * 0.6f);
    }

    // 3. Visual B Graphite card surface (#141418) + subtle warm header sheen + amber-red border (#D94E34)
    dl->AddRectFilled(cmin, cmax, IM_COL32(20, 20, 24, 246), card_round);
    dl->AddRectFilled(cmin, ImVec2(cmax.x, cmin.y + pad_top + header_h + std::round(12.0f * s)),
                      IM_COL32(217, 78, 52, 16), card_round, ImDrawFlags_RoundCornersTop);

    // Small warm Tobal 2 accent pill above title
    const float pill_w = std::round(38.0f * s);
    const float pill_x = std::round(card_x + (card_w - pill_w) * 0.5f);
    const float pill_y = std::round(card_y + 11.0f * s);
    dl->AddRectFilled(ImVec2(pill_x, pill_y), ImVec2(pill_x + pill_w, pill_y + accent_bar_h),
                      IM_COL32(236, 108, 46, 235), accent_bar_h * 0.5f);

    dl->AddRect(cmin, cmax, IM_COL32(217, 78, 52, 205), card_round, 0,
                std::max(1.0f, std::round(1.5f * s)));

    // 4. Header text
    float cur_y = card_y + pad_top;
    dl->AddText(g_font_bold, title_px,
                ImVec2(std::round(card_x + (card_w - title_sz.x) * 0.5f), cur_y),
                IM_COL32(245, 245, 248, 255), title);
    cur_y += title_sz.y + std::round(5.0f * s);

    const ImU32 sub_col = (g_page == MenuPage::Main)
                              ? IM_COL32(158, 162, 174, 255)
                              : IM_COL32(226, 174, 152, 240);
    dl->AddText(g_font_regular, sub_px,
                ImVec2(std::round(card_x + (card_w - sub_sz.x) * 0.5f), cur_y),
                sub_col, subtitle);
    cur_y += sub_sz.y + std::round(20.0f * s);

    // 5. Buttons & Mouse hit-testing
    int& active_sel = current_selection_locked();
    const float btn_x0 = card_x + pad_x;
    const float btn_x1 = card_x + card_w - pad_x;
    const float btn_round = std::round(9.0f * s);

    int clicked_action = -1;
    for (int i = 0; i < btn_count; ++i) {
        const float by0 = std::round(cur_y + static_cast<float>(i) * (btn_h + btn_gap));
        const float by1 = by0 + btn_h;

        const bool hovered = (mx >= btn_x0 && mx <= btn_x1 && my >= by0 && my <= by1);
        if (g_mouse_moved && hovered) {
            active_sel = i;
        }
        if (g_mouse_down && g_mouse_pressed_idx < 0 && hovered) {
            g_mouse_pressed_idx = i;
        }
        if (g_pending_click &&
            cx_click >= btn_x0 && cx_click <= btn_x1 && cy_click >= by0 && cy_click <= by1) {
            if (g_mouse_pressed_idx < 0 || g_mouse_pressed_idx == i) {
                clicked_action = i;
            }
        }

        const bool selected = (active_sel == i);
        const bool held = selected && g_mouse_down && hovered;
        const ImVec2 bmin(btn_x0, by0);
        const ImVec2 bmax(btn_x1, by1);

        if (selected) {
            // Soft warm outer glow
            const float g_exp = std::round(2.5f * s);
            dl->AddRect(ImVec2(bmin.x - g_exp, bmin.y - g_exp),
                        ImVec2(bmax.x + g_exp, bmax.y + g_exp),
                        IM_COL32(240, 108, 44, 58), btn_round + g_exp, 0,
                        std::max(1.0f, std::round(2.0f * s)));

            // Warm Amber-Crimson fill matching Visual B
            const ImU32 fill_col = held ? IM_COL32(188, 62, 32, 255) : IM_COL32(226, 94, 42, 255);
            dl->AddRectFilled(bmin, bmax, fill_col, btn_round);

            // Top glossy amber highlight half (rounded top corners only)
            if (!held) {
                dl->AddRectFilled(bmin, ImVec2(bmax.x, std::round((by0 + by1) * 0.52f)),
                                  IM_COL32(255, 178, 96, 46), btn_round,
                                  ImDrawFlags_RoundCornersTop);
            }

            dl->AddRect(bmin, bmax, IM_COL32(255, 166, 102, 240), btn_round, 0,
                        std::max(1.0f, std::round(1.5f * s)));
        } else {
            // Unselected dark slate button
            dl->AddRectFilled(bmin, bmax, IM_COL32(31, 33, 41, 242), btn_round);
            dl->AddRect(bmin, bmax, IM_COL32(58, 61, 74, 220), btn_round, 0,
                        std::max(1.0f, std::round(1.0f * s)));
        }

        const ImVec2 lsz = measure_text(g_font_bold, btn_font_px, labels[i]);
        const ImU32 text_col = selected ? IM_COL32(255, 255, 255, 255) : IM_COL32(226, 228, 236, 245);
        dl->AddText(g_font_bold, btn_font_px,
                    ImVec2(std::round((btn_x0 + btn_x1 - lsz.x) * 0.5f),
                           std::round((by0 + by1 - lsz.y) * 0.5f)),
                    text_col, labels[i]);
    }

    if (!g_mouse_down) g_mouse_pressed_idx = -1;
    g_mouse_moved = false;
    if (g_pending_click) {
        g_pending_click = false;
        g_mouse_pressed_idx = -1;
    }

    // 6. Footer shortcut hint
    const float foot_y = card_y + card_h - pad_bot - foot_sz.y;
    dl->AddText(g_font_regular, foot_px,
                ImVec2(std::round(card_x + (card_w - foot_sz.x) * 0.5f), std::round(foot_y)),
                IM_COL32(138, 142, 156, 235), footer);

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(prev);

    if (clicked_action >= 0) {
        activate_item_locked(clicked_action);
    }
}

void p_detach(void*) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_paused && g_host && g_host->set_paused) {
        g_host->set_paused(0);
    }
    g_paused = false;
    g_open = false;

    if (g_imgui_ctx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_imgui_ctx);
        if (g_gl_ready) ImGui_ImplOpenGL3_Shutdown();
        ImGui::DestroyContext(g_imgui_ctx);
        ImGui::SetCurrentContext(prev == g_imgui_ctx ? nullptr : prev);
        g_imgui_ctx = nullptr;
        g_gl_ready = false;
        g_font_bold = nullptr;
        g_font_regular = nullptr;
        g_last_counter = 0;
    }
    g_host = nullptr;
    g_sdl_window = nullptr;
}

const PsxMenuProvider g_tobal2_esc_provider = {
    PSX_MENU_ABI_VERSION,
    "tobal2-esc-menu",
    nullptr,
    p_attach,
    p_event,
    p_is_open,
    p_set_open,
    p_draw,
    p_detach,
};

struct RegisterTobal2EscMenu {
    RegisterTobal2EscMenu() {
        psx_menu_set_provider(&g_tobal2_esc_provider);
    }
} g_register_tobal2_esc_menu;

}  // namespace

#endif  // TOBAL2_HAS_ESC_MENU
