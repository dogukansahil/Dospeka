/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Self-installer: copy to Program Files, Start menu shortcut, "Installed
 * apps" entry, elevation, uninstall, and the install offer on first run.
 */
#include "install.h"
#include "resource.h"
#include "util.h"
#include "version.h"

#include <commctrl.h>
#include <objbase.h>
#include <propidl.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Dospeka"
#define APPPATH_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Dospeka.exe"
#define VERSION_W L"" DOSPEKA_VERSION_STR
#define URL_W L"" DOSPEKA_URL
#define WINDOW_CLASS L"DospekaWindow"

/* System.AppUserModel.ID, so a pinned shortcut and the running window
 * share one taskbar button. */
static const PROPERTYKEY key_app_user_model_id = {
    {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

/* ------------------------------------------------------------------------ */
/* Paths                                                                    */
/* ------------------------------------------------------------------------ */

void inst_install_dir(WCHAR *out, size_t cap)
{
    PWSTR pf = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_ProgramFiles, 0, NULL, &pf)) && pf) {
        swprintf(out, cap, L"%s\\Dospeka", pf);
        CoTaskMemFree(pf);
    } else {
        swprintf(out, cap, L"C:\\Program Files\\Dospeka");
    }
}

void inst_installed_exe(WCHAR *out, size_t cap)
{
    WCHAR dir[MAX_PATH];
    inst_install_dir(dir, MAX_PATH);
    swprintf(out, cap, L"%s\\Dospeka.exe", dir);
}

static int same_path(const WCHAR *a, const WCHAR *b)
{
    WCHAR fa[DS_PATH_MAX], fb[DS_PATH_MAX];
    if (!GetFullPathNameW(a, DS_PATH_MAX, fa, NULL)) return 0;
    if (!GetFullPathNameW(b, DS_PATH_MAX, fb, NULL)) return 0;
    return CompareStringOrdinal(fa, -1, fb, -1, TRUE) == CSTR_EQUAL;
}

int inst_running_installed(void)
{
    WCHAR self[DS_PATH_MAX], target[DS_PATH_MAX];
    util_self_path(self, DS_PATH_MAX);
    inst_installed_exe(target, DS_PATH_MAX);
    return self[0] && same_path(self, target);
}

int inst_installed_version(WCHAR *version, size_t cap)
{
    HKEY k;
    if (cap) version[0] = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    DWORD type = 0, bytes = (DWORD)((cap - 1) * sizeof(WCHAR));
    if (RegQueryValueExW(k, L"DisplayVersion", NULL, &type, (BYTE *)version, &bytes) == ERROR_SUCCESS && type == REG_SZ)
        version[bytes / sizeof(WCHAR)] = 0;
    else if (cap)
        version[0] = 0;
    RegCloseKey(k);
    WCHAR exe[DS_PATH_MAX];
    inst_installed_exe(exe, DS_PATH_MAX);
    return util_file_exists(exe);
}

int inst_is_installed(void)
{
    WCHAR ver[64];
    if (inst_running_installed()) return 1;
    return inst_installed_version(ver, 64) && wcscmp(ver, VERSION_W) == 0;
}

void inst_preferred_exe(WCHAR *out, size_t cap)
{
    WCHAR ver[64];
    if (inst_installed_version(ver, 64)) inst_installed_exe(out, cap);
    else util_self_path(out, (DWORD)cap);
}

int inst_is_elevated(void)
{
    HANDLE token;
    TOKEN_ELEVATION e;
    DWORD size = 0;
    int elevated = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenElevation, &e, sizeof e, &size)) elevated = e.TokenIsElevated != 0;
        CloseHandle(token);
    }
    return elevated;
}

int inst_run_elevated(HWND owner, const WCHAR *args, DWORD *exit_code)
{
    WCHAR self[DS_PATH_MAX];
    util_self_path(self, DS_PATH_MAX);
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = self;
    sei.lpParameters = args;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return 0;
    /* Keep the window responsive while the elevated copy works. The
     * uninstaller may close this window; a WM_QUIT seen here is passed on
     * to the main message loop afterwards. */
    int quit = 0;
    WPARAM quit_code = 0;
    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &sei.hProcess, FALSE, INFINITE, QS_ALLINPUT);
        if (r != WAIT_OBJECT_0 + 1) break;
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                quit = 1;
                quit_code = msg.wParam;
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    if (exit_code) *exit_code = code;
    if (quit) PostQuitMessage((int)quit_code);
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Registry helpers                                                         */
/* ------------------------------------------------------------------------ */

