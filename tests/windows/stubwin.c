/* stubwin: W1's taskbar case (plan §2.2, case 4). A windowed program that shows a top-level window,
 * then loads the adapter and the stubs and calls each one, and reports whether the process's or the
 * window's AppUserModelID changed. It writes its report and two captures of the taskbar (before
 * and after the loads, as BMP files) beside REPORT.
 *
 *   stubwin REPORT ADAPTER (MODULE STUB)...
 *
 * It is run in the console session (a one-time scheduled task with /it), since a program started
 * over SSH has no visible desktop. */
#define COBJMACROS
#include <objbase.h>
#include <propsys.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

/* {9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3}, 5: PKEY_AppUserModel_ID (propkey.h), defined here so the
 * program needs no import library for it. */
static const PROPERTYKEY KEY_AUMID = {
    {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};
/* {886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99}: IID_IPropertyStore. */
static const IID IID_STORE = {0x886D8EEB, 0x8CF2, 0x4446, {0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99}};

typedef HRESULT(WINAPI *get_store_fn)(HWND, REFIID, void **);

static FILE *report;

static void process_aumid(const char *when) {
  PWSTR id = NULL;
  HRESULT hr = GetCurrentProcessExplicitAppUserModelID(&id);
  if (SUCCEEDED(hr) && id != NULL) {
    fprintf(report, "%s: process AppUserModelID %ls\n", when, id);
    CoTaskMemFree(id);
  } else {
    fprintf(report, "%s: process AppUserModelID not set (0x%08lx)\n", when, (unsigned long)hr);
  }
}

static void window_aumid(HWND w, const char *when) {
  HMODULE shell = GetModuleHandleW(L"shell32.dll");
  FARPROC p = shell != NULL ? GetProcAddress(shell, "SHGetPropertyStoreForWindow") : NULL;
  get_store_fn get_store;
  if (p == NULL) {
    fprintf(report, "%s: window AppUserModelID unknown (no SHGetPropertyStoreForWindow)\n", when);
    return;
  }
  memcpy(&get_store, &p, sizeof get_store);
  IPropertyStore *ps = NULL;
  HRESULT hr = get_store(w, &IID_STORE, (void **)&ps);
  if (FAILED(hr) || ps == NULL) {
    fprintf(report, "%s: window property store unavailable (0x%08lx)\n", when, (unsigned long)hr);
    return;
  }
  PROPVARIANT v;
  PropVariantInit(&v);
  hr = IPropertyStore_GetValue(ps, &KEY_AUMID, &v);
  if (SUCCEEDED(hr) && v.vt == VT_LPWSTR)
    fprintf(report, "%s: window AppUserModelID %ls\n", when, v.pwszVal);
  else
    fprintf(report, "%s: window AppUserModelID not set (vt %u)\n", when, (unsigned)v.vt);
  PropVariantClear(&v);
  IPropertyStore_Release(ps);
}

/* The taskbar's rectangle, captured into a 24-bit BMP at `path`. */
static void capture_taskbar(const char *path) {
  HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
  RECT r;
  if (tray == NULL || !GetWindowRect(tray, &r)) {
    fprintf(report, "capture %s: no taskbar window\n", path);
    return;
  }
  int w = r.right - r.left, h = r.bottom - r.top;
  HDC screen = GetDC(NULL);
  HDC mem = CreateCompatibleDC(screen);
  HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
  HGDIOBJ old = SelectObject(mem, bmp);
  BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY);
  SelectObject(mem, old);
  BITMAPINFOHEADER bi;
  memset(&bi, 0, sizeof bi);
  bi.biSize = (DWORD)sizeof bi;
  bi.biWidth = w;
  bi.biHeight = h;
  bi.biPlanes = 1;
  bi.biBitCount = 24;
  bi.biCompression = BI_RGB;
  DWORD stride = ((DWORD)w * 3u + 3u) & ~3u;
  DWORD size = stride * (DWORD)h;
  BYTE *pixels = HeapAlloc(GetProcessHeap(), 0, size);
  if (pixels != NULL && GetDIBits(mem, bmp, 0, (UINT)h, pixels, (BITMAPINFO *)&bi, DIB_RGB_COLORS)) {
    BITMAPFILEHEADER fh;
    memset(&fh, 0, sizeof fh);
    fh.bfType = 0x4d42;
    fh.bfOffBits = (DWORD)(sizeof fh + sizeof bi);
    fh.bfSize = fh.bfOffBits + size;
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
      fwrite(&fh, sizeof fh, 1, f);
      fwrite(&bi, sizeof bi, 1, f);
      fwrite(pixels, 1, size, f);
      fclose(f);
      fprintf(report, "capture %s: taskbar %dx%d at (%ld,%ld)\n", path, w, h, r.left, r.top);
    }
  }
  if (pixels != NULL) HeapFree(GetProcessHeap(), 0, pixels);
  DeleteObject(bmp);
  DeleteDC(mem);
  ReleaseDC(NULL, screen);
}

