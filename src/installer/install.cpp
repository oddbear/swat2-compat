// SWAT 2 compatibility layer installer: one program does every install step.
//
//   swat2-install.exe [GAME_FOLDER]               install
//   swat2-install.exe [GAME_FOLDER] --uninstall   undo
//
// Install:
//   1. copies ddraw.dll (built into this exe) into the game folder; a ddraw.dll
//      that is not ours is kept as ddraw.dll.bak first
//   2. writes ddraw.ini, unless one is there already (your settings are kept)
//   3. applies the two TileEngine.dll byte patches (same as tools/patch_binaries.py)
//   4. removes the Windows compatibility flags on SWAT.exe that turn the slow
//      256-colour emulation back on
//   5. copies the save editor and missions.ps1, if they are next to this exe
//      (as in the release zip), into the game's tools folder
// Uninstall reverses 1-3 and 5. The compatibility flags are not put back.
//
// The game folder is found in this order: the argument, this exe's folder (or
// the one above it), the Steam libraries, or else the user is asked.
// Every byte patch states the exact original bytes; a file that matches neither
// form is left untouched, so it is safe to run again.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define IDR_DDRAW_DLL 101
#define IDR_DDRAW_INI 102

static const char kMarker[] = "SWAT 2 ddraw compatibility layer loaded";
static const wchar_t kLayers[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";

struct Patch {
    unsigned va;
    unsigned char orig[2], patched[2];
    const char* desc;
};

static const Patch kPatches[] = {
    {0x1000965C, {0x74, 0x11}, {0xEB, 0x11}, "skip the '8 bit display mode required' check"},
    {0x10009683, {0x74, 0x15}, {0xEB, 0x15}, "skip the 'performs best in 640x480' message box"},
};

typedef std::vector<unsigned char> Bytes;

static unsigned rd32(const Bytes& d, size_t o) { unsigned v; memcpy(&v, &d[o], 4); return v; }
static unsigned rd16(const Bytes& d, size_t o) { return d[o] | (d[o + 1] << 8); }

static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool ReadAll(const std::wstring& path, Bytes& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size; GetFileSizeEx(h, &size);
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    bool ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    CloseHandle(h);
    return ok;
}

static bool WriteAll(const std::wstring& path, const void* data, size_t size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(h, data, (DWORD)size, &put, nullptr) && put == size;
    CloseHandle(h);
    return ok;
}

static bool Resource(int id, const void*& data, DWORD& size) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    data = g ? LockResource(g) : nullptr;
    size = SizeofResource(nullptr, r);
    return data && size;
}

static bool Contains(const Bytes& d, const char* s) {
    size_t n = strlen(s);
    if (d.size() < n) return false;
    for (size_t i = 0; i + n <= d.size(); i++)
        if (d[i] == (unsigned char)s[0] && !memcmp(&d[i], s, n)) return true;
    return false;
}

// Virtual address -> file offset via the PE section table; -1 if not found.
static long long VaToOffset(const Bytes& d, unsigned va) {
    if (d.size() < 0x40) return -1;
    size_t pe = rd32(d, 0x3C);
    if (pe + 24 + 96 > d.size() || memcmp(&d[pe], "PE\0\0", 4) != 0) return -1;
    unsigned nsec = rd16(d, pe + 6), optSize = rd16(d, pe + 20);
    unsigned rva = va - rd32(d, pe + 24 + 28);
    size_t sec = pe + 24 + optSize;
    for (unsigned i = 0; i < nsec; i++) {
        size_t s = sec + i * 40;
        if (s + 40 > d.size()) return -1;
        unsigned vsize = rd32(d, s + 8), vaddr = rd32(d, s + 12);
        unsigned rawSize = rd32(d, s + 16), rawPtr = rd32(d, s + 20);
        unsigned size = vsize > rawSize ? vsize : rawSize;
        if (rva >= vaddr && rva < vaddr + size) return (long long)rawPtr + (rva - vaddr);
    }
    return -1;
}

static std::wstring Slash(std::wstring d) {
    while (!d.empty() && (d.back() == L'"' || d.back() == L' ')) d.pop_back();
    while (!d.empty() && (d.front() == L'"' || d.front() == L' ')) d.erase(0, 1);
    if (!d.empty() && d.back() != L'\\' && d.back() != L'/') d += L'\\';
    return d;
}

