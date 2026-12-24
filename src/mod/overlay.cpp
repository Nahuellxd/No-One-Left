#include "mod/overlay.h"
#include "mod/log.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sapi.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <deque>

namespace coop {

namespace {
struct Shared {
    std::mutex mu;
    std::wstring prompt, status, notice, held, flight;   // held: the latest notice from before the player was in game
    float progress = -1;
    ThrowMode throwMode=ThrowMode::Off;
    std::wstring throwFeedback=L"Captura apagada. Inicia la prueba en Historia.";
    ULONGLONG throwToastUntil=0;
    ULONGLONG noticeUntil = 0, flightUntil = 0;
    std::deque<std::wstring> speech;
} g;

OverlayOptions g_opt;
std::atomic<bool> g_run{false};
std::atomic<bool> g_inGame{false};
// Heap-allocated and never destroyed: a joinable std::thread destroyed during process
// exit calls std::terminate (the second dump after every game crash).
std::thread* g_thread = nullptr;
HWND g_wnd = nullptr;


// Owned Win32 developer panel; no renderer or input hooks added.
HWND g_console = nullptr, g_edit = nullptr, g_output = nullptr, g_game = nullptr;
WNDPROC g_editProc = nullptr;
std::deque<std::wstring> g_history;
size_t g_historyPos = 0;
std::vector<std::string> g_commands;
std::wstring g_lastOutput, g_lastFeedback;
HWND g_throwText=nullptr;
std::vector<ThrowAction> g_actions;
constexpr int kThrowButtonBase=410;
struct ThrowButton { ThrowAction action; const wchar_t* label; int x,y,w; };
constexpr std::array kThrowButtons{
    ThrowButton{ThrowAction::Start,L"Iniciar captura",8,8,135},
    ThrowButton{ThrowAction::Wall,L"Marcar pared",150,8,130},
    ThrowButton{ThrowAction::Open,L"Marcar abierto",287,8,130},
    ThrowButton{ThrowAction::Finish,L"Finalizar captura",424,8,150},
    ThrowButton{ThrowAction::FlightOn,L"Activar FlightSync",8,42,150},
    ThrowButton{ThrowAction::FlightOff,L"Apagar FlightSync",165,42,150},
    ThrowButton{ThrowAction::Path,L"Informe de codigo",322,42,144},
    ThrowButton{ThrowAction::Candidate,L"Informe candidato",473,42,150}
};
void UpdateThrowButtons() {
    if (!g_console || !g_throwText) return;
    ThrowMode mode;std::wstring text;
    {std::lock_guard lock(g.mu);mode=g.throwMode;text=g.throwFeedback;}
    for (size_t i=0;i<kThrowButtons.size();++i)
        EnableWindow(GetDlgItem(g_console,kThrowButtonBase+static_cast<int>(i)),ThrowActionEnabled(mode,kThrowButtons[i].action));
    if (text!=g_lastFeedback) {
        g_lastFeedback=text;SetWindowTextW(g_throwText,text.c_str());
    }
}
void CloseConsole(bool restore) {
    if (g_console) ShowWindow(g_console, SW_HIDE);
    if (restore && g_game && IsWindow(g_game)) SetForegroundWindow(g_game);
}
LRESULT CALLBACK ConsoleEditProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN) {
        if (wp == VK_ESCAPE || wp == VK_F8) { CloseConsole(true); return 0; }
        if (wp == VK_RETURN) {
            wchar_t buf[1024]{}; GetWindowTextW(w, buf, 1024);
            if (*buf) {
                char utf[4096]{};
                if (WideCharToMultiByte(CP_UTF8, 0, buf, -1, utf, sizeof(utf), nullptr, nullptr)) {
                    std::lock_guard lk(g.mu);
                    if (g_commands.size() < 64) g_commands.emplace_back(utf);
                }
                g_history.emplace_back(buf); if (g_history.size() > 50) g_history.pop_front();
                g_historyPos = g_history.size(); SetWindowTextW(w, L"");
            }
            return 0;
        }
        if (wp == VK_UP || wp == VK_DOWN) {
            if (wp == VK_UP && g_historyPos > 0) --g_historyPos;
            if (wp == VK_DOWN && g_historyPos < g_history.size()) ++g_historyPos;
            SetWindowTextW(w, g_historyPos < g_history.size() ? g_history[g_historyPos].c_str() : L"");
            SendMessageW(w, EM_SETSEL, -1, -1); return 0;
        }
    }
    if (m == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    return CallWindowProcW(g_editProc, w, m, wp, lp);
}
LRESULT CALLBACK ConsoleProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_CLOSE) { CloseConsole(true); return 0; }
    if (m==WM_COMMAND && HIWORD(wp)==BN_CLICKED && lp && IsWindowVisible(w)) {
        const auto id=static_cast<unsigned>(LOWORD(wp));
        if (id>=kThrowButtonBase && id-kThrowButtonBase<kThrowButtons.size() &&
            GetDlgItem(w,id)==reinterpret_cast<HWND>(lp)) {
            const auto a=kThrowButtons[id-kThrowButtonBase].action;
            {
                std::lock_guard lock(g.mu);
                if (!ThrowActionEnabled(g.throwMode,a) || g_actions.size()>=16) return 0;
                g_actions.push_back(a);
            }
            if (a==ThrowAction::FlightOn || a==ThrowAction::FlightOff) CloseConsole(true);
            else if (g_edit) SetFocus(g_edit);
            return 0;
        }
    }
    if (m == WM_SETFOCUS && g_edit) { SetFocus(g_edit); return 0; }
    return DefWindowProcW(w,m,wp,lp);
}
void OpenConsole(HWND game) {
    if (!game) return;
    g_game = game;
    if (!g_console) {
        WNDCLASSW wc{}; wc.lpfnWndProc = ConsoleProc; wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"TLOU2CoopConsole"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW+1); RegisterClassW(&wc);
        g_console = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"TLOU2 Co-op | Pruebas de lanzables | F8 para cerrar", WS_POPUP | WS_CAPTION | WS_SYSMENU, 0,0,760,440,game,nullptr,wc.hInstance,nullptr);
        if (!g_console) return;
        g_output = CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL,8,111,728,230,g_console,nullptr,wc.hInstance,nullptr);
        g_edit = CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,8,351,728,28,g_console,nullptr,wc.hInstance,nullptr);
        bool ok=g_edit && g_output;
        for (size_t i=0;i<kThrowButtons.size();++i) {
            const auto& b=kThrowButtons[i];
            const auto button=CreateWindowExW(0,L"BUTTON",b.label,WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,
                b.x,b.y,b.w,28,g_console,reinterpret_cast<HMENU>(static_cast<INT_PTR>(kThrowButtonBase+i)),wc.hInstance,nullptr);
            if (button) SendMessageW(button,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);
            else ok=false;
        }
        g_throwText=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|WS_VISIBLE|SS_NOPREFIX,8,79,728,27,g_console,nullptr,wc.hInstance,nullptr);
        if (!ok || !g_throwText) { DestroyWindow(g_console); g_console=g_edit=g_output=g_throwText=nullptr; return; }
        SendMessageW(g_throwText,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);
        g_lastFeedback.clear();
        UpdateThrowButtons();
        SendMessageW(g_edit, EM_SETLIMITTEXT, 1023,0);
        SendMessageW(g_output, EM_SETLIMITTEXT, 200000,0);
        SendMessageW(g_edit, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(ANSI_FIXED_FONT)),TRUE);
        SendMessageW(g_output, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(ANSI_FIXED_FONT)),TRUE);
        g_editProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_edit,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(ConsoleEditProc)));
    }
    RECT r{}; GetWindowRect(game,&r);
    SetWindowPos(g_console,HWND_TOPMOST,r.left+20,r.top+45,0,0,SWP_NOSIZE|SWP_SHOWWINDOW);
    SetForegroundWindow(g_console); SetFocus(g_edit);
}
void UpdateConsole(HWND game) {
    static bool wasDown = false;
    bool down = (GetAsyncKeyState(VK_F8)&0x8000)!=0;
    HWND fg = GetForegroundWindow();
    if (down && !wasDown && fg == game && g_inGame && game) OpenConsole(game);
    wasDown = down;
    fg = GetForegroundWindow();
    if (!g_console || !IsWindowVisible(g_console)) return;
    if (!g_inGame || !game || IsIconic(game) || (fg != game && fg != g_console)) { CloseConsole(false); return; }
    UpdateThrowButtons();
    std::wstring out;
    for (const auto& line : LogRecentLines()) {
        for (unsigned char c : line) { if (c == '\n') out += L'\r'; out += static_cast<wchar_t>(c); }
    }
    if (out != g_lastOutput) {
        g_lastOutput = out; SetWindowTextW(g_output,out.c_str());
        SendMessageW(g_output,EM_SETSEL,-1,-1); SendMessageW(g_output,EM_SCROLLCARET,0,0);
    }
}

