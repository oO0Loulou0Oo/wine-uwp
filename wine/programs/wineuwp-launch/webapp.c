/*
 * wineuwp-launch: apps that are web pages
 *
 * Copyright 2026 wine-uwp contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */


/*
 * A package may have no program: its manifest names a StartPage, which Windows shows in WWAHost.exe on EdgeHTML. Here the
 * page is shown by the WebView2 runtime (wine-uwp webview2) in a plain window, with the package folder under a host name
 * that can't exist, as xamlwebview does. Of the Windows.* API the page gets what windows_api has. F11 switches to full
 * screen, and so does a page that asks for it.
 *
 * WINE_UWP_START_PAGE names a page too, for an app whose program does nothing but show one.
 *
 * Wine shows nothing of a child window that belongs to another process, which the browser's is. So the view is asked of
 * webview2host as a composition controller, which it shows with pictures of the page, here streamed by the browser.
 *
 * WebView2's interfaces are reached by slot, as in webview2host.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"
#include "objbase.h"

#include "launch.h"

#define CALL(type, obj, slot, ...) ((type)(*(void ***)(obj))[slot])( (obj), ##__VA_ARGS__ )

typedef HRESULT (WINAPI *fn_ptr)( void *, void * );
typedef HRESULT (WINAPI *fn_ptr2)( void *, void *, void * );
typedef HRESULT (WINAPI *fn_int)( void *, int );
typedef HRESULT (WINAPI *fn_rect)( void *, RECT );
typedef HRESULT (WINAPI *fn_map)( void *, const WCHAR *, const WCHAR *, int );
typedef HRESULT (WINAPI *create_environment_fn)( UINT_PTR, UINT_PTR, const WCHAR *, void *, void * );

static const GUID IID_Environment3 = {0x80a22ae3,0xbe7c,0x4ce2,{0xaf,0xe1,0x5a,0x50,0x05,0x6c,0xde,0xeb}};
static const GUID IID_Controller = {0x4d00c0d1,0x9434,0x4eb6,{0x80,0x78,0x86,0x97,0xa5,0x60,0x33,0x4f}};
static const GUID IID_WebView2_3 = {0xa0d6df20,0x3b92,0x416d,{0xaa,0x0c,0x43,0x7a,0x9c,0x72,0x78,0x57}};

enum
{
    ENV_CreateCompositionController = 9,
    CTL_put_Bounds = 6, CTL_MoveFocus = 12, CTL_add_AcceleratorKeyPressed = 19, CTL_Close = 24, CTL_get_CoreWebView2 = 25,
    WV_get_Settings = 3, WV_Navigate = 5, WV_AddScript = 27, WV_add_ContainsFullScreenElementChanged = 52, WV_get_ContainsFullScreenElement = 54,
    WV_SetVirtualHostNameToFolderMapping = 71,
    SET_put_IsStatusBarEnabled = 10, SET_put_AreDevToolsEnabled = 12, SET_put_AreDefaultContextMenusEnabled = 14,
    KEY_get_KeyEventKind = 3, KEY_get_VirtualKey = 4, KEY_put_Handled = 8,
};

#define PACKAGE_HOST L"ms-appx-web.example"

static HWND window;
static void *controller, *browser;
static const WCHAR *package_dir;
static WCHAR address[2048];
static BOOL full_screen;
static DWORD exit_code;

static void set_full_screen( BOOL full )
{
    static WINDOWPLACEMENT placement = { sizeof(placement) };
    MONITORINFO info = { sizeof(info) };
    DWORD style = GetWindowLongW( window, GWL_STYLE );

    if (full == full_screen) return;
    full_screen = full;
    if (full)
    {
        GetWindowPlacement( window, &placement );
        GetMonitorInfoW( MonitorFromWindow( window, MONITOR_DEFAULTTONEAREST ), &info );
        SetWindowLongW( window, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW );
        SetWindowPos( window, HWND_TOP, info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right - info.rcMonitor.left,
                      info.rcMonitor.bottom - info.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER );
    }
    else
    {
        SetWindowLongW( window, GWL_STYLE, style | WS_OVERLAPPEDWINDOW );
        SetWindowPlacement( window, &placement );
        SetWindowPos( window, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER );
    }
}

static LRESULT CALLBACK window_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    RECT rect;

    switch (msg)
    {
    case WM_SIZE:
        GetClientRect( hwnd, &rect );
        if (controller && wp != SIZE_MINIMIZED) CALL( fn_rect, controller, CTL_put_Bounds, rect );
        return 0;
    case WM_SETFOCUS:
        if (controller) CALL( fn_int, controller, CTL_MoveFocus, 0 /* programmatic */ );
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_F11) set_full_screen( !full_screen );
        return 0;
    case WM_DESTROY:
        if (controller) ((HRESULT (WINAPI *)( void * ))(*(void ***)controller)[CTL_Close])( controller );
        PostQuitMessage( exit_code );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

