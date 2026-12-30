#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <share.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

FILE* lens_open_file(const char* name, const char* mode) {
    const auto wide = [](const char* text) {
        std::wstring out(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), static_cast<int>(out.size()));
        return out;
    };
    // A script that reads a file must not keep the game from writing it, as when it saves. Not _wfopen_s, which lets nobody
    // else write; and the C library never lets ReplaceFile put a new file in its place, so what is only read is opened by hand.
    if (*mode != 'r' || std::strchr(mode, '+')) return _wfsopen(wide(name).c_str(), wide(mode).c_str(), _SH_DENYNO);
    const HANDLE file = CreateFileW(wide(name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_INVALID_NAME ? ENOENT : EACCES;
        return nullptr;
    }
    const int number = _open_osfhandle(reinterpret_cast<intptr_t>(file), _O_RDONLY | (std::strchr(mode, 'b') ? _O_BINARY : _O_TEXT));
    if (number < 0) return CloseHandle(file), nullptr;
    FILE* out = _wfdopen(number, wide(mode).c_str());
    if (!out) _close(number);
    return out;
}