HWND FindGameWindow() {
    struct Ctx { DWORD pid; HWND best; } ctx{GetCurrentProcessId(), nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        if (pid == c->pid && h != g_wnd && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) { c->best = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

void Paint(HWND w) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    RECT rc; GetClientRect(w, &rc);
    HBRUSH key = CreateSolidBrush(RGB(255, 0, 255));
    FillRect(dc, &rc, key);
    DeleteObject(key);

    std::wstring prompt, status, notice, flight, throwToast; float progress;
    {
        std::lock_guard lk(g.mu);
        prompt = g.prompt; status = g.status; progress = g.progress;
        if (GetTickCount64() < g.noticeUntil) notice = g.notice;
        if (GetTickCount64() < g.flightUntil) flight = g.flight;
        if (GetTickCount64() < g.throwToastUntil) throwToast=g.throwFeedback;
    }
    SetBkMode(dc, TRANSPARENT);
    int h = rc.bottom - rc.top;
    HFONT big = CreateFontW(-(h / 28 > 18 ? h / 28 : 18), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                            ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HFONT smallFont = CreateFontW(-(h / 48 > 14 ? h / 48 : 14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                              ANTIALIASED_QUALITY, 0, L"Segoe UI");
    auto shadowText = [&](const std::wstring& s, RECT r, UINT fmt) {
        RECT s1 = r; OffsetRect(&s1, 2, 2);
        SetTextColor(dc, RGB(0, 0, 1));
        DrawTextW(dc, s.c_str(), -1, &s1, fmt);
        SetTextColor(dc, RGB(245, 240, 225));
        DrawTextW(dc, s.c_str(), -1, &r, fmt);
    };

    if (!prompt.empty()) {
        SelectObject(dc, big);
        RECT r{rc.left, rc.top + h * 62 / 100, rc.right, rc.top + h * 70 / 100};
        shadowText(prompt, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (progress >= 0) {
            int bw = (rc.right - rc.left) / 4, bx = (rc.right - rc.left - bw) / 2, by = r.bottom + 6;
            RECT back{bx, by, bx + bw, by + 10};
            HBRUSH dark = CreateSolidBrush(RGB(30, 30, 30));
            FillRect(dc, &back, dark); DeleteObject(dark);
            RECT fill{bx, by, bx + static_cast<int>(bw * (progress > 1 ? 1 : progress)), by + 10};
            HBRUSH light = CreateSolidBrush(RGB(230, 210, 150));
            FillRect(dc, &fill, light); DeleteObject(light);
        }
    }
    if (!notice.empty()) {
        SelectObject(dc, big);
        RECT r{rc.left, rc.top + h * 12 / 100, rc.right, rc.top + h * 20 / 100};
        shadowText(notice, r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (!status.empty()) {
        SelectObject(dc, smallFont);
        RECT r{rc.left + 16, rc.top + 12, rc.right - 16, rc.top + 60};
        shadowText(status, r, DT_RIGHT | DT_TOP | DT_SINGLELINE);
    }
    if (!flight.empty()) {
        SelectObject(dc, smallFont);
        RECT r{rc.left + 16, rc.top + 12, rc.right - 16, rc.top + 90};
        shadowText(flight, r, DT_LEFT | DT_TOP | DT_NOPREFIX);
    }
    if (!throwToast.empty()) {
        SelectObject(dc, smallFont);
        RECT r{rc.left + 16, rc.top + h * 84 / 100, rc.right - 16, rc.top + h * 94 / 100};
        shadowText(throwToast,r,DT_CENTER | DT_TOP | DT_NOPREFIX);
    }
    DeleteObject(big); DeleteObject(smallFont);
    EndPaint(w, &ps);
}

LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_PAINT) { Paint(w); return 0; }
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(w, m, wp, lp);
}

void ThreadMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ISpVoice* voice = nullptr;
    if (g_opt.speak) CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void**>(&voice));

    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TLOU2CoopOverlay";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(g_wnd, RGB(255, 0, 255), 0, LWA_COLORKEY);

    while (g_run) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }

        HWND game = FindGameWindow();
        UpdateConsole(game);
        bool show = g_inGame && game && !IsIconic(game) && GetForegroundWindow() == game;
        if (show) {
            RECT rc; GetClientRect(game, &rc);
            POINT tl{0, 0}; ClientToScreen(game, &tl);
            SetWindowPos(g_wnd, HWND_TOPMOST, tl.x, tl.y, rc.right, rc.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            InvalidateRect(g_wnd, nullptr, FALSE);
        } else {
            ShowWindow(g_wnd, SW_HIDE);
        }

        std::wstring say;
        {
            std::lock_guard lk(g.mu);
            if (!g.speech.empty()) { say = g.speech.front(); g.speech.pop_front(); }
        }
        if (voice && !say.empty()) voice->Speak(say.c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
        Sleep(33);
    }
    if (voice) voice->Release();
    if (g_console) DestroyWindow(g_console);
    g_console = g_edit = g_output = g_game = g_throwText = nullptr;
    UnregisterClassW(L"TLOU2CoopConsole", GetModuleHandleW(nullptr));
    DestroyWindow(g_wnd);
    UnregisterClassW(L"TLOU2CoopOverlay", GetModuleHandleW(nullptr));   // hot reload re-registers it
    g_wnd = nullptr;
    CoUninitialize();
}

void Speak(const std::wstring& s) {
    if (!g_opt.speak) return;
    std::lock_guard lk(g.mu);
    g.speech.push_back(s);
    if (g.speech.size() > 3) g.speech.pop_front();
}
} // namespace

std::vector<std::string> OverlayTakeCommands() {
    std::lock_guard lk(g.mu);
    std::vector<std::string> out; out.swap(g_commands); return out;
}

std::vector<ThrowAction> OverlayTakeThrowActions() {
    std::lock_guard lock(g.mu);
    std::vector<ThrowAction> out;out.swap(g_actions);return out;
}

void OverlayThrowFeedback(ThrowMode mode,const std::wstring& text) {
    std::lock_guard lock(g.mu);
    g.throwMode=mode;g.throwFeedback=text;g.throwToastUntil=GetTickCount64()+3500;
}

void OverlayStart(const OverlayOptions& opt) {
    if (g_run) return;
    g_opt = opt;
    g_run = true;
    g_thread = new std::thread(ThreadMain);
}

void OverlayStop() {
    if (!g_run) return;
    g_run = false;
    if (g_thread && g_thread->joinable()) g_thread->join();
    delete g_thread;
    g_thread = nullptr;
}

void OverlaySetPrompt(const std::wstring& text, float progress) {
    bool fresh;
    {
        std::lock_guard lk(g.mu);
        fresh = g.prompt != text;
        g.prompt = text; g.progress = progress;
    }
    if (fresh && g_inGame) Speak(text);
}

void OverlayClearPrompt() {
    std::lock_guard lk(g.mu);
    g.prompt.clear(); g.progress = -1;
}

void OverlaySetStatus(const std::wstring& text) {
    std::lock_guard lk(g.mu);
    g.status = text;
}

void OverlaySetFlight(const std::wstring& text) {
    std::lock_guard lk(g.mu);
    g.flight=text;
    g.flightUntil=text.empty()?0:GetTickCount64()+3000;
}

void OverlayNotify(const std::wstring& text) {
    if (!g_inGame) { std::lock_guard lk(g.mu); g.held = text; return; }
    {
        std::lock_guard lk(g.mu);
        g.notice = text; g.noticeUntil = GetTickCount64() + 4000;
    }
    Speak(text);
}

void OverlaySetInGame(bool inGame) {
    if (g_inGame.exchange(inGame) == inGame || !inGame) return;
    std::wstring held;
    { std::lock_guard lk(g.mu); held.swap(g.held); }
    if (!held.empty()) OverlayNotify(held);
}

void OverlayCue(int kind) {
    if (!g_opt.sounds || !g_inGame) return;
    static const UINT kinds[] = {MB_ICONASTERISK, MB_OK, MB_ICONEXCLAMATION, MB_ICONHAND};
    MessageBeep(kinds[kind & 3]);
}

} // namespace coop
