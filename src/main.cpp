#include "app/AgentFrame.h"
#include "app/App.h"
#include "app/Theme.h"
#include "log/Log.h"
#include "overlay/InterfaceOutline.h"
#include "overlay/OverlayWindow.h"

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_win32.h"
#include "misc/freetype/imgui_freetype.h"

#include <Windows.h>
#include <ShlObj.h>
#include <gl/GL.h>

#include <cstdio>
#include <string>

// Forward-declared by ImGui's Win32 backend; the macro avoids dragging the
// backend's full header into this TU.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace
{

constexpr wchar_t kClassName[] = L"NXTDebuggerWindow";
constexpr wchar_t kTitle[]     = L"NXTDebugger";

struct WGLBoot
{
    HWND  hwnd = nullptr;
    HDC   dc   = nullptr;
    HGLRC rc   = nullptr;
};

using PFNWGLCREATECTXATTR = HGLRC(WINAPI *)(HDC, HGLRC, const int *);

constexpr int WGL_CONTEXT_MAJOR_VERSION_ARB = 0x2091;
constexpr int WGL_CONTEXT_MINOR_VERSION_ARB = 0x2092;
constexpr int WGL_CONTEXT_PROFILE_MASK_ARB  = 0x9126;
constexpr int WGL_CONTEXT_CORE_PROFILE_BIT  = 0x00000001;
constexpr int WGL_CONTEXT_FLAGS_ARB         = 0x2094;
constexpr int WGL_CONTEXT_DEBUG_BIT_ARB     = 0x00000001;

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l))
    {
        return 1;
    }
    switch (m)
    {
        case WM_SIZE:
            glViewport(0, 0, LOWORD(l), HIWORD(l));
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_SYSCOMMAND:
            if ((w & 0xFFF0) == SC_KEYMENU) return 0;
            break;
    }
    return DefWindowProcW(h, m, w, l);
}

bool RegisterWindowClass(HINSTANCE inst)
{
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    return RegisterClassExW(&wc) != 0;
}

int SetBasicPixelFormat(HDC dc)
{
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize        = sizeof(pfd);
    pfd.nVersion     = 1;
    pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType   = PFD_TYPE_RGBA;
    pfd.cColorBits   = 32;
    pfd.cDepthBits   = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType   = PFD_MAIN_PLANE;

    int idx = ChoosePixelFormat(dc, &pfd);
    if (!idx)
    {
        return 0;
    }
    if (!SetPixelFormat(dc, idx, &pfd))
    {
        return 0;
    }
    return idx;
}

bool BootWGL(WGLBoot &b)
{
    b.dc = GetDC(b.hwnd);
    if (!b.dc || !SetBasicPixelFormat(b.dc))
    {
        return false;
    }
    HGLRC legacy = wglCreateContext(b.dc);
    if (!legacy || !wglMakeCurrent(b.dc, legacy))
    {
        return false;
    }
    auto create = reinterpret_cast<PFNWGLCREATECTXATTR>(
        wglGetProcAddress("wglCreateContextAttribsARB"));
    if (!create)
    {
        b.rc = legacy;
        return true;  // fall back to legacy ctx (still good enough for ImGui)
    }
    const int attrs[] = {
        WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
        WGL_CONTEXT_MINOR_VERSION_ARB, 3,
        WGL_CONTEXT_PROFILE_MASK_ARB,  WGL_CONTEXT_CORE_PROFILE_BIT,
        0,
    };
    HGLRC core = create(b.dc, nullptr, attrs);
    if (!core)
    {
        b.rc = legacy;
        return true;
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(legacy);
    wglMakeCurrent(b.dc, core);
    b.rc = core;
    return true;
}

void ShutdownWGL(WGLBoot &b)
{
    if (b.rc)
    {
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(b.rc);
        b.rc = nullptr;
    }
    if (b.dc && b.hwnd)
    {
        ReleaseDC(b.hwnd, b.dc);
        b.dc = nullptr;
    }
}

// Resolve the persisted ImGui ini path. `outExisted` reports whether the file
// was already on disk — false means a first run, which gets the curated default
// dock layout instead of a restored (nonexistent) one.
std::string ResolveIniPath(bool *outExisted)
{
    if (outExisted)
    {
        *outExisted = false;
    }
    wchar_t local[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local)))
    {
        return "imgui.ini";
    }
    wchar_t dir[MAX_PATH];
    std::swprintf(dir, MAX_PATH, L"%s\\NXTDebugger", local);
    CreateDirectoryW(dir, nullptr);

    wchar_t path[MAX_PATH];
    std::swprintf(path, MAX_PATH, L"%s\\imgui.ini", dir);
    if (outExisted)
    {
        *outExisted = (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES);
    }

    char utf8[MAX_PATH * 2];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
    return utf8;
}

