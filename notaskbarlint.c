// NoTaskbarLint: keeps every Windows 11 notification area icon out of the "^" overflow.
//
// Explorer stores one subkey per icon under kIconsKey. IsPromoted = 1 means "always
// visible"; 0 or missing means "overflow". We sleep until that key changes, then set
// anything that isn't 1 to 1.
//
// Built without the C runtime to keep the binary and its memory use small.

#define UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <imm.h>

#include "app.h"

#define PATH_CHARS 32768

static const WCHAR kIconsKey[]  = L"Control Panel\\NotifyIconSettings";
static const WCHAR kPromoted[]  = L"IsPromoted";
static const WCHAR kRunKey[]    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR kAppName[]   = L"NoTaskbarLint";
// Exists while an instance is running; signalling it asks that instance to exit.
static const WCHAR kStopEvent[] = L"Local\\NoTaskbarLint.Stop";

// Lets Explorer finish writing a new entry, and caps us at two sweeps a second.
#define SETTLE_MS 500
// Used only while the icons key is missing, e.g. after someone resets it.
#define RETRY_MS  60000

#define WM_TRAY   (WM_APP + 1)
#define CMD_ABOUT 1
#define CMD_QUIT  2

static HWND g_window;
static NOTIFYICONDATAW g_tray;
static UINT g_taskbarCreated;

static WCHAR g_exe[PATH_CHARS];
static WCHAR g_quoted[PATH_CHARS + 2];

static void Print(const char *text)
{
    DWORD written;
    HANDLE out;
    AttachConsole(ATTACH_PARENT_PROCESS);
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE)
        WriteFile(out, text, (DWORD)lstrlenA(text), &written, NULL);
}