static int reg_sz(HKEY root, const WCHAR *key, const WCHAR *name, const WCHAR *value)
{
    HKEY k;
    if (RegCreateKeyExW(root, key, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return 0;
    LONG r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(WCHAR)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static int reg_dword(HKEY root, const WCHAR *key, const WCHAR *name, DWORD value)
{
    HKEY k;
    if (RegCreateKeyExW(root, key, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return 0;
    LONG r = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&value, sizeof value);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Running copies                                                           */
/* ------------------------------------------------------------------------ */

typedef struct close_ctx {
    const WCHAR *exe;
    DWORD pids[16];
    int count;
} close_ctx;

static BOOL CALLBACK close_window_cb(HWND w, LPARAM lp)
{
    close_ctx *c = (close_ctx *)lp;
    WCHAR cls[64], image[DS_PATH_MAX];
    if (!GetClassNameW(w, cls, 64) || wcscmp(cls, WINDOW_CLASS) != 0) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid || pid == GetCurrentProcessId() || c->count >= 16) return TRUE;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return TRUE;
    DWORD n = DS_PATH_MAX;
    int match = QueryFullProcessImageNameW(p, 0, image, &n) && same_path(image, c->exe);
    CloseHandle(p);
    if (match) {
        c->pids[c->count++] = pid;
        PostMessageW(w, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

/* Asks every Dospeka window running from exe to close (so the file can be
 * replaced or deleted and the port is free) and waits up to 5 s. */
static void close_running_copies(const WCHAR *exe)
{
    close_ctx c;
    memset(&c, 0, sizeof c);
    c.exe = exe;
    EnumWindows(close_window_cb, (LPARAM)&c);
    for (int i = 0; i < c.count; i++) {
        HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, c.pids[i]);
        if (!p) continue;
        WaitForSingleObject(p, 5000);
        CloseHandle(p);
    }
}

/* ------------------------------------------------------------------------ */
/* Install / uninstall                                                      */
/* ------------------------------------------------------------------------ */

static int shortcut_path(WCHAR *out, size_t cap)
{
    PWSTR dir = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_CommonPrograms, 0, NULL, &dir)) || !dir) return 0;
    swprintf(out, cap, L"%s\\Dospeka.lnk", dir);
    CoTaskMemFree(dir);
    return 1;
}

static int create_shortcut(const WCHAR *lnk, const WCHAR *target, const WCHAR *workdir)
{
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    IPropertyStore *ps = NULL;
    int ok = 0;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) {
        sl->lpVtbl->SetPath(sl, target);
        sl->lpVtbl->SetWorkingDirectory(sl, workdir);
        sl->lpVtbl->SetDescription(sl, L"Play your PC's sound on any device with a browser");
        sl->lpVtbl->SetIconLocation(sl, target, 0);
        if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPropertyStore, (void **)&ps))) {
            PROPVARIANT pv;
            memset(&pv, 0, sizeof pv);
            pv.vt = VT_LPWSTR;
            pv.pwszVal = (LPWSTR)DS_APP_ID;
            ps->lpVtbl->SetValue(ps, &key_app_user_model_id, &pv);
            ps->lpVtbl->Commit(ps);
            ps->lpVtbl->Release(ps);
        }
        if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
            ok = SUCCEEDED(pf->lpVtbl->Save(pf, lnk, TRUE));
            pf->lpVtbl->Release(pf);
        }
        sl->lpVtbl->Release(sl);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

static void write_license(const WCHAR *dir)
{
    size_t len = 0;
    const char *text = util_resource(IDR_LICENSE, &len);
    if (!text) return;
    WCHAR path[DS_PATH_MAX];
    swprintf(path, DS_PATH_MAX, L"%s\\LICENSE.txt", dir);
    util_write_file_atomic(path, text, len);
}

static void fail(int quiet, const WCHAR *what)
{
    if (quiet) return;
    WCHAR msg[512];
    DWORD err = GetLastError();
    swprintf(msg, 512, L"%s\n\nWindows error code: %lu", what, err);
    MessageBoxW(NULL, msg, L"Dospeka Setup", MB_ICONERROR | MB_OK);
}