static void give_up( const WCHAR *what, HRESULT hr )
{
    fail( L"%s (error %#lx)", what, hr );
    exit_code = 1;
    DestroyWindow( window );
}

/* ---- WebView2's callbacks: static objects, which live as long as the process ---- */

struct callback
{
    void **vtbl;
    HRESULT (*fn)( void *a, void *b );
};

static HRESULT WINAPI callback_QueryInterface( struct callback *cb, REFIID iid, void **out )
{
    /* the runtime asks for the handler's own interface, whose id says nothing we need */
    if (IsEqualGUID( iid, &IID_IMarshal ) || IsEqualGUID( iid, &IID_IAgileObject ))
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    *out = cb;
    return S_OK;
}
static ULONG WINAPI callback_AddRef( struct callback *cb ) { return 2; }
static ULONG WINAPI callback_Release( struct callback *cb ) { return 1; }
static HRESULT WINAPI callback_Invoke( struct callback *cb, void *a, void *b ) { return cb->fn( a, b ); }

static void *callback_vtbl[] = { callback_QueryInterface, callback_AddRef, callback_Release, callback_Invoke };

static HRESULT on_key( void *sender, void *args )
{
    UINT key = 0;
    int kind = 0;

    CALL( fn_ptr, args, KEY_get_KeyEventKind, &kind );
    CALL( fn_ptr, args, KEY_get_VirtualKey, &key );
    if (key != VK_F11) return S_OK;
    CALL( fn_int, args, KEY_put_Handled, TRUE );
    if (!kind /* down */) set_full_screen( !full_screen );
    return S_OK;
}

static HRESULT on_full_screen( void *sender, void *args )
{
    BOOL full = FALSE;

    CALL( fn_ptr, browser, WV_get_ContainsFullScreenElement, &full );
    set_full_screen( full );
    return S_OK;
}

/* What Construct 2's start script calls before it runs the game. */
static const WCHAR windows_api[] =
    L"if (!window.Windows) window.Windows = { UI: {"
    L"  Core: { SystemNavigationManager: { getForCurrentView: () => new EventTarget() } }, ViewManagement: {"
    L"  ApplicationViewScaling: { trySetDisableLayoutScaling: () => false },"
    L"  ApplicationViewBoundsMode: { useVisible: 0, useCoreWindow: 1 },"
    L"  ApplicationView: { getForCurrentView: () => ({"
    L"    setDesiredBoundsMode: () => false, tryEnterFullScreenMode: () => false,"
    L"    exitFullScreenMode: () => { if (document.fullscreenElement) document.exitFullscreen(); },"
    L"    get isFullScreenMode() { return !!document.fullscreenElement; } }) } } } };";

static HRESULT on_script_added( void *result, void *id )
{
    HRESULT hr = CALL( fn_ptr, browser, WV_Navigate, address );

    if (FAILED(hr)) give_up( L"Cannot open the app's start page", hr );
    else CALL( fn_int, controller, CTL_MoveFocus, 0 /* programmatic */ );
    return S_OK;
}

static HRESULT on_controller( void *result, void *created )
{
    static struct callback key = { callback_vtbl, on_key }, full = { callback_vtbl, on_full_screen },
                           added = { callback_vtbl, on_script_added };
    HRESULT hr = (LONG_PTR)result;
    void *settings, *browser3;
    INT64 token;
    RECT rect;

    if (FAILED(hr) || !created)
    {
        give_up( L"The WebView2 runtime made no view", hr );
        return S_OK;
    }
    if (FAILED(hr = IUnknown_QueryInterface( (IUnknown *)created, &IID_Controller, &controller )) ||
        FAILED(hr = CALL( fn_ptr, controller, CTL_get_CoreWebView2, &browser )) ||
        FAILED(hr = IUnknown_QueryInterface( (IUnknown *)browser, &IID_WebView2_3, &browser3 )))
    {
        give_up( L"The WebView2 runtime is too old", hr );
        return S_OK;
    }
    if (SUCCEEDED(CALL( fn_ptr, browser, WV_get_Settings, &settings )))
    {
        CALL( fn_int, settings, SET_put_IsStatusBarEnabled, FALSE );
        CALL( fn_int, settings, SET_put_AreDevToolsEnabled, FALSE );
        CALL( fn_int, settings, SET_put_AreDefaultContextMenusEnabled, FALSE );
        IUnknown_Release( (IUnknown *)settings );
    }
    CALL( fn_ptr2, controller, CTL_add_AcceleratorKeyPressed, &key, &token );
    CALL( fn_ptr2, browser, WV_add_ContainsFullScreenElementChanged, &full, &token );
    CALL( fn_map, browser3, WV_SetVirtualHostNameToFolderMapping, PACKAGE_HOST, package_dir, 0 /* deny other sites */ );
    IUnknown_Release( (IUnknown *)browser3 );
    GetClientRect( window, &rect );
    CALL( fn_rect, controller, CTL_put_Bounds, rect );
    if (FAILED(CALL( fn_ptr2, browser, WV_AddScript, (void *)windows_api, &added ))) on_script_added( NULL, NULL );
    return S_OK;
}