static void PromoteAll(HKEY icons)
{
    WCHAR name[256];
    DWORD i;

    for (i = 0;; i++) {
        DWORD chars = ARRAYSIZE(name);
        DWORD value = 0, size = sizeof(value);
        const DWORD one = 1;
        HKEY icon;
        LSTATUS status = RegEnumKeyExW(icons, i, name, &chars, NULL, NULL, NULL, NULL);

        if (status == ERROR_MORE_DATA)
            continue;
        if (status != ERROR_SUCCESS)
            return;

        if (RegGetValueW(icons, name, kPromoted, RRF_RT_REG_DWORD, NULL, &value, &size)
                == ERROR_SUCCESS && value == 1)
            continue;

        // Open rather than create, so an entry deleted meanwhile stays deleted.
        if (RegOpenKeyExW(icons, name, 0, KEY_SET_VALUE, &icon) == ERROR_SUCCESS) {
            RegSetValueExW(icon, kPromoted, 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
            RegCloseKey(icon);
        }
    }
}

// Hands back memory that was only needed for startup, the menu or About.
static void TrimMemory(void)
{
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// Runs on its own thread so an open menu or About box can't hold it up.
static void Watch(HANDLE stop, HANDLE changed)
{
    HANDLE waits[2];
    BOOL trimmed = FALSE;
    waits[0] = stop;
    waits[1] = changed;

    for (;;) {
        HKEY icons;

        if (RegOpenKeyExW(HKEY_CURRENT_USER, kIconsKey, 0, KEY_READ, &icons) == ERROR_SUCCESS) {
            // Arm before sweeping, so a change during the sweep still wakes us.
            while (RegNotifyChangeKeyValue(icons, TRUE,
                       REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET,
                       changed, TRUE) == ERROR_SUCCESS) {
                PromoteAll(icons);
                if (!trimmed) {
                    TrimMemory();
                    trimmed = TRUE;
                }
                if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
                    return;
                if (WaitForSingleObject(stop, SETTLE_MS) != WAIT_TIMEOUT)
                    return;
            }
            RegCloseKey(icons);
        }

        if (WaitForSingleObject(stop, RETRY_MS) != WAIT_TIMEOUT)
            return;
    }
}

static DWORD WINAPI WatchThread(void *stop)
{
    HANDLE changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (changed)
        Watch(stop, changed);
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    return 0;
}

// shell32 is loaded only while it's needed, because it brings several more DLLs with it.
static BOOL TrayIcon(DWORD message)
{
    typedef BOOL (WINAPI *NotifyFn)(DWORD, NOTIFYICONDATAW *);
    BOOL ok = FALSE;
    HMODULE shell = LoadLibraryW(L"shell32.dll");

    if (shell) {
        NotifyFn notify = (NotifyFn)GetProcAddress(shell, "Shell_NotifyIconW");
        if (notify) {
            ok = notify(message, &g_tray);
            if (ok && message == NIM_ADD)
                notify(NIM_SETVERSION, &g_tray);
        }
        FreeLibrary(shell);
    }
    return ok;
}

static void OpenLink(HWND owner, const WCHAR *url)
{
    typedef HINSTANCE (WINAPI *ExecuteFn)(HWND, const WCHAR *, const WCHAR *, const WCHAR *,
                                          const WCHAR *, int);
    // Not freed: ShellExecute can still be working on other threads after it returns.
    HMODULE shell = LoadLibraryW(L"shell32.dll");
    ExecuteFn execute = shell ? (ExecuteFn)GetProcAddress(shell, "ShellExecuteW") : NULL;
    if (execute)
        execute(owner, L"open", url, NULL, NULL, SW_SHOWNORMAL);
}

static void AddTrayIcon(void)
{
    // At sign-in this can run before the taskbar exists. Explorer broadcasts
    // TaskbarCreated when it does, and we try again then.
    TrayIcon(NIM_ADD);
}

static HRESULT CALLBACK AboutCallback(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam,
                                      LONG_PTR data)
{
    (void)wParam; (void)data;
    if (msg == TDN_CREATED)
        SetForegroundWindow(dialog);
    else if (msg == TDN_HYPERLINK_CLICKED)
        OpenLink(dialog, (const WCHAR *)lParam);
    return S_OK;
}

static void ShowAbout(void)
{
    typedef HRESULT (WINAPI *TaskDialogFn)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    static TASKDIALOGCONFIG config;
    static BOOL open;
    HMODULE comctl;
    TaskDialogFn taskDialog;

    if (open)
        return;
    // Loaded only while About is open, to keep idle memory down.
    comctl = LoadLibraryW(L"comctl32.dll");
    if (!comctl)
        return;
    taskDialog = (TaskDialogFn)GetProcAddress(comctl, "TaskDialogIndirect");
    if (taskDialog) {
        config.cbSize = sizeof(config);
        config.hInstance = GetModuleHandleW(NULL);
        config.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        config.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        config.pszWindowTitle = L"About NoTaskbarLint";
        config.pszMainIcon = MAKEINTRESOURCEW(IDI_APP);
        config.pszMainInstruction = L"NoTaskbarLint " TEXT(APP_VERSION);
        config.pszContent = L"Keeps every taskbar icon visible.\n\n"
                            L"<a href=\"" TEXT(APP_URL) L"\">" TEXT(APP_URL) L"</a>";
        config.pfCallback = AboutCallback;
        open = TRUE;
        taskDialog(&config, NULL, NULL, NULL);
        open = FALSE;
    }
    FreeLibrary(comctl);
}

static void ShowMenu(int x, int y)
{
    HMENU menu = CreatePopupMenu();
    int command;

    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING, CMD_ABOUT, L"&About");
    AppendMenuW(menu, MF_STRING, CMD_QUIT, L"&Quit");
    // Without this the menu doesn't close when the user clicks elsewhere.
    SetForegroundWindow(g_window);
    command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                               x, y, g_window, NULL);
    DestroyMenu(menu);

    if (command == CMD_ABOUT)
        ShowAbout();
    else if (command == CMD_QUIT)
        DestroyWindow(g_window);
    TrimMemory();
}

static LRESULT CALLBACK WindowProc(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_TRAY) {
        UINT event = LOWORD(lParam);
        if (event == WM_CONTEXTMENU || event == NIN_SELECT || event == NIN_KEYSELECT)
            ShowMenu(GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam));
        return 0;
    }
    if (msg == WM_DESTROY) {
        // Exit here, so this works even from inside the About box's message loop.
        TrayIcon(NIM_DELETE);
        ExitProcess(0);
    }
    if (msg == g_taskbarCreated && msg != 0) {
        AddTrayIcon();
        return 0;
    }
    return DefWindowProcW(window, msg, wParam, lParam);
}

