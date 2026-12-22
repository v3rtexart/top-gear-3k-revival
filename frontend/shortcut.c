/* shortcut.c - offers, once, to put a shortcut to the game on the desktop.
 *
 * Only for a game started by itself: a launcher that passes the ROM on the command line (RecompLauncher
 * and the like) has its own shortcuts. The answer is remembered by a small file in the data folder. */
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>

/* dir\Top Gear 3K Revival.lnk -> this exe. 1 = written */
int shortcut_make(const wchar_t *dir) {
    wchar_t exe[MAX_PATH * 2], home[MAX_PATH * 2], lnk[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2 || wcslen(dir) > MAX_PATH) return 0;
    wcscpy(home, exe); { wchar_t *s = wcsrchr(home, L'\\'); if (s) *s = 0; }
    wcscpy(lnk, dir); wcscat(lnk, L"\\Top Gear 3K Revival.lnk");
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellLinkW *sl = NULL; IPersistFile *pf = NULL; int ok = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl))) {
        IShellLinkW_SetPath(sl, exe);
        IShellLinkW_SetWorkingDirectory(sl, home);
        IShellLinkW_SetIconLocation(sl, exe, 0);
        IShellLinkW_SetDescription(sl, L"Top Gear 3K Revival");
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
            ok = SUCCEEDED(IPersistFile_Save(pf, lnk, TRUE));
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

/* 1 = the desktop has one */
int shortcut_exists(void) {
    wchar_t desk[MAX_PATH], lnk[MAX_PATH * 2];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desk))) return 0;
    wcscpy(lnk, desk); wcscat(lnk, L"\\Top Gear 3K Revival.lnk");
    return GetFileAttributesW(lnk) != INVALID_FILE_ATTRIBUTES;
}
int shortcut_on_desktop(void) {
    wchar_t desk[MAX_PATH];
    return SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desk)) && shortcut_make(desk);
}

void shortcut_offer(const char *data) {
    char mark[MAX_PATH * 2]; snprintf(mark, sizeof mark, "%s\\shortcut-asked.txt", data);
    if (GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES) return;
    FILE *f = fopen(mark, "w");
    if (!f) return;                              /* cannot remember the answer: do not ask at every start */
    fputs("The game has asked about a desktop shortcut. Delete this file to be asked again.\n", f); fclose(f);
    if (shortcut_exists()) return;
    if (MessageBoxA(NULL, "Put a shortcut to Top Gear 3K Revival on your desktop?\n\nYou are only asked once.",
                    "Top Gear 3K Revival", MB_ICONQUESTION | MB_YESNO) != IDYES) return;
    if (!shortcut_on_desktop())
        MessageBoxA(NULL, "The shortcut could not be made. The game itself is fine.", "Top Gear 3K Revival", MB_ICONWARNING);
}
