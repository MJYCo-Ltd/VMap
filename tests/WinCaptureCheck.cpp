#ifdef NOGDI
#undef NOGDI
#endif
#include <windows.h>

#include <cstdio>
#include <vector>

static int g_violations = 0;
static bool g_printFailure = false;
static bool g_shortRead = false;

static BOOL TestPrintWindow(HWND, HDC dc, UINT)
{
    if(g_printFailure)
    {
        return FALSE;
    }
    RECT rect{0, 0, 7, 5};
    HBRUSH fill = CreateSolidBrush(RGB(20, 40, 60));
    FillRect(dc, &rect, fill);
    DeleteObject(fill);
    RECT first{0, 0, 7, 1};
    RECT last{0, 4, 7, 5};
    HBRUSH firstBrush = CreateSolidBrush(RGB(10, 30, 50));
    HBRUSH lastBrush = CreateSolidBrush(RGB(70, 90, 110));
    FillRect(dc, &first, firstBrush);
    FillRect(dc, &last, lastBrush);
    DeleteObject(firstBrush);
    DeleteObject(lastBrush);
    return TRUE;
}

static int TestGetDIBits(HDC dc, HBITMAP bitmap, UINT start, UINT lines, LPVOID bits, BITMAPINFO* info, UINT usage)
{
    if(GetCurrentObject(dc, OBJ_BITMAP) == bitmap)
    {
        ++g_violations;
    }
    const int result = ::GetDIBits(dc, bitmap, start, lines, bits, info, usage);
    return g_shortRead && result > 0 ? result - 1 : result;
}

#define PrintWindow TestPrintWindow
#define GetDIBits TestGetDIBits
#include "../SceneCore/WinCapture.cpp"
#undef PrintWindow
#undef GetDIBits

int main()
{
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 7, 5, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if(!hwnd)
    {
        std::puts("hidden window: FAIL");
        return 1;
    }

    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    const bool captured = CaptureWindowRgba(hwnd, rgba, width, height);
    const bool pixels = captured && width == 7 && height == 5 && rgba.size() == 7u * 5u * 4u &&
        rgba[0] == 10 && rgba[1] == 30 && rgba[2] == 50 && rgba[3] == 255 &&
        rgba[static_cast<size_t>(4 * 7) * 4] == 70 &&
        rgba[static_cast<size_t>(4 * 7) * 4 + 1] == 90 &&
        rgba[static_cast<size_t>(4 * 7) * 4 + 2] == 110 &&
        rgba[static_cast<size_t>(4 * 7) * 4 + 3] == 255;
    std::printf("complete RGBA, row order, stride: %s (7x5, %zu bytes)\n", pixels ? "PASS" : "FAIL", rgba.size());
    std::printf("selected bitmap violations: %d (%s)\n", g_violations, g_violations == 0 ? "PASS" : "FAIL");

    g_shortRead = true;
    width = height = 0;
    const bool shortRejected = !CaptureWindowRgba(hwnd, rgba, width, height) && width == 0 && height == 0 && rgba.empty();
    g_shortRead = false;
    std::printf("short read rejected and reset: %s\n", shortRejected ? "PASS" : "FAIL");

    g_printFailure = true;
    width = height = 0;
    const bool printRejected = !CaptureWindowRgba(hwnd, rgba, width, height) && width == 0 && height == 0 && rgba.empty();
    std::printf("PrintWindow failure rejected and reset: %s\n", printRejected ? "PASS" : "FAIL");

    DestroyWindow(hwnd);
    return pixels && g_violations == 0 && shortRejected && printRejected ? 0 : 1;
}