static UINT Run(void)
{
    static WNDCLASSW wc;
    HINSTANCE instance = GetModuleHandleW(NULL);
    HANDLE thread;
    MSG msg;
    HANDLE stop = CreateEventW(NULL, TRUE, FALSE, kStopEvent);

    if (!stop)
        return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS)
        return 0;

    // No text input here, so don't let Windows load its text services into us.
    ImmDisableIME((DWORD)-1);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = kAppName;
    RegisterClassW(&wc);
    // Never shown, but top-level: message-only windows don't get TaskbarCreated.
    g_window = CreateWindowExW(0, kAppName, kAppName, WS_POPUP, 0, 0, 0, 0,
                               NULL, NULL, instance, NULL);
    if (!g_window)
        return 1;

    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g_window;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    g_tray.uCallbackMessage = WM_TRAY;
    g_tray.uVersion = NOTIFYICON_VERSION_4;
    g_tray.hIcon = LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                              GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    lstrcpyW(g_tray.szTip, kAppName);
    AddTrayIcon();

    thread = CreateThread(NULL, 0, WatchThread, stop, 0, NULL);
    if (!thread) {
        TrayIcon(NIM_DELETE);
        return 1;
    }
    CloseHandle(thread);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static BOOL StopRunning(void)
{
    int tries;
    for (tries = 0; tries < 100; tries++) {
        HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, kStopEvent);
        if (!stop)
            return GetLastError() == ERROR_FILE_NOT_FOUND;
        SetEvent(stop);
        CloseHandle(stop);
        Sleep(50);
    }
    return FALSE;
}

static UINT Install(void)
{
    static STARTUPINFOW si;
    static PROCESS_INFORMATION pi;
    DWORD len = GetModuleFileNameW(NULL, g_exe, PATH_CHARS);

    if (len == 0 || len >= PATH_CHARS) {
        Print("Could not determine the program's path.\r\n");
        return 1;
    }
    g_quoted[0] = L'"';
    lstrcpyW(g_quoted + 1, g_exe);
    lstrcatW(g_quoted, L"\"");

    if (RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName, REG_SZ, g_quoted,
                        (len + 3) * sizeof(WCHAR)) != ERROR_SUCCESS) {
        Print("Could not register NoTaskbarLint to start at sign-in.\r\n");
        return 1;
    }

    // Replace any running copy, which may be an older version.
    si.cb = sizeof(si);
    if (!StopRunning() ||
        !CreateProcessW(g_exe, g_quoted, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        Print("Registered to start at sign-in, but could not start it now.\r\n");
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Print("NoTaskbarLint is running and will start at sign-in.\r\n");
    return 0;
}

static UINT Uninstall(void)
{
    LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName);
    BOOL stopped = StopRunning();

    if ((status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) || !stopped) {
        Print("Could not fully remove NoTaskbarLint.\r\n");
        return 1;
    }
    Print("NoTaskbarLint is stopped and will no longer start at sign-in.\r\n");
    return 0;
}

static const WCHAR *Arguments(void)
{
    WCHAR *p = GetCommandLineW();
    WCHAR *end = p + lstrlenW(p);
    BOOL quoted = FALSE;

    // Windows PowerShell's Start-Process appends a trailing space.
    while (end > p && (end[-1] == L' ' || end[-1] == L'\t'))
        *--end = 0;

    for (; *p && (quoted || (*p != L' ' && *p != L'\t')); p++)
        if (*p == L'"')
            quoted = !quoted;
    while (*p == L' ' || *p == L'\t')
        p++;
    return p;
}

void Start(void)
{
    const WCHAR *args = Arguments();
    UINT code;

    if (!*args)
        code = Run();
    else if (!lstrcmpiW(args, L"--install"))
        code = Install();
    else if (!lstrcmpiW(args, L"--uninstall"))
        code = Uninstall();
    else {
        Print("Usage: notaskbarlint [--install | --uninstall]\r\n");
        code = 2;
    }
    ExitProcess(code);
}