static HRESULT on_environment( void *result, void *environment )
{
    static struct callback made = { callback_vtbl, on_controller };
    HRESULT hr = (LONG_PTR)result;
    void *environment3;

    if (SUCCEEDED(hr) && SUCCEEDED(hr = IUnknown_QueryInterface( (IUnknown *)environment, &IID_Environment3, &environment3 )))
        hr = CALL( fn_ptr2, environment3, ENV_CreateCompositionController, window, &made );
    if (FAILED(hr)) give_up( L"The WebView2 runtime does not start", hr );
    return S_OK;
}

/* the runtime wineuwp-setup installed, whose EmbeddedBrowserWebView.dll is webview2host */
static create_environment_fn load_runtime(void)
{
    WCHAR path[MAX_PATH];
    DWORD size = sizeof(path) - 64 * sizeof(WCHAR);
    HMODULE module;

    if (RegGetValueW( HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\ClientState\\"
                      "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}", L"EBWebView", RRF_RT_REG_SZ, NULL, path, &size )) return NULL;
    wcscat( path, L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll" );
    if (!(module = LoadLibraryW( path ))) return NULL;
    return (create_environment_fn)(void *)GetProcAddress( module, "CreateWebViewEnvironmentWithOptionsInternal" );
}

/* Shows a page of the package, or one on the web, until its window is closed. */
int run_web_app( const WCHAR *stage, const WCHAR *page )
{
    static struct callback made = { callback_vtbl, on_environment };
    WNDCLASSW class = { .lpfnWndProc = window_proc, .hInstance = GetModuleHandleW( NULL ), .lpszClassName = L"wineuwp_webapp" };
    WCHAR title[256] = L"", family[256] = L"", local[MAX_PATH] = L"", data[MAX_PATH * 2];
    create_environment_fn create;
    HRESULT hr;
    MSG msg;

    package_dir = stage;
    if (!wcsnicmp( page, L"https://", 8 ) || !wcsnicmp( page, L"http://", 7 )) lstrcpynW( address, page, ARRAY_SIZE(address) );
    else
    {
        static const WCHAR *const schemes[] = { L"ms-appx-web:///", L"ms-appx:///" };
        unsigned int i;
        WCHAR *p;

        for (i = 0; i < ARRAY_SIZE(schemes); i++)
            if (!wcsnicmp( page, schemes[i], wcslen( schemes[i] ) )) page += wcslen( schemes[i] );
        while (*page == '/' || *page == '\\') page++;
        swprintf( address, ARRAY_SIZE(address), L"https://" PACKAGE_HOST L"/%.1900s", page );
        for (p = address; *p; p++) if (*p == '\\') *p = '/';
    }

    if (!(create = load_runtime()))
    {
        fail( L"This app is a web page and needs the WebView2 runtime: run \"wine-uwp webview2 --online\" first" );
        return 1;
    }
    GetEnvironmentVariableW( L"WINE_UWP_WINDOW_TITLE", title, ARRAY_SIZE(title) );
    GetEnvironmentVariableW( L"WINE_UWP_PACKAGE_FAMILY_NAME", family, ARRAY_SIZE(family) );
    GetEnvironmentVariableW( L"LOCALAPPDATA", local, ARRAY_SIZE(local) );
    swprintf( data, ARRAY_SIZE(data), L"%s\\Packages\\%s\\LocalCache\\WebView2", local, family );
    /* the browser's processes are desktop programs */
    SetEnvironmentVariableW( L"WINE_UWP_PACKAGE_FULL_NAME", NULL );
    SetEnvironmentVariableW( L"WINE_UWP_PACKAGE_FAMILY_NAME", NULL );
    SetEnvironmentVariableW( L"WINE_UWP_PACKAGE_PATH", NULL );
    SetEnvironmentVariableW( L"WINE_UWP_AUMID", NULL );

    SetEnvironmentVariableW( L"WINE_UWP_WEBVIEW2_STREAM", L"1" );

    CoInitializeEx( NULL, COINIT_APARTMENTTHREADED );
    class.hCursor = LoadCursorW( NULL, (const WCHAR *)IDC_ARROW );
    class.hbrBackground = GetStockObject( BLACK_BRUSH );
    RegisterClassW( &class );
    window = CreateWindowW( class.lpszClassName, title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, NULL, NULL,
                            class.hInstance, NULL );
    ShowWindow( window, SW_SHOW );
    if (FAILED(hr = create( TRUE, 0, data, NULL, &made ))) give_up( L"The WebView2 runtime does not start", hr );
    while (GetMessageW( &msg, NULL, 0, 0 ) > 0)
    {
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    return msg.wParam;
}