int inst_install(int quiet)
{
    WCHAR dir[MAX_PATH], self[DS_PATH_MAX], target[DS_PATH_MAX], old[DS_PATH_MAX];
    inst_install_dir(dir, MAX_PATH);
    inst_installed_exe(target, DS_PATH_MAX);
    util_self_path(self, DS_PATH_MAX);
    if (!self[0]) return 1;

    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        fail(quiet, L"Could not create the installation folder.");
        return 2;
    }
    if (!same_path(self, target)) {
        /* an older installed copy that is running holds the port */
        if (util_file_exists(target)) close_running_copies(target);
        swprintf(old, DS_PATH_MAX, L"%s\\Dospeka.old.exe", dir);
        DeleteFileW(old);
        if (util_file_exists(target)) {
            /* A running executable can be renamed but not overwritten. */
            if (!MoveFileExW(target, old, MOVEFILE_REPLACE_EXISTING)) {
                fail(quiet, L"Could not replace the installed Dospeka.exe. Close Dospeka and try again.");
                return 3;
            }
        }
        if (!CopyFileW(self, target, FALSE)) {
            fail(quiet, L"Could not copy Dospeka.exe to Program Files.");
            if (util_file_exists(old)) MoveFileExW(old, target, MOVEFILE_REPLACE_EXISTING);
            return 4;
        }
        if (util_file_exists(old) && !DeleteFileW(old)) MoveFileExW(old, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    write_license(dir);

    WCHAR lnk[DS_PATH_MAX];
    if (shortcut_path(lnk, DS_PATH_MAX)) create_shortcut(lnk, target, dir);

    /* "Installed apps" entry */
    WCHAR quoted[DS_PATH_MAX + 4], value[DS_PATH_MAX + 64];
    swprintf(quoted, DS_PATH_MAX + 4, L"\"%s\"", target);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayName", L"Dospeka");
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayVersion", VERSION_W);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"Publisher", L"Dospeka contributors");
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayIcon", target);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"InstallLocation", dir);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"URLInfoAbout", URL_W);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"HelpLink", URL_W);
    swprintf(value, DS_PATH_MAX + 64, L"%s --uninstall", quoted);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"UninstallString", value);
    swprintf(value, DS_PATH_MAX + 64, L"%s --uninstall --quiet", quoted);
    reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"QuietUninstallString", value);
    reg_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"NoModify", 1);
    reg_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"NoRepair", 1);
    {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(target, GetFileExInfoStandard, &fa))
            reg_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"EstimatedSize", (fa.nFileSizeLow + 1023) / 1024 + 40);
        SYSTEMTIME st;
        GetLocalTime(&st);
        WCHAR date[16];
        swprintf(date, 16, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
        reg_sz(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"InstallDate", date);
    }

    /* Run dialog: "dospeka" */
    reg_sz(HKEY_LOCAL_MACHINE, APPPATH_KEY, NULL, target);
    reg_sz(HKEY_LOCAL_MACHINE, APPPATH_KEY, L"Path", dir);

    /* An autostart entry of this user follows the installed copy. */
    autostart_refresh(target);
    return 0;
}