// Build an absolute path to the named Windows font (e.g. "segoeui.ttf"). Uses
// GetWindowsDirectoryW so a non-default Windows install root still resolves.
std::string ResolveWindowsFontPath(const wchar_t *fontFileName)
{
    wchar_t winDir[MAX_PATH];
    UINT got = GetWindowsDirectoryW(winDir, MAX_PATH);
    if (got == 0 || got >= MAX_PATH) return {};
    wchar_t path[MAX_PATH];
    std::swprintf(path, MAX_PATH, L"%s\\Fonts\\%s", winDir, fontFileName);
    char utf8[MAX_PATH * 2];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
    return utf8;
}

// Returns the DPI scale factor of the system. System DPI awareness is enough
// for a single-window tool — we don't need per-monitor reconfiguration.
float QuerySystemDpiScale()
{
    HDC screen = GetDC(nullptr);
    if (!screen) return 1.0f;
    int dpiX = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    return (dpiX > 0) ? static_cast<float>(dpiX) / 96.0f : 1.0f;
}

void InstallFreetypeFont(ImGuiIO &io, float dpiScale)
{
    io.Fonts->FontBuilderIO    = ImGuiFreeType::GetBuilderForFreeType();
    io.Fonts->FontBuilderFlags = ImGuiFreeTypeBuilderFlags_LightHinting;

    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH  = false;

    // Base size 16 looks crisp at 100% DPI; scale up linearly for hi-DPI.
    const float baseSize = 16.0f;
    const float pixSize  = baseSize * dpiScale;

    std::string segoe = ResolveWindowsFontPath(L"segoeui.ttf");
    if (!segoe.empty() &&
        io.Fonts->AddFontFromFileTTF(segoe.c_str(), pixSize, &cfg) != nullptr)
    {
        return;
    }
    // Fallback chain: Consolas (universal Windows install) → ImGui default.
    std::string consolas = ResolveWindowsFontPath(L"consola.ttf");
    if (!consolas.empty() &&
        io.Fonts->AddFontFromFileTTF(consolas.c_str(), pixSize, &cfg) != nullptr)
    {
        return;
    }
    io.Fonts->AddFontDefault();
}

// This is a /SUBSYSTEM:WINDOWS exe, usually launched by an automation client:
// report a bad command line on the parent's console (when there is one) rather
// than a MessageBox that would block the caller until someone clicks it.
void ReportUsageError(const std::wstring &msg)
{
    nxtdbg::log::LogError(msg.c_str());
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
    {
        return;
    }
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE)
    {
        const std::wstring line = L"nxt_debugger: " + msg + L"\n";
        char utf8[1024];
        int  n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, utf8, sizeof(utf8),
                                     nullptr, nullptr);
        DWORD written = 0;
        if (n > 1)
        {
            WriteFile(err, utf8, static_cast<DWORD>(n - 1), &written, nullptr);
        }
    }
    FreeConsole();
}

// Show the main window per --minimized / --hidden. SW_HIDE is honoured by not
// showing at all (the window was created without WS_VISIBLE).
void ShowMainWindow(HWND hwnd, int showCommand)
{
    if (showCommand == SW_HIDE)
    {
        return;
    }
    ShowWindow(hwnd, showCommand);
    if (showCommand == SW_SHOWMINNOACTIVE && !IsIconic(hwnd))
    {
        // A parent's STARTUPINFO can override the first ShowWindow; ask again.
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    }
    UpdateWindow(hwnd);
}

}  // namespace

