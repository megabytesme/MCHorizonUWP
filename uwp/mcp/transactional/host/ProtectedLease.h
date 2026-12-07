#pragma once
#include <windows.h>

// This empty marker has no credentials. The open handle, not its contents,
// enforces exclusive authority ownership until the process closes the handle.
inline HANDLE horizon_open_authority_lease(const wchar_t* path) {
    CREATEFILE2_EXTENDED_PARAMETERS parameters{};
    parameters.dwSize = sizeof(parameters);
    parameters.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    parameters.dwFileFlags = FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE handle = CreateFile2(path, GENERIC_READ | GENERIC_WRITE, 0, OPEN_ALWAYS, &parameters);
    if (handle == INVALID_HANDLE_VALUE) return handle;
    FILE_ATTRIBUTE_TAG_INFO info{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !GetFileSizeEx(handle, &size) || size.QuadPart != 0) {
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}