int inst_uninstall(int quiet)
{
    WCHAR dir[MAX_PATH], target[DS_PATH_MAX], path[DS_PATH_MAX];
    inst_install_dir(dir, MAX_PATH);
    inst_installed_exe(target, DS_PATH_MAX);

    if (!quiet && MessageBoxW(NULL, L"Remove Dospeka from this computer?", L"Uninstall Dospeka",
                              MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return 10;

    close_running_copies(target);
    if (shortcut_path(path, DS_PATH_MAX)) DeleteFileW(path);

    RegDeleteTreeW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, APPPATH_KEY);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, APPPATH_KEY);
    autostart_remove();
    RegDeleteTreeW(HKEY_CURRENT_USER, SETTINGS_KEY);
    RegDeleteKeyW(HKEY_CURRENT_USER, SETTINGS_KEY);

    WCHAR self[DS_PATH_MAX];
    util_self_path(self, DS_PATH_MAX);
    swprintf(path, DS_PATH_MAX, L"%s\\LICENSE.txt", dir);
    DeleteFileW(path);
    swprintf(path, DS_PATH_MAX, L"%s\\Dospeka.old.exe", dir);
    DeleteFileW(path);
    if (same_path(self, target)) {
        /* We cannot delete our own executable while it runs: let a hidden
         * command interpreter remove the folder once this process exits. */
        WCHAR sys[MAX_PATH], cmd[DS_PATH_MAX * 2];
        GetSystemDirectoryW(sys, MAX_PATH);
        swprintf(cmd, DS_PATH_MAX * 2,
                 L"\"%s\\cmd.exe\" /d /c \"ping -n 4 127.0.0.1 >nul & del /f /q \"%s\" & rmdir \"%s\"\"", sys, target,
                 dir);
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, sys, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            MoveFileExW(target, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
            MoveFileExW(dir, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    } else {
        if (!DeleteFileW(target)) MoveFileExW(target, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        RemoveDirectoryW(dir);
    }
    if (!quiet)
        MessageBoxW(NULL, L"Dospeka has been removed from this computer.", L"Uninstall Dospeka",
                    MB_ICONINFORMATION | MB_OK);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Command line and prompts                                                 */
/* ------------------------------------------------------------------------ */

static int has_arg(int argc, WCHAR **argv, const WCHAR *flag)
{
    for (int i = 1; i < argc; i++)
        if (CompareStringOrdinal(argv[i], -1, flag, -1, TRUE) == CSTR_EQUAL) return 1;
    return 0;
}

int inst_handle_command_line(int argc, WCHAR **argv, int *exit_code)
{
    int install = has_arg(argc, argv, L"--install");
    int uninstall = has_arg(argc, argv, L"--uninstall");
    if (!install && !uninstall) return 0;
    int quiet = has_arg(argc, argv, L"--quiet");
    if (!inst_is_elevated()) {
        WCHAR args[64];
        swprintf(args, 64, L"%s%s", install ? L"--install" : L"--uninstall", quiet ? L" --quiet" : L"");
        DWORD code = 1;
        if (!inst_run_elevated(NULL, args, &code)) code = ERROR_CANCELLED;
        *exit_code = (int)code;
        return 1;
    }
    if (install) {
        int r = inst_install(quiet);
        if (r == 0 && !quiet)
            MessageBoxW(NULL, L"Dospeka is installed. You can start it from the Start menu.", L"Dospeka Setup",
                        MB_ICONINFORMATION | MB_OK);
        *exit_code = r;
    } else {
        *exit_code = inst_uninstall(quiet);
    }
    return 1;
}

int inst_launch_installed(const WCHAR *args)
{
    WCHAR exe[DS_PATH_MAX], dir[MAX_PATH], cmd[DS_PATH_MAX * 2 + 8];
    inst_installed_exe(exe, DS_PATH_MAX);
    inst_install_dir(dir, MAX_PATH);
    if (args && *args) swprintf(cmd, DS_PATH_MAX * 2 + 8, L"\"%s\" %s", exe, args);
    else swprintf(cmd, DS_PATH_MAX * 2 + 8, L"\"%s\"", exe);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

static HRESULT CALLBACK offer_cb(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LONG_PTR data)
{
    (void)wp;
    (void)lp;
    (void)data;
    if (msg == TDN_CREATED) SendMessageW(hwnd, TDM_SET_BUTTON_ELEVATION_REQUIRED_STATE, 100, TRUE);
    return S_OK;
}

/* Returns 1 when the elevated install succeeded. */
static int do_elevated_install(HWND owner)
{
    DWORD code = 1;
    if (!inst_run_elevated(owner, L"--install --quiet", &code)) return 0;
    if (code != 0) {
        MessageBoxW(owner, L"Dospeka could not be installed. You can keep using this copy.", L"Dospeka Setup",
                    MB_ICONWARNING | MB_OK);
        return 0;
    }
    return 1;
}

int inst_startup_offer(app_settings *s)
{
    if (s->install_offer_declined || inst_running_installed()) return 0;
    WCHAR ver[64];
    int installed = inst_installed_version(ver, 64);
    if (installed && wcscmp(ver, VERSION_W) == 0) return 0;

    TASKDIALOG_BUTTON buttons[2];
    buttons[0].nButtonID = 100;
    buttons[0].pszButtonText = installed ? L"Update the installed copy\nReplaces the version in Program Files with this one."
                                         : L"Install Dospeka\nCopies Dospeka to Program Files and adds it to the Start menu.";
    buttons[1].nButtonID = 101;
    buttons[1].pszButtonText = L"Run without installing\nUse this copy as a portable app.";

    TASKDIALOGCONFIG tc;
    memset(&tc, 0, sizeof tc);
    tc.cbSize = sizeof tc;
    tc.hInstance = GetModuleHandleW(NULL);
    tc.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.pszWindowTitle = L"Dospeka";
    tc.pszMainIcon = MAKEINTRESOURCEW(IDI_APP);
    tc.pszMainInstruction = installed ? L"Update Dospeka on this PC?" : L"Install Dospeka on this PC?";
    tc.pszContent = L"Dospeka is a single program file. Installing it takes a second and needs administrator "
                    L"approval. You can uninstall it any time from Settings, Apps.";
    tc.cButtons = 2;
    tc.pButtons = buttons;
    tc.nDefaultButton = 100;
    tc.pfCallback = offer_cb;

    int button = 0;
    if (FAILED(TaskDialogIndirect(&tc, &button, NULL, NULL))) return 0;
    if (button == 101) {
        s->install_offer_declined = 1;
        settings_save(s);
    }
    if (button != 100) return 0;
    return do_elevated_install(NULL);
}

int inst_interactive_install(HWND owner)
{
    if (inst_running_installed()) {
        MessageBoxW(owner, L"This copy of Dospeka is already the installed one.", L"Dospeka", MB_ICONINFORMATION | MB_OK);
        return 0;
    }
    return do_elevated_install(owner);
}

int inst_interactive_uninstall(HWND owner)
{
    WCHAR ver[64];
    if (!inst_installed_version(ver, 64)) {
        MessageBoxW(owner, L"Dospeka is not installed on this computer. A portable copy can simply be deleted.",
                    L"Dospeka", MB_ICONINFORMATION | MB_OK);
        return 0;
    }
    DWORD code = 1;
    if (!inst_run_elevated(owner, L"--uninstall", &code)) return 0;
    return code == 0;
}