static bool IsGameDir(const std::wstring& d) {
    return !d.empty() && Exists(d + L"SWAT.exe") && Exists(d + L"TileEngine.dll");
}

// Steam library folders from steamapps\libraryfolders.vdf ("path" entries).
static std::vector<std::wstring> SteamLibraries() {
    std::vector<std::wstring> libs;
    wchar_t steam[MAX_PATH] = {};
    DWORD size = sizeof(steam);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam, &size) != ERROR_SUCCESS)
        return libs;
    std::wstring root = Slash(steam);
    libs.push_back(root);
    Bytes vdf;
    if (!ReadAll(root + L"steamapps\\libraryfolders.vdf", vdf)) return libs;
    std::string s(vdf.begin(), vdf.end());
    for (size_t p = 0; (p = s.find("\"path\"", p)) != std::string::npos; ) {
        size_t a = s.find('"', p + 6), b = a == std::string::npos ? a : s.find('"', a + 1);
        if (b == std::string::npos) break;
        std::string v = s.substr(a + 1, b - a - 1), out;
        for (size_t i = 0; i < v.size(); i++) out += (v[i] == '\\' && i + 1 < v.size() && v[i + 1] == '\\') ? v[i++] : v[i];
        int n = MultiByteToWideChar(CP_UTF8, 0, out.c_str(), -1, nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, out.c_str(), -1, &w[0], n);
        w.resize(n - 1);
        libs.push_back(Slash(w));
        p = b + 1;
    }
    return libs;
}

// The optional tools that come next to the installer in the release zip.
static const wchar_t* const kExtras[] = {L"Swat2SaveEditor.exe", L"missions.ps1"};

static std::wstring SelfDir() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    dir.erase(dir.find_last_of(L"\\/") + 1);
    return dir;
}

// Copies the tools next to this exe into <game>\tools\ (skipped when this exe
// already runs from there).
static bool CopyExtras(const std::wstring& dir) {
    std::wstring from = SelfDir(), to = dir + L"tools\\";
    bool ok = true;
    for (const wchar_t* name : kExtras) {
        std::wstring src = from + name, dst = to + name;
        if (!Exists(src) || !_wcsicmp(src.c_str(), dst.c_str())) continue;
        CreateDirectoryW(to.c_str(), nullptr);
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) wprintf(L"  [copy]  tools\\%ls\n", name);
        else { ok = false; wprintf(L"  [FAIL]  cannot copy %ls to the game's tools folder - is it open?\n", name); }
    }
    return ok;
}

static bool RemoveExtras(const std::wstring& dir) {
    std::wstring to = dir + L"tools\\";
    bool ok = true;
    for (const wchar_t* name : kExtras) {
        std::wstring dst = to + name;
        if (!Exists(dst) || !_wcsicmp(dst.c_str(), (SelfDir() + name).c_str())) continue;
        if (DeleteFileW(dst.c_str())) wprintf(L"  [del]   tools\\%ls\n", name);
        else { ok = false; wprintf(L"  [FAIL]  cannot delete tools\\%ls - is it open?\n", name); }
    }
    RemoveDirectoryW(to.c_str());  // only if empty
    return ok;
}

static std::wstring FindGame(const std::wstring& given) {
    if (!given.empty()) return Slash(given);
    std::wstring dir = SelfDir();
    if (IsGameDir(dir)) return dir;
    std::wstring up = dir.substr(0, dir.size() - 1);
    up.erase(up.find_last_of(L"\\/") + 1);
    if (IsGameDir(up)) return up;
    for (const std::wstring& lib : SteamLibraries()) {
        std::wstring d = lib + L"steamapps\\common\\Police Quest - SWAT 2\\";
        if (IsGameDir(d)) return d;
    }
    printf("Could not find the game. Type the game folder (the one with SWAT.exe),\n"
           "or drag the folder into this window, then press Enter:\n> ");
    wchar_t line[1024] = {};
    if (!fgetws(line, 1024, stdin)) return L"";
    std::wstring d = line;
    while (!d.empty() && (d.back() == L'\n' || d.back() == L'\r')) d.pop_back();
    return Slash(d);
}

// --- steps -------------------------------------------------------------------