static void pump(DWORD ms) {
  DWORD end = GetTickCount() + ms;
  while ((LONG)(end - GetTickCount()) > 0) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
    Sleep(20);
  }
}

static int load_and_call(int argc, char **argv) {
  wchar_t w[1024];
  MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, w, 1024);
  if (LoadLibraryW(w) == NULL) {
    fprintf(report, "adapter not loaded: error %lu\n", (unsigned long)GetLastError());
    return 1;
  }
  int bad = 0;
  for (int i = 3; i + 1 < argc; i += 2) {
    MultiByteToWideChar(CP_UTF8, 0, argv[i + 1], -1, w, 1024);
    HMODULE h = LoadLibraryW(w);
    if (h == NULL) {
      fprintf(report, "%s: not loaded, error %lu\n", argv[i], (unsigned long)GetLastError());
      bad++;
      continue;
    }
    /* The stubs of W1 have names without `__` or a trailing `_`, so <C> is the name itself. */
    char sym[200];
    snprintf(sym, sizeof sym, "logos_%s_MODULE_name", argv[i]);
    FARPROC p = GetProcAddress(h, sym);
    const char *(*name)(void);
    if (p == NULL) {
      fprintf(report, "%s: no %s\n", argv[i], sym);
      bad++;
      continue;
    }
    memcpy(&name, &p, sizeof name);
    if (strcmp(name(), argv[i]) != 0) bad++;
  }
  fprintf(report, "%d stubs loaded and called, %d failures\n", (argc - 3) / 2, bad);
  return bad != 0;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
  (void)prev;
  (void)cmd;
  int argc;
  LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (wargv == NULL || argc < 5 || (argc - 3) % 2 != 0) return 2;
  char **argv = HeapAlloc(GetProcessHeap(), 0, sizeof(char *) * (size_t)argc);
  for (int i = 0; i < argc; i++) {
    argv[i] = HeapAlloc(GetProcessHeap(), 0, 1024);
    WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], 1024, NULL, NULL);
  }
  report = fopen(argv[1], "w");
  if (report == NULL) return 1;
  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

  WNDCLASSW wc;
  memset(&wc, 0, sizeof wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = inst;
  wc.lpszClassName = L"lcn_stubwin";
  RegisterClassW(&wc);
  HWND win = CreateWindowExW(0, L"lcn_stubwin", L"lcn stubwin (W1)", WS_OVERLAPPEDWINDOW, 100, 100, 480, 240,
                             NULL, NULL, inst, NULL);
  ShowWindow(win, show == 0 ? SW_SHOWNORMAL : show);
  UpdateWindow(win);
  pump(3000);

  char path[1100];
  process_aumid("before");
  window_aumid(win, "before");
  snprintf(path, sizeof path, "%s.before.bmp", argv[1]);
  capture_taskbar(path);

  int rc = load_and_call(argc, argv);
  pump(3000);

  process_aumid("after");
  window_aumid(win, "after");
  snprintf(path, sizeof path, "%s.after.bmp", argv[1]);
  capture_taskbar(path);

  DestroyWindow(win);
  CoUninitialize();
  fclose(report);
  return rc;
}