int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int)
{
    nxtdbg::ctl::LaunchOptions options;
    std::wstring               optionError;
    if (!nxtdbg::ctl::ParseLaunchOptions(GetCommandLineW(), options, optionError))
    {
        ReportUsageError(optionError);
        return 2;
    }

    // System DPI awareness — the OS tells us the scale once at startup and
    // doesn't auto-blur our window. We size the font for that scale below.
    // Safe to call even on Windows versions without the API; the fallback
    // SetProcessDPIAware is on every Win10+ host.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);

    if (!RegisterWindowClass(inst))
    {
        MessageBoxW(nullptr, L"RegisterClassExW failed", kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    // Separate class for the transparent interface overlay (see overlay/).
    // Non-fatal if it fails — the overlay simply won't create.
    nxtdbg::overlay::RegisterWindowClass(inst);

    const float dpiScale = QuerySystemDpiScale();
    const int   winW = static_cast<int>(1480 * dpiScale);
    const int   winH = static_cast<int>(920  * dpiScale);

    WGLBoot boot{};
    boot.hwnd = CreateWindowExW(
        0, kClassName, kTitle, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, winW, winH,
        nullptr, nullptr, inst, nullptr);
    if (!boot.hwnd)
    {
        MessageBoxW(nullptr, L"CreateWindowExW failed", kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!BootWGL(boot))
    {
        MessageBoxW(nullptr, L"WGL bootstrap failed", kTitle, MB_OK | MB_ICONERROR);
        DestroyWindow(boot.hwnd);
        return 1;
    }

    ShowMainWindow(boot.hwnd, options.showCommand);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    bool iniExisted = false;
    static std::string iniPath = ResolveIniPath(&iniExisted);
    // A --hidden instance is headless in practice: it neither loads nor saves
    // the shared layout, so it cannot clobber the interactive instance's.
    io.IniFilename = options.shouldSaveLayout ? iniPath.c_str() : nullptr;
    if (!options.shouldSaveLayout)
    {
        iniExisted = false;
    }

    InstallFreetypeFont(io, dpiScale);

    ImGui_ImplWin32_Init(boot.hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");

    nxtdbg::log::LogInfo(L"NXTDebugger ready");
    nxtdbg::app::App app;
    app.Init();
    app.mainWindow = boot.hwnd;
    nxtdbg::ctl::StartControl(app, options);

    // First run (no saved layout) gets the curated default dock layout. Existing
    // users keep their saved arrangement and can re-apply via Window > Reset layout.
    if (!iniExisted)
    {
        app.requestDefaultLayout = true;
    }

    nxtdbg::overlay::OverlayWindow overlay{};

    bool running = true;
    while (running)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
            {
                running = false;
            }
        }
        if (!running) break;

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        app.Update();

        ImGui::Render();
        ImVec4 clear = ImGui::ColorConvertU32ToFloat4(nxtdbg::theme::kBg);
        glClearColor(clear.x, clear.y, clear.z, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SwapBuffers(boot.dc);

        // External interface overlay -- a separate transparent, click-through
        // window just above the game in z-order, with its own GL + ImGui
        // context. Lazily created when enabled, attached and there are boxes to
        // paint; destroyed when disabled or on a pid change. A client attached
        // during this frame waits for the next one: the view may still hold the
        // previous client's boxes. It reads app.interfaceView read-only (no pipe, no
        // RPC) and restores the main GL + ImGui current state before returning.
        if (app.overlayEnabled && nxtdbg::app::IsAgentFrameCurrent(app))
        {
            if (nxtdbg::overlay::IsCreated(overlay)
                && overlay.gamePid != app.session.Pid())
            {
                nxtdbg::overlay::Destroy(overlay);
            }
            if (!nxtdbg::overlay::IsCreated(overlay)
                && nxtdbg::overlay::HasVisibleBoxes(app.interfaceView))
            {
                if (!nxtdbg::overlay::Create(overlay, inst, app.session.Pid()))
                {
                    app.overlayEnabled = false;   // creation failed; stop retrying
                }
            }
            nxtdbg::overlay::RenderFrame(overlay, app);
        }
        else if (nxtdbg::overlay::IsCreated(overlay))
        {
            nxtdbg::overlay::Destroy(overlay);
        }

        // Minimized or hidden, SwapBuffers stops pacing the loop on vsync and
        // it would spin a core. The frame still runs -- the control pipe and
        // watches are serviced from App::Update -- just at ~60 Hz.
        if (IsIconic(boot.hwnd) || !IsWindowVisible(boot.hwnd))
        {
            Sleep(15);
        }
    }

    // The agent drops a connection's draws when it closes anyway; clearing first
    // means the boxes vanish now rather than when the pipe handle is reaped.
    nxtdbg::overlay::ClearAllLayers(app);
    nxtdbg::ctl::StopControl(app);

    if (nxtdbg::overlay::IsCreated(overlay))
    {
        nxtdbg::overlay::Destroy(overlay);
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    ShutdownWGL(boot);
    DestroyWindow(boot.hwnd);
    UnregisterClassW(kClassName, inst);
    nxtdbg::overlay::UnregisterWindowClass(inst);
    return 0;
}