static bool PatchTileEngine(const std::wstring& dir, bool revert) {
    std::wstring path = dir + L"TileEngine.dll";
    Bytes data;
    if (!ReadAll(path, data)) { printf("  [FAIL]  cannot read TileEngine.dll\n"); return false; }
    bool changed = false;
    for (const Patch& p : kPatches) {
        long long off = VaToOffset(data, p.va);
        if (off < 0 || off + 2 > (long long)data.size()) {
            printf("  [FAIL]  TileEngine.dll @%08X: not in file - unknown version, not changed\n", p.va);
            return false;
        }
        const unsigned char* want = revert ? p.orig : p.patched;
        const unsigned char* from = revert ? p.patched : p.orig;
        unsigned char* cur = &data[(size_t)off];
        if (!memcmp(cur, want, 2)) {
            printf("  [ok]    TileEngine.dll: %s - already %s\n", p.desc, revert ? "undone" : "done");
        } else if (!memcmp(cur, from, 2)) {
            memcpy(cur, want, 2);
            changed = true;
            printf("  [%s] TileEngine.dll: %s\n", revert ? "undo  " : "patch ", p.desc);
        } else {
            printf("  [FAIL]  TileEngine.dll @%08X: unexpected bytes %02x%02x - unknown version, not changed\n",
                   p.va, cur[0], cur[1]);
            return false;
        }
    }
    if (changed && !WriteAll(path, data.data(), data.size())) {
        printf("  [FAIL]  cannot write TileEngine.dll - is the game running?\n");
        return false;
    }
    return true;
}

static bool InstallDdraw(const std::wstring& dir) {
    const void* dll; DWORD dllSize; const void* ini; DWORD iniSize;
    if (!Resource(IDR_DDRAW_DLL, dll, dllSize) || !Resource(IDR_DDRAW_INI, ini, iniSize)) {
        printf("  [FAIL]  this installer is damaged (files missing inside it)\n");
        return false;
    }
    std::wstring path = dir + L"ddraw.dll";
    Bytes cur;
    if (ReadAll(path, cur) && cur.size() == dllSize && !memcmp(cur.data(), dll, dllSize)) {
        printf("  [ok]    ddraw.dll - already this version\n");
    } else {
        if (!cur.empty() && !Contains(cur, kMarker)) {
            if (!Exists(dir + L"ddraw.dll.bak") && !CopyFileW(path.c_str(), (dir + L"ddraw.dll.bak").c_str(), TRUE)) {
                printf("  [FAIL]  cannot back up the existing ddraw.dll\n");
                return false;
            }
            printf("  [ok]    kept the existing (other) ddraw.dll as ddraw.dll.bak\n");
        }
        if (!WriteAll(path, dll, dllSize)) {
            printf("  [FAIL]  cannot write ddraw.dll - is the game running?\n");
            return false;
        }
        printf("  [copy]  ddraw.dll\n");
    }
    if (Exists(dir + L"ddraw.ini")) {
        printf("  [ok]    ddraw.ini - kept your existing settings\n");
    } else if (WriteAll(dir + L"ddraw.ini", ini, iniSize)) {
        printf("  [copy]  ddraw.ini\n");
    } else {
        printf("  [FAIL]  cannot write ddraw.ini\n");
        return false;
    }
    return true;
}

static bool UninstallDdraw(const std::wstring& dir) {
    std::wstring path = dir + L"ddraw.dll";
    Bytes cur;
    if (!ReadAll(path, cur)) {
        printf("  [ok]    ddraw.dll - not installed\n");
    } else if (!Contains(cur, kMarker)) {
        printf("  [ok]    ddraw.dll is not ours - left alone\n");
    } else if (!DeleteFileW(path.c_str())) {
        printf("  [FAIL]  cannot delete ddraw.dll - is the game running?\n");
        return false;
    } else {
        printf("  [del]   ddraw.dll\n");
        if (Exists(dir + L"ddraw.dll.bak") && MoveFileW((dir + L"ddraw.dll.bak").c_str(), path.c_str()))
            printf("  [back]  restored the earlier ddraw.dll from ddraw.dll.bak\n");
    }
    if (Exists(dir + L"ddraw.ini")) {
        if (DeleteFileW((dir + L"ddraw.ini").c_str())) printf("  [del]   ddraw.ini\n");
        else { printf("  [FAIL]  cannot delete ddraw.ini\n"); return false; }
    }
    return true;
}

