// Applies (or reverts) the SWAT 2 compatibility byte patches to TileEngine.dll.
// Same patches and safety rules as tools/patch_binaries.py, without needing Python.
//
// Usage:  swat2-patch.exe [GAME_DIR] [--revert]
// GAME_DIR defaults to the folder the exe is in (or the one above it, for a
// tools\ folder), so it can be copied into the game folder and double-clicked.
//
// Every patch states the exact original bytes. A file whose bytes match neither
// the original nor the patched form is left untouched, so it is safe to re-run.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct Patch {
    const wchar_t* file;
    unsigned va;
    unsigned char orig[2], patched[2];
    const char* desc;
};

static const Patch kPatches[] = {
    {L"TileEngine.dll", 0x1000965C, {0x74, 0x11}, {0xEB, 0x11},
     "skip the '8 bit display mode required' check"},
    {L"TileEngine.dll", 0x10009683, {0x74, 0x15}, {0xEB, 0x15},
     "skip the 'performs best in 640x480' message box"},
};

static unsigned rd32(const std::vector<unsigned char>& d, size_t o) {
    unsigned v; memcpy(&v, &d[o], 4); return v;
}
static unsigned rd16(const std::vector<unsigned char>& d, size_t o) {
    return d[o] | (d[o + 1] << 8);
}

// Virtual address -> file offset via the PE section table; -1 if not found.
static long long VaToOffset(const std::vector<unsigned char>& d, unsigned va) {
    if (d.size() < 0x40) return -1;
    size_t pe = rd32(d, 0x3C);
    if (pe + 24 + 96 > d.size() || memcmp(&d[pe], "PE\0\0", 4) != 0) return -1;
    unsigned nsec = rd16(d, pe + 6), optSize = rd16(d, pe + 20);
    unsigned imageBase = rd32(d, pe + 24 + 28);
    unsigned rva = va - imageBase;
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

static bool ReadAll(const std::wstring& path, std::vector<unsigned char>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size; GetFileSizeEx(h, &size);
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    bool ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    CloseHandle(h);
    return ok;
}

static bool WriteAll(const std::wstring& path, const std::vector<unsigned char>& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size();
    CloseHandle(h);
    return ok;
}

static int Run(int argc, wchar_t** argv) {
    bool revert = false;
    std::wstring dir;
    for (int i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"--revert") || !_wcsicmp(argv[i], L"/revert")) revert = true;
        else if (!_wcsicmp(argv[i], L"--help") || !_wcsicmp(argv[i], L"/?")) {
            printf("Usage: swat2-patch.exe [GAME_FOLDER] [--revert]\n"
                   "GAME_FOLDER defaults to the folder this program is in.\n");
            return 0;
        } else dir = argv[i];
    }
    if (dir.empty()) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        dir = self;
        dir.erase(dir.find_last_of(L"\\/"));
        // Also works from a tools\ folder inside the game folder.
        if (GetFileAttributesW((dir + L"\\" + kPatches[0].file).c_str()) == INVALID_FILE_ATTRIBUTES) {
            std::wstring up = dir.substr(0, dir.find_last_of(L"\\/"));
            if (GetFileAttributesW((up + L"\\" + kPatches[0].file).c_str()) != INVALID_FILE_ATTRIBUTES) dir = up;
        }
    }
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    wprintf(L"Game folder: %ls\n", dir.c_str());

    std::wstring path = dir + kPatches[0].file;  // all patches are in one file
    std::vector<unsigned char> data;
    if (!ReadAll(path, data)) {
        wprintf(L"  [FAIL]  cannot read %ls - is this the SWAT 2 folder?\n", path.c_str());
        return 1;
    }
    bool changed = false;
    for (const Patch& p : kPatches) {
        long long off = VaToOffset(data, p.va);
        if (off < 0 || off + 2 > (long long)data.size()) {
            printf("  [FAIL]  TileEngine.dll @%08X: address not in file - unknown version, nothing written\n", p.va);
            return 1;
        }
        const unsigned char* want = revert ? p.orig : p.patched;
        const unsigned char* from = revert ? p.patched : p.orig;
        unsigned char* cur = &data[(size_t)off];
        if (!memcmp(cur, want, 2)) {
            printf("  [skip]  TileEngine.dll @%08X already %s\n", p.va, revert ? "original" : "patched");
        } else if (!memcmp(cur, from, 2)) {
            memcpy(cur, want, 2);
            changed = true;
            printf("  [%s] TileEngine.dll @%08X: %s\n", revert ? "revert" : "patch ", p.va, p.desc);
        } else {
            printf("  [FAIL]  TileEngine.dll @%08X: unexpected bytes %02x%02x - unknown version, nothing written\n",
                   p.va, cur[0], cur[1]);
            return 1;
        }
    }
    if (changed && !WriteAll(path, data)) {
        printf("  [FAIL]  cannot write TileEngine.dll - close the game, or run from a folder you can write to\n");
        return 1;
    }
    printf(changed ? "Done.\n" : "Nothing to do.\n");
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
