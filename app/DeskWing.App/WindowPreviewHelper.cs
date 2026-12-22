using Microsoft.UI.Xaml.Media.Imaging;
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.WindowsRuntime;
using System.Text;

namespace DeskWing.App;

public sealed class AppWindowEntry
{
    public ulong Hwnd { get; init; }
    public string Title { get; init; } = "";
    public string AppName { get; init; } = "";
    public bool IsRecent { get; set; }
    public WriteableBitmap? IconBitmap { get; set; }
    public WriteableBitmap? PreviewBitmap { get; set; }
}

public sealed class MonitorPreviewEntry
{
    public int Index { get; init; }
    public bool IsPrimary { get; init; }
    public string DisplayName { get; init; } = "";
    public string ResolutionText { get; init; } = "";
    public WriteableBitmap? PreviewBitmap { get; set; }
}

public static class WindowPreviewHelper
{
    [StructLayout(LayoutKind.Sequential)]
    private struct RECT { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct BITMAPINFOHEADER
    {
        public uint biSize;
        public int biWidth;
        public int biHeight;
        public ushort biPlanes;
        public ushort biBitCount;
        public uint biCompression;
        public uint biSizeImage;
        public int biXPelsPerMeter;
        public int biYPelsPerMeter;
        public uint biClrUsed;
        public uint biClrImportant;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct ICONINFO
    {
        public bool fIcon;
        public int xHotspot;
        public int yHotspot;
        public IntPtr hbmMask;
        public IntPtr hbmColor;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct BITMAP
    {
        public int bmType;
        public int bmWidth;
        public int bmHeight;
        public int bmWidthBytes;
        public ushort bmPlanes;
        public ushort bmBitsPixel;
        public IntPtr bmBits;
    }

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    private static extern IntPtr GetDC(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern int ReleaseDC(IntPtr hWnd, IntPtr hDC);

    [DllImport("user32.dll")]
    private static extern bool PrintWindow(IntPtr hwnd, IntPtr hdcBlt, uint nFlags);

    [DllImport("user32.dll")]
    private static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam, uint fuFlags, uint uTimeout, out IntPtr lpdwResult);

    [DllImport("user32.dll")]
    private static extern bool GetIconInfo(IntPtr hIcon, out ICONINFO piconinfo);

    [DllImport("user32.dll")]
    private static extern bool DestroyIcon(IntPtr hIcon);

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern uint ExtractIconExW(string lpszFile, int nIconIndex, IntPtr[]? phiconLarge, IntPtr[]? phiconSmall, uint nIcons);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateCompatibleDC(IntPtr hdc);

    [DllImport("gdi32.dll")]
    private static extern bool DeleteDC(IntPtr hdc);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateCompatibleBitmap(IntPtr hdc, int nWidth, int nHeight);

    [DllImport("gdi32.dll")]
    private static extern IntPtr SelectObject(IntPtr hdc, IntPtr hgdiobj);

    [DllImport("gdi32.dll")]
    private static extern bool DeleteObject(IntPtr hObject);

    [DllImport("gdi32.dll")]
    private static extern bool BitBlt(IntPtr hdcDest, int xDest, int yDest, int width, int height, IntPtr hdcSrc, int xSrc, int ySrc, uint rop);

    [DllImport("gdi32.dll")]
    private static extern bool StretchBlt(IntPtr hdcDest, int xDest, int yDest, int wDest, int hDest, IntPtr hdcSrc, int xSrc, int ySrc, int wSrc, int hSrc, uint rop);

    [DllImport("gdi32.dll")]
    private static extern int SetStretchBltMode(IntPtr hdc, int mode);

    [DllImport("gdi32.dll")]
    private static extern int GetDIBits(IntPtr hdc, IntPtr hbmp, uint uStartScan, uint cScanLines, byte[] lpvBits, ref BITMAPINFOHEADER lpbi, uint uUsage);

    [DllImport("gdi32.dll")]
    private static extern int GetObjectW(IntPtr hObject, int nCount, out BITMAP lpObject);

    private const uint SRCCOPY = 0x00CC0020;
    private const int HALFTONE = 4;

    public static string GetHumanAppName(ulong hwndVal, string windowTitle)
    {
        try
        {
            IntPtr hwnd = new((long)hwndVal);
            GetWindowThreadProcessId(hwnd, out uint pid);
            if (pid != 0)
            {
                using var proc = Process.GetProcessById((int)pid);
                string? exePath = null;
                try { exePath = proc.MainModule?.FileName; } catch { }
                if (!string.IsNullOrEmpty(exePath) && File.Exists(exePath))
                {
                    var fvi = FileVersionInfo.GetVersionInfo(exePath);
                    if (!string.IsNullOrWhiteSpace(fvi.FileDescription) &&
                        !fvi.FileDescription.Contains("Host", StringComparison.OrdinalIgnoreCase))
                    {
                        return fvi.FileDescription.Trim();
                    }
                    if (!string.IsNullOrWhiteSpace(fvi.ProductName))
                    {
                        return fvi.ProductName.Trim();
                    }
                }
                string pn = proc.ProcessName;
                if (!string.IsNullOrWhiteSpace(pn))
                {
                    if (pn.EndsWith(".Root", StringComparison.OrdinalIgnoreCase))
                    {
                        pn = pn[..^5];
                    }
                    return char.ToUpper(pn[0]) + pn[1..];
                }
            }
        }
        catch { }

        if (!string.IsNullOrWhiteSpace(windowTitle))
        {
            var parts = windowTitle.Split(" - ", StringSplitOptions.RemoveEmptyEntries);
            return parts[^1].Trim();
        }
        return "Application";
    }

    public static WriteableBitmap? ExtractWindowIcon(ulong hwndVal)
    {
        IntPtr hwnd = new((long)hwndVal);
        IntPtr hIcon = IntPtr.Zero;
        bool shouldDestroy = false;

        try
        {
            if (SendMessageTimeoutW(hwnd, 0x007F /*WM_GETICON*/, new IntPtr(1 /*ICON_BIG*/), IntPtr.Zero, 2, 80, out hIcon) == IntPtr.Zero)
            {
                hIcon = IntPtr.Zero;
            }
            if (hIcon == IntPtr.Zero)
            {
                SendMessageTimeoutW(hwnd, 0x007F, IntPtr.Zero /*ICON_SMALL*/, IntPtr.Zero, 2, 80, out hIcon);
            }
            if (hIcon == IntPtr.Zero)
            {
                GetWindowThreadProcessId(hwnd, out uint pid);
                if (pid != 0)
                {
                    using var proc = Process.GetProcessById((int)pid);
                    string? exe = proc.MainModule?.FileName;
                    if (!string.IsNullOrEmpty(exe) && File.Exists(exe))
                    {
                        IntPtr[] large = new IntPtr[1];
                        if (ExtractIconExW(exe, 0, large, null, 1) > 0 && large[0] != IntPtr.Zero)
                        {
                            hIcon = large[0];
                            shouldDestroy = true;
                        }
                    }
                }
            }
            if (hIcon == IntPtr.Zero) return null;
            return HIconToWriteableBitmap(hIcon);
        }
        catch
        {
            return null;
        }
        finally
        {
            if (shouldDestroy && hIcon != IntPtr.Zero) DestroyIcon(hIcon);
        }
    }

    private static WriteableBitmap? HIconToWriteableBitmap(IntPtr hIcon)
    {
        if (!GetIconInfo(hIcon, out ICONINFO ii)) return null;
        try
        {
            if (ii.hbmColor == IntPtr.Zero) return null;
            if (GetObjectW(ii.hbmColor, Marshal.SizeOf<BITMAP>(), out BITMAP bm) == 0) return null;
            int w = bm.bmWidth;
            int h = bm.bmHeight;
            if (w <= 0 || h <= 0 || w > 256 || h > 256) return null;

            IntPtr screenDc = GetDC(IntPtr.Zero);
            if (screenDc == IntPtr.Zero) return null;
            try
            {
                var bmi = new BITMAPINFOHEADER
                {
                    biSize = (uint)Marshal.SizeOf<BITMAPINFOHEADER>(),
                    biWidth = w,
                    biHeight = -h,
                    biPlanes = 1,
                    biBitCount = 32,
                    biCompression = 0
                };
                byte[] pixels = new byte[w * h * 4];
                if (GetDIBits(screenDc, ii.hbmColor, 0, (uint)h, pixels, ref bmi, 0) == 0) return null;

                var wb = new WriteableBitmap(w, h);
                using Stream s = wb.PixelBuffer.AsStream();
                s.Write(pixels, 0, pixels.Length);
                wb.Invalidate();
                return wb;
            }
            finally
            {
                ReleaseDC(IntPtr.Zero, screenDc);
            }
        }
        finally
        {
            if (ii.hbmColor != IntPtr.Zero) DeleteObject(ii.hbmColor);
            if (ii.hbmMask != IntPtr.Zero) DeleteObject(ii.hbmMask);
        }
    }

    public static WriteableBitmap? CaptureWindowThumbnail(ulong hwndVal, int targetW = 240, int targetH = 150)
    {
        IntPtr hwnd = new((long)hwndVal);
        if (!GetWindowRect(hwnd, out RECT rc)) return null;
        int w = rc.Right - rc.Left;
        int h = rc.Bottom - rc.Top;
        if (w < 40 || h < 40) return null;

        IntPtr winDc = GetDC(hwnd);
        if (winDc == IntPtr.Zero) return null;
        IntPtr srcMemDc = CreateCompatibleDC(winDc);
        IntPtr srcBmp = CreateCompatibleBitmap(winDc, w, h);
        IntPtr oldSrc = SelectObject(srcMemDc, srcBmp);

        IntPtr dstMemDc = CreateCompatibleDC(winDc);
        IntPtr dstBmp = CreateCompatibleBitmap(winDc, targetW, targetH);
        IntPtr oldDst = SelectObject(dstMemDc, dstBmp);

        try
        {
            bool ok = PrintWindow(hwnd, srcMemDc, 2 /*PW_RENDERFULLCONTENT*/) || PrintWindow(hwnd, srcMemDc, 0);
            if (!ok) return null;

            SetStretchBltMode(dstMemDc, HALFTONE);
            StretchBlt(dstMemDc, 0, 0, targetW, targetH, srcMemDc, 0, 0, w, h, SRCCOPY);

            var bmi = new BITMAPINFOHEADER
            {
                biSize = (uint)Marshal.SizeOf<BITMAPINFOHEADER>(),
                biWidth = targetW,
                biHeight = -targetH,
                biPlanes = 1,
                biBitCount = 32,
                biCompression = 0
            };
            byte[] pixels = new byte[targetW * targetH * 4];
            if (GetDIBits(dstMemDc, dstBmp, 0, (uint)targetH, pixels, ref bmi, 0) == 0) return null;

            for (int i = 3; i < pixels.Length; i += 4) pixels[i] = 255;
            var wb = new WriteableBitmap(targetW, targetH);
            using Stream s = wb.PixelBuffer.AsStream();
            s.Write(pixels, 0, pixels.Length);
            wb.Invalidate();
            return wb;
        }
        catch
        {
            return null;
        }
        finally
        {
            SelectObject(dstMemDc, oldDst);
            DeleteObject(dstBmp);
            DeleteDC(dstMemDc);
            SelectObject(srcMemDc, oldSrc);
            DeleteObject(srcBmp);
            DeleteDC(srcMemDc);
            ReleaseDC(hwnd, winDc);
        }
    }

    public static WriteableBitmap? CaptureDesktopThumbnail(int targetW = 240, int targetH = 135)
    {
        IntPtr screenDc = GetDC(IntPtr.Zero);
        if (screenDc == IntPtr.Zero) return null;
        int sw = GetSystemMetrics(78 /*SM_CXVIRTUALSCREEN*/);
        int sh = GetSystemMetrics(79 /*SM_CYVIRTUALSCREEN*/);
        int sx = GetSystemMetrics(76 /*SM_XVIRTUALSCREEN*/);
        int sy = GetSystemMetrics(77 /*SM_YVIRTUALSCREEN*/);
        if (sw <= 0 || sh <= 0)
        {
            ReleaseDC(IntPtr.Zero, screenDc);
            return null;
        }

        IntPtr dstDc = CreateCompatibleDC(screenDc);
        IntPtr dstBmp = CreateCompatibleBitmap(screenDc, targetW, targetH);
        IntPtr old = SelectObject(dstDc, dstBmp);
        try
        {
            SetStretchBltMode(dstDc, HALFTONE);
            StretchBlt(dstDc, 0, 0, targetW, targetH, screenDc, sx, sy, sw, sh, SRCCOPY);
            var bmi = new BITMAPINFOHEADER
            {
                biSize = (uint)Marshal.SizeOf<BITMAPINFOHEADER>(),
                biWidth = targetW,
                biHeight = -targetH,
                biPlanes = 1,
                biBitCount = 32,
                biCompression = 0
            };
            byte[] pixels = new byte[targetW * targetH * 4];
            if (GetDIBits(dstDc, dstBmp, 0, (uint)targetH, pixels, ref bmi, 0) == 0) return null;
            for (int i = 3; i < pixels.Length; i += 4) pixels[i] = 255;

            var wb = new WriteableBitmap(targetW, targetH);
            using Stream s = wb.PixelBuffer.AsStream();
            s.Write(pixels, 0, pixels.Length);
            wb.Invalidate();
            return wb;
        }
        catch
        {
            return null;
        }
        finally
        {
            SelectObject(dstDc, old);
            DeleteObject(dstBmp);
            DeleteDC(dstDc);
            ReleaseDC(IntPtr.Zero, screenDc);
        }
    }

    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int nIndex);
}