// Removes the compatibility-flags entry for SWAT.exe (value name = full path).
static bool ClearCompatFlags(const std::wstring& dir) {
    std::wstring exe = dir + L"SWAT.exe";
    wchar_t full[MAX_PATH];
    if (GetFullPathNameW(exe.c_str(), MAX_PATH, full, nullptr)) exe = full;
    bool ok = true, found = false;
    struct { HKEY root; const char* name; } hives[] = {{HKEY_CURRENT_USER, "your user"}, {HKEY_LOCAL_MACHINE, "all users"}};
    for (auto& hv : hives) {
        HKEY k;
        if (RegOpenKeyExW(hv.root, kLayers, 0, KEY_READ | KEY_SET_VALUE, &k) != ERROR_SUCCESS) {
            if (hv.root == HKEY_LOCAL_MACHINE && RegOpenKeyExW(hv.root, kLayers, 0, KEY_READ, &k) == ERROR_SUCCESS) {
                // Read-only (not admin): only report.
                wchar_t name[1024]; DWORD n;
                for (DWORD i = 0; n = 1024, RegEnumValueW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++)
                    if (!_wcsicmp(name, exe.c_str())) {
                        found = true; ok = false;
                        printf("  [todo]  SWAT.exe has compatibility settings for all users. Remove them:\n"
                               "          right-click SWAT.exe > Properties > Compatibility >\n"
                               "          'Change settings for all users' > untick everything > OK\n");
                    }
                RegCloseKey(k);
            }
            continue;
        }
        std::vector<std::wstring> hits;
        wchar_t name[1024]; DWORD n;
        for (DWORD i = 0; n = 1024, RegEnumValueW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++)
            if (!_wcsicmp(name, exe.c_str())) hits.push_back(name);
        for (const std::wstring& h : hits) {
            found = true;
            if (RegDeleteValueW(k, h.c_str()) == ERROR_SUCCESS)
                printf("  [fix]   removed the compatibility settings on SWAT.exe (%s)\n", hv.name);
            else { ok = false; printf("  [FAIL]  cannot remove the compatibility settings on SWAT.exe (%s)\n", hv.name); }
        }
        RegCloseKey(k);
    }
    if (!found) printf("  [ok]    SWAT.exe has no compatibility settings\n");
    return ok;
}

static int Run(int argc, wchar_t** argv) {
    bool uninstall = false;
    bool whereOnly = false;
    std::wstring given;
    for (int i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"--uninstall") || !_wcsicmp(argv[i], L"/uninstall") || !_wcsicmp(argv[i], L"--revert"))
            uninstall = true;
        else if (!_wcsicmp(argv[i], L"--where")) whereOnly = true;  // only show the folder found
        else if (!_wcsicmp(argv[i], L"--help") || !_wcsicmp(argv[i], L"/?")) {
            printf("Usage: swat2-install.exe [GAME_FOLDER] [--uninstall]\n"
                   "Finds the game by itself if no folder is given.\n");
            return 0;
        } else given = argv[i];
    }
    printf("SWAT 2 compatibility layer - %s\n\n", uninstall ? "uninstall" : "install");
    std::wstring dir = FindGame(given);
    if (!IsGameDir(dir)) {
        wprintf(L"  [FAIL]  no SWAT.exe and TileEngine.dll in \"%ls\"\n", dir.c_str());
        return 1;
    }
    wprintf(L"Game folder: %ls\n", dir.c_str());
    if (whereOnly) return 0;

    bool ok;
    if (uninstall) {
        ok = UninstallDdraw(dir) && PatchTileEngine(dir, true);
        ok = RemoveExtras(dir) && ok;
    } else {
        ok = PatchTileEngine(dir, false) && InstallDdraw(dir);
        ok = ClearCompatFlags(dir) && ok;
        ok = CopyExtras(dir) && ok;
    }
    if (!ok) { printf("\nNot finished - see the lines marked above.\n"); return 1; }
    printf(uninstall ? "\nUninstalled.\n" : "\nInstalled. Start the game as usual (from Steam is fine).\n");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    int rc = Run(argc, argv);
    // Started by double-click: the console is ours alone, so keep it open.
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) == 1) {
        printf("\nPress Enter to close.");
        getchar();
    }
    return rc;
}
