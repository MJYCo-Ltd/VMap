#include "WinCapture.h"

#ifdef _WIN32
#ifdef NOGDI
#undef NOGDI
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#endif

bool CaptureWindowRgba(void* windowHandle, std::vector<unsigned char>& rgba, int& width, int& height)
{
    rgba.clear();
    width = 0;
    height = 0;
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(windowHandle);
    if(!hwnd)
    {
        return false;
    }
    RECT rect{};
    if(!GetClientRect(hwnd, &rect))
    {
        return false;
    }
    width = rect.right - rect.left;
    height = rect.bottom - rect.top;
    if(width <= 0 || height <= 0 || width > 65535 || height > 65535)
    {
        width = 0;
        height = 0;
        return false;
    }
    HDC windowDc = GetDC(hwnd);
    if(!windowDc)
    {
        width = 0;
        height = 0;
        return false;
    }
    HDC memoryDc = CreateCompatibleDC(windowDc);
    HBITMAP bitmap = memoryDc ? CreateCompatibleBitmap(windowDc, width, height) : nullptr;
    if(!memoryDc || !bitmap)
    {
        if(bitmap)
        {
            DeleteObject(bitmap);
        }
        if(memoryDc)
        {
            DeleteDC(memoryDc);
        }
        ReleaseDC(hwnd, windowDc);
        width = 0;
        height = 0;
        return false;
    }
    HGDIOBJ previous = SelectObject(memoryDc, bitmap);
    if(!previous || previous == HGDI_ERROR)
    {
        DeleteDC(memoryDc);
        DeleteObject(bitmap);
        ReleaseDC(hwnd, windowDc);
        width = 0;
        height = 0;
        return false;
    }
    const BOOL printed = PrintWindow(hwnd, memoryDc, PW_RENDERFULLCONTENT);
    HGDIOBJ selected = SelectObject(memoryDc, previous);
    const bool restored = selected == bitmap;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    std::vector<unsigned char> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    const int lines = printed && restored ?
        GetDIBits(memoryDc, bitmap, 0, static_cast<UINT>(height), bgra.data(), &info, DIB_RGB_COLORS) : 0;
    DeleteDC(memoryDc);
    DeleteObject(bitmap);
    ReleaseDC(hwnd, windowDc);
    if(!printed || !restored || lines != height)
    {
        width = 0;
        height = 0;
        return false;
    }
    rgba.resize(bgra.size());
    for(size_t i = 0; i < bgra.size(); i += 4)
    {
        rgba[i] = bgra[i + 2];
        rgba[i + 1] = bgra[i + 1];
        rgba[i + 2] = bgra[i];
        rgba[i + 3] = 255;
    }
    return true;
#else
    (void)windowHandle;
    return false;
#endif
}
