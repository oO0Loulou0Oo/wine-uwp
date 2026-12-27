/*
 * Windows.UI.Xaml.Controls.WebView on the WebView2 runtime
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
 * XAML's own WebView is EdgeHTML in processes of its own, which Wine does not have. This one is a Grid that is
 * extended through XAML's composition (the control is the outer object, so it goes anywhere a UIElement goes) with
 * IWebView and IWebView2 on top, and the page is shown by the WebView2 runtime through webview2host: a popup over the
 * element, which a timer keeps in place.
 *
 * - ms-appx-web:, ms-appx: and ms-appdata: pages are served from their folders under host names that can't exist
 *   (.example); the app sees its own addresses.
 * - ms-local-stream: pages (NavigateToLocalStreamUri) come from the app's resolver, request by request.
 * - window.external.notify is added to every page and raises ScriptNotify, for the pages Windows takes it from: the app's
 *   own and those in its manifest's ApplicationContentUriRules.
 * - Without the runtime in the prefix the class is Windows.UI.Xaml.dll's own again.
 *
 * All of it runs on the thread that made the control, as XAML requires. Interfaces without a header in Wine are
 * reached by slot, as in webview2host; the slots are those of the metadata and of WebView2's published layouts.
 */

#include <stdarg.h>
#include <stdlib.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "winreg.h"
#include "shellapi.h"
#include "winstring.h"
#include "objbase.h"
#include "initguid.h"
#include "activation.h"
#include "roapi.h"
#include "shlwapi.h"
#include "xmllite.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(xamlwebview);

typedef struct { INT64 value; } token;
typedef struct { float x, y, w, h; } rectf;
typedef struct { BYTE a, r, g, b; } color;

#define VTBL(obj) (*(void ***)(obj))
#define CALL(type, obj, slot, ...) ((type)VTBL(obj)[slot])( (obj), ##__VA_ARGS__ )
#define RELEASE(p) do { if (p) { IUnknown_Release( (IUnknown *)(p) ); (p) = NULL; } } while (0)

typedef HRESULT (WINAPI *fn_void)( void * );
typedef HRESULT (WINAPI *fn_ptr)( void *, void * );
typedef HRESULT (WINAPI *fn_ptr2)( void *, void *, void * );
typedef HRESULT (WINAPI *fn_int)( void *, int );
typedef HRESULT (WINAPI *fn_color)( void *, color );
typedef HRESULT (WINAPI *fn_rect)( void *, RECT );
typedef HRESULT (WINAPI *fn_rectf)( void *, rectf, rectf * );
typedef HRESULT (WINAPI *fn_map)( void *, const WCHAR *, const WCHAR *, int );
typedef HRESULT (WINAPI *fn_filter)( void *, const WCHAR *, int );
typedef HRESULT (WINAPI *fn_response)( void *, void *, int, const WCHAR *, const WCHAR *, void ** );
typedef HRESULT (WINAPI *fn_buffer)( void *, UINT32, void ** );
typedef HRESULT (WINAPI *fn_read)( void *, void *, UINT32, int, void ** );
typedef HRESULT (WINAPI *fn_create)( void *, HWND, void * );
typedef HRESULT (WINAPI *fn_hr_ptr)( void *, HRESULT, void * );
typedef HRESULT (WINAPI *fn_async_done)( void *, void *, int );

static const GUID IID_IWebView_ = {0x5862cc46,0x1f7d,0x479b,{0x92,0xa6,0xde,0x78,0x58,0xfe,0x8d,0x54}};
static const GUID IID_IWebView2_ = {0xd481759e,0x3eff,0x4462,{0x82,0x3d,0xfd,0x52,0xf9,0xba,0x4c,0xc8}};
static const GUID IID_IWebViewFactory4_ = {0x82edac58,0xee6a,0x4c9b,{0xa3,0xa0,0x93,0x47,0xa7,0xd0,0xef,0x4c}};
static const GUID IID_IGridFactory_ = {0xae814041,0xc531,0x43b4,{0xbf,0x99,0x12,0xf5,0x06,0xf7,0xb0,0x1c}};
static const GUID IID_IUIElement_ = {0x676d0be9,0xb65c,0x41c6,{0xba,0x40,0x58,0xcf,0x87,0xf2,0x01,0xc1}};
static const GUID IID_IFrameworkElement_ = {0xa391d09b,0x4a99,0x4b7c,{0x9d,0x8d,0x6f,0xa5,0xd0,0x1f,0x6f,0xbf}};
static const GUID IID_IPopup_ = {0x62418240,0xe6d3,0x4705,{0xa1,0xdc,0x39,0x15,0x64,0x56,0xee,0x29}};
static const GUID IID_INavigationStartingArgs = {0x94cb8668,0x8367,0x43d5,{0x91,0xbb,0x96,0xeb,0xa3,0x7e,0xc7,0x84}};
static const GUID IID_INavigationCompletedArgs = {0x11e6f20b,0xeba7,0x44c0,{0x88,0x9b,0xed,0xeb,0x6a,0x06,0x4d,0xdd}};
static const GUID IID_IContentLoadingArgs = {0x6e2980bb,0x98b8,0x413e,{0x81,0x29,0x97,0x1c,0x6f,0x7e,0x4c,0x8a}};
static const GUID IID_IDOMContentLoadedArgs = {0xc47eba15,0xdc6b,0x4b36,{0x9d,0x80,0x82,0xfb,0x88,0x17,0xb9,0x88}};
static const GUID IID_INotifyArgs = {0xaf0e05f7,0xc4b7,0x44c5,{0xb0,0x9d,0x5c,0xb7,0x05,0x2b,0x3a,0x97}};
static const GUID IID_INotifyArgs2 = {0x0d140f56,0x1dce,0x4fcd,{0x85,0xbc,0x5a,0x55,0x72,0x27,0x3b,0x9c}};
static const GUID IID_ICoreWindowStatic_ = {0x4d239005,0x3c2a,0x41b1,{0x90,0x22,0x53,0x6b,0xb9,0xcf,0x93,0xb1}};
static const GUID IID_ICoreWindowInterop_ = {0x45d64a29,0xa63e,0x4cb6,{0xb4,0x98,0x57,0x81,0xd2,0x98,0xcb,0x4f}};
static const GUID IID_IUriFactory = {0x44a9796f,0x723e,0x4fdf,{0xa2,0x18,0x03,0x3e,0x75,0xb0,0xc0,0x84}};
static const GUID IID_IApplicationDataStatics_ = {0x5612147b,0xe843,0x45e3,{0x94,0xd8,0x06,0x16,0x9e,0x3c,0x8e,0x17}};
static const GUID IID_IStorageItem_ = {0x4207a996,0xca2f,0x42f7,{0xbd,0xe8,0x8b,0x10,0x45,0x7a,0x7f,0x30}};
static const GUID IID_IAsyncInfo_ = {0x00000036,0x0000,0x0000,{0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID IID_IAsyncOperation_String = {0x3e1fe603,0xf897,0x5263,{0xb3,0x28,0x08,0x06,0x42,0x6b,0x8a,0x79}};
static const GUID IID_IAgileObject_ = {0x94ea2b94,0xe9cc,0x49e0,{0xc0,0xff,0xee,0x64,0xca,0x8f,0x5b,0x90}};
static const GUID IID_IBufferFactory_ = {0x71af914d,0xc10f,0x484b,{0xbc,0x50,0x14,0xbc,0x62,0x3b,0x3a,0x27}};
static const GUID IID_IBufferByteAccess_ = {0x905a0fef,0xbc53,0x11df,{0x8c,0x49,0x00,0x1e,0x4f,0xc6,0x86,0xda}};
static const GUID IID_Controller = {0x4d00c0d1,0x9434,0x4eb6,{0x80,0x78,0x86,0x97,0xa5,0x60,0x33,0x4f}};
static const GUID IID_Controller2 = {0xc979903e,0xd4ca,0x4228,{0x92,0xeb,0x47,0xee,0x3f,0xa9,0x6e,0xab}};
static const GUID IID_Environment3 = {0x80a22ae3,0xbe7c,0x4ce2,{0xaf,0xe1,0x5a,0x50,0x05,0x6c,0xde,0xeb}};
static const GUID IID_WebView2_3 = {0xa0d6df20,0x3b92,0x416d,{0xaa,0x0c,0x43,0x7a,0x9c,0x72,0x78,0x57}};

/* slots of XAML's objects */
enum
{
    ELEMENT_get_Opacity = 9, ELEMENT_get_Visibility = 21, ELEMENT_TransformToVisual = 98,
    FRAMEWORK_get_ActualWidth = 13, FRAMEWORK_get_ActualHeight = 14, FRAMEWORK_get_Parent = 40,
    POPUP_get_IsOpen = 8, TRANSFORM_TransformBounds = 9,
};

/* slots of WebView2's */
enum
{
    ENV_CreateWebResourceResponse = 4, ENV_CreateCompositionController = 9,
    CTL_put_IsVisible = 4, CTL_put_Bounds = 6, CTL_MoveFocus = 12, CTL_Close = 24, CTL_get_CoreWebView2 = 25, CTL_put_DefaultBackgroundColor = 27,
    WV_get_Settings = 3, WV_get_Source = 4, WV_Navigate = 5, WV_NavigateToString = 6, WV_add_NavigationStarting = 7,
    WV_add_ContentLoading = 9, WV_add_NavigationCompleted = 15, WV_AddScript = 27, WV_ExecuteScript = 29, WV_Reload = 31,
    WV_add_WebMessageReceived = 34, WV_get_CanGoBack = 38, WV_get_CanGoForward = 39, WV_GoBack = 40, WV_GoForward = 41,
    WV_Stop = 43, WV_add_NewWindowRequested = 44, WV_get_DocumentTitle = 48, WV_add_WebResourceRequested = 55,
    WV_AddWebResourceRequestedFilter = 57, WV_add_DOMContentLoaded = 64,
    WV_SetVirtualHostNameToFolderMapping = 71,
    SET_put_IsStatusBarEnabled = 10, SET_put_AreDevToolsEnabled = 12, SET_put_AreDefaultContextMenusEnabled = 14,
    SET_put_AreHostObjectsAllowed = 16,
};

static HINSTANCE instance;
static const WCHAR class_name[] = L"Windows.UI.Xaml.Controls.WebView";

/* ---- strings ---- */

struct text { WCHAR *s; size_t len, size; };

static void text_add( struct text *t, const WCHAR *s, size_t len )
{
    if (t->len + len + 1 > t->size)
    {
        size_t size = (t->len + len + 1) * 2;
        WCHAR *p = realloc( t->s, size * sizeof(WCHAR) );
        if (!p) return;
        t->s = p;
        t->size = size;
    }
    memcpy( t->s + t->len, s, len * sizeof(WCHAR) );
    t->len += len;
    t->s[t->len] = 0;
}

static void text_puts( struct text *t, const WCHAR *s ) { text_add( t, s, wcslen( s ) ); }

/* a JavaScript string literal; everything outside printable ASCII is escaped */
static void text_literal( struct text *t, const WCHAR *s, size_t len )
{
    WCHAR buf[8];
    size_t i;

    text_puts( t, L"\"" );
    for (i = 0; i < len; i++)
    {
        if (s[i] >= ' ' && s[i] < 0x7f && s[i] != '"' && s[i] != '\\' && s[i] != '<') text_add( t, s + i, 1 );
        else text_add( t, buf, swprintf( buf, ARRAY_SIZE(buf), L"\\u%04x", s[i] ) );
    }
    text_puts( t, L"\"" );
}

/* the string a JSON string literal stands for; anything that is not one gives an empty string */
static HSTRING string_from_json( const WCHAR *s )
{
    HSTRING ret = NULL;
    WCHAR *out, *p;

    if (!s || *s++ != '"' || !(p = out = malloc( (wcslen( s ) + 1) * sizeof(WCHAR) ))) return NULL;
    for (; *s && *s != '"'; s++)
    {
        if (*s != '\\') { *p++ = *s; continue; }
        if (!*++s) break;
        switch (*s)
        {
        case 'b': *p++ = '\b'; break;
        case 'f': *p++ = '\f'; break;
        case 'n': *p++ = '\n'; break;
        case 'r': *p++ = '\r'; break;
        case 't': *p++ = '\t'; break;
        case 'u':
        {
            WCHAR hex[5] = {0};
            int i;
            for (i = 0; i < 4 && s[1]; i++) hex[i] = *++s;
            *p++ = wcstoul( hex, NULL, 16 );
            break;
        }
        default: *p++ = *s; break;
        }
    }
    WindowsCreateString( out, p - out, &ret );
    free( out );
    return ret;
}

static HRESULT get_factory( const WCHAR *name, REFIID iid, void **out )
{
    HSTRING str;
    HRESULT hr = WindowsCreateString( name, wcslen( name ), &str );
    if (FAILED(hr)) return hr;
    hr = RoGetActivationFactory( str, iid, out );
    WindowsDeleteString( str );
    return hr;
}

static HRESULT create_uri( const WCHAR *s, void **uri )
{
    void *factory;
    HSTRING str;
    HRESULT hr;

    *uri = NULL;
    if (!s) return S_OK;
    if (FAILED(hr = get_factory( L"Windows.Foundation.Uri", &IID_IUriFactory, &factory ))) return hr;
    if (SUCCEEDED(hr = WindowsCreateString( s, wcslen( s ), &str )))
    {
        hr = CALL( fn_ptr2, factory, 6 /* CreateUri */, str, uri );
        WindowsDeleteString( str );
    }
    RELEASE( factory );
    return hr;
}

/* ---- the app's addresses and the browser's ---- */

static WCHAR package_dir[MAX_PATH], data_dirs[3][MAX_PATH]; /* LocalState, RoamingState, TempState */

static const struct { const WCHAR *app, *host; const WCHAR *dir; } places[] =
{
    { L"ms-appx-web:///", L"ms-appx-web.example", package_dir },
    { L"ms-appx:///", L"ms-appx-web.example", package_dir },
    { L"ms-appdata:///local/", L"ms-appdata-local.example", data_dirs[0] },
    { L"ms-appdata:///roaming/", L"ms-appdata-roaming.example", data_dirs[1] },
    { L"ms-appdata:///temp/", L"ms-appdata-temp.example", data_dirs[2] },
};

static void init_places(void)
{
    static const int slots[] = { 12 /* LocalFolder */, 13 /* RoamingFolder */, 14 /* TemporaryFolder */ };
    LONG (WINAPI *get_path)( UINT32 *, WCHAR * );
    void *statics, *data, *folder, *item;
    UINT32 len = MAX_PATH;
    int i;

    if (package_dir[0]) return;
    get_path = (void *)GetProcAddress( GetModuleHandleW( L"kernelbase.dll" ), "GetCurrentPackagePath" );
    if (!get_path || get_path( &len, package_dir )) package_dir[0] = 0;
    if (SUCCEEDED(get_factory( L"Windows.Storage.ApplicationData", &IID_IApplicationDataStatics_, &statics )))
    {
        if (SUCCEEDED(CALL( fn_ptr, statics, 6 /* get_Current */, &data )) && data)
        {
            for (i = 0; i < ARRAY_SIZE(slots); i++)
            {
                HSTRING path = NULL;
                if (FAILED(CALL( fn_ptr, data, slots[i], &folder )) || !folder) continue;
                if (SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)folder, &IID_IStorageItem_, &item )))
                {
                    if (SUCCEEDED(CALL( fn_ptr, item, 12 /* get_Path */, &path )))
                        lstrcpynW( data_dirs[i], WindowsGetStringRawBuffer( path, NULL ), MAX_PATH );
                    WindowsDeleteString( path );
                    RELEASE( item );
                }
                RELEASE( folder );
            }
            RELEASE( data );
        }
        RELEASE( statics );
    }
    TRACE( "package %s, data %s\n", debugstr_w( package_dir ), debugstr_w( data_dirs[0] ) );
}

static WCHAR *address_to_browser( const WCHAR *uri )
{
    struct text t = {0};
    int i;

    for (i = 0; i < ARRAY_SIZE(places); i++)
    {
        const WCHAR *path = NULL;
        size_t len = wcslen( places[i].app );

        if (!_wcsnicmp( uri, places[i].app, len )) path = uri + len;
        else if (places[i].dir == package_dir)
        {
            /* the package's name may be written out: ms-appx-web://name/path */
            len--;
            if (!_wcsnicmp( uri, places[i].app, len ) && (path = wcschr( uri + len, '/' ))) path++;
        }
        if (!path) continue;
        text_puts( &t, L"https://" );
        text_puts( &t, places[i].host );
        text_puts( &t, L"/" );
        text_puts( &t, path );
        return t.s;
    }
    return wcsdup( uri );
}

/* the pages an app's resolver serves are all under one host name for the browser */
static const WCHAR stream_host[] = L"https://ms-local-stream.example/";

/* the app's own address, or NULL for a page made from a string. streams is what stream_host stands for. */
static WCHAR *address_to_app( const WCHAR *uri, const WCHAR *streams )
{
    int i;

    if (!uri || !wcsncmp( uri, L"data:", 5 )) return NULL;
    if (streams && !wcsncmp( uri, stream_host, ARRAY_SIZE(stream_host) - 1 ))
    {
        struct text t = {0};
        text_puts( &t, streams );
        text_puts( &t, uri + ARRAY_SIZE(stream_host) - 1 );
        return t.s;
    }
    for (i = 0; i < ARRAY_SIZE(places); i++)
    {
        size_t len = wcslen( places[i].host );
        struct text t = {0};

        if (wcsncmp( uri, L"https://", 8 ) || wcsncmp( uri + 8, places[i].host, len ) || uri[8 + len] != '/') continue;
        text_puts( &t, places[i].app );
        text_puts( &t, uri + 8 + len + 1 );
        return t.s;
    }
    return wcsdup( uri );
}

/* ---- the web addresses the manifest trusts ---- */

static struct rule { struct rule *next; BOOL include; WCHAR match[1]; } *rules;

static void add_rule( IXmlReader *reader )
{
    const WCHAR *match = NULL, *type = NULL;
    struct rule *rule;

    if (IXmlReader_MoveToAttributeByName( reader, L"Match", NULL ) == S_OK) IXmlReader_GetValue( reader, &match, NULL );
    if (!match || !(rule = malloc( offsetof( struct rule, match[wcslen( match ) + 1] ) ))) return;
    wcscpy( rule->match, match );
    if (IXmlReader_MoveToAttributeByName( reader, L"Type", NULL ) == S_OK) IXmlReader_GetValue( reader, &type, NULL );
    rule->include = type && !wcscmp( type, L"include" );
    TRACE( "%s include %d\n", debugstr_w( rule->match ), rule->include );
    rule->next = rules;
    rules = rule;
}

static void init_rules(void)
{
    static BOOL done;
    WCHAR path[MAX_PATH + 32];
    const WCHAR *name;
    IXmlReader *reader;
    IStream *stream;
    XmlNodeType type;

    if (done || !package_dir[0]) return;
    done = TRUE;
    swprintf( path, ARRAY_SIZE(path), L"%s\\AppxManifest.xml", package_dir );
    if (FAILED(SHCreateStreamOnFileEx( path, STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, NULL, &stream ))) return;
    if (SUCCEEDED(CreateXmlReader( &IID_IXmlReader, (void **)&reader, NULL )))
    {
        if (SUCCEEDED(IXmlReader_SetInput( reader, (IUnknown *)stream )))
            while (IXmlReader_Read( reader, &type ) == S_OK)
                if (type == XmlNodeType_Element && SUCCEEDED(IXmlReader_GetLocalName( reader, &name, NULL )) &&
                    !wcscmp( name, L"Rule" )) add_rule( reader );
        IXmlReader_Release( reader );
    }
    IStream_Release( stream );
}

static BOOL has_char( const WCHAR *s, size_t len, WCHAR c )
{
    while (len--) if (*s++ == c) return TRUE;
    return FALSE;
}

/* "https://host/path", where the host may start with "*." for any subdomain and the path is the start of the page's */
static BOOL rule_matches( const WCHAR *match, const WCHAR *uri )
{
    size_t match_len, len, path_len;
    BOOL subdomains = FALSE;

    if (_wcsnicmp( match, L"https://", 8 ) || wcsncmp( uri, L"https://", 8 )) return FALSE;
    match += 8;
    uri += 8;
    while (!wcsncmp( match, L"*.", 2 ))
    {
        subdomains = TRUE;
        match += 2;
    }
    match_len = wcscspn( match, L"/?#" );
    len = wcscspn( uri, L"/?#" );
    if (!match_len || has_char( match, match_len, '*' ) || has_char( uri, len, '@' )) return FALSE;
    if (subdomains)
    {
        /* not all of a top-level domain */
        if (!has_char( match, match_len, '.' ) || len <= match_len || uri[len - match_len - 1] != '.') return FALSE;
        uri += len - match_len;
    }
    else if (len != match_len) return FALSE;
    if (_wcsnicmp( match, uri, match_len )) return FALSE;

    match += match_len;
    uri += match_len;
    path_len = wcslen( match );
    if (path_len && match[path_len - 1] == '*') path_len--;
    return path_len <= 1 || !wcsncmp( match, uri, path_len );
}

/* may the page raise ScriptNotify? As in Windows: the app's own pages, those made from a string, and the web's that the
 * manifest lists. */
static BOOL may_notify( const WCHAR *uri )
{
    const struct rule *rule;
    BOOL ret = FALSE;
    int i;

    if (!uri) return FALSE;
    if (!wcscmp( uri, L"about:blank" ) || !wcsncmp( uri, L"data:", 5 )) return TRUE;
    if (!wcsncmp( uri, stream_host, ARRAY_SIZE(stream_host) - 1 )) return TRUE;
    for (i = 0; i < ARRAY_SIZE(places); i++)
    {
        size_t len = wcslen( places[i].host );
        if (!wcsncmp( uri, L"https://", 8 ) && !wcsncmp( uri + 8, places[i].host, len ) && uri[8 + len] == '/') return TRUE;
    }
    init_rules();
    for (rule = rules; rule; rule = rule->next)
    {
        if (!rule_matches( rule->match, uri )) continue;
        if (!rule->include) return FALSE;
        ret = TRUE;
    }
    return ret;
}

/* ---- IInspectable parts shared by the small objects ---- */

static HRESULT WINAPI any_GetIids( void *iface, ULONG *count, IID **iids )
{
    if (count) *count = 0;
    if (iids) *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI any_GetTrustLevel( void *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

/* ---- event arguments: an address, and what the event adds to it ---- */

enum args_kind { ARGS_STARTING, ARGS_COMPLETED, ARGS_CONTENT, ARGS_DOM, ARGS_NOTIFY };

struct args
{
    void **vtbl;
    void **vtbl2;   /* INotifyEventArgs2 */
    LONG ref;
    enum args_kind kind;
    WCHAR *uri;
    HSTRING value;
    BOOLEAN cancel, success;
    int status;
};

static const struct { const GUID *iid; const WCHAR *name; } args_types[] =
{
    { &IID_INavigationStartingArgs, L"Windows.UI.Xaml.Controls.WebViewNavigationStartingEventArgs" },
    { &IID_INavigationCompletedArgs, L"Windows.UI.Xaml.Controls.WebViewNavigationCompletedEventArgs" },
    { &IID_IContentLoadingArgs, L"Windows.UI.Xaml.Controls.WebViewContentLoadingEventArgs" },
    { &IID_IDOMContentLoadedArgs, L"Windows.UI.Xaml.Controls.WebViewDOMContentLoadedEventArgs" },
    { &IID_INotifyArgs, L"Windows.UI.Xaml.Controls.NotifyEventArgs" },
};

static HRESULT WINAPI args_QueryInterface( struct args *args, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject_ ) ||
        IsEqualGUID( iid, args_types[args->kind].iid ))
        *out = &args->vtbl;
    else if (args->kind == ARGS_NOTIFY && IsEqualGUID( iid, &IID_INotifyArgs2 )) *out = &args->vtbl2;
    else
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement( &args->ref );
    return S_OK;
}

static ULONG WINAPI args_AddRef( struct args *args ) { return InterlockedIncrement( &args->ref ); }

static ULONG WINAPI args_Release( struct args *args )
{
    ULONG ref = InterlockedDecrement( &args->ref );
    if (!ref)
    {
        WindowsDeleteString( args->value );
        free( args->uri );
        free( args );
    }
    return ref;
}

static HRESULT WINAPI args_GetRuntimeClassName( struct args *args, HSTRING *name )
{
    return WindowsCreateString( args_types[args->kind].name, wcslen( args_types[args->kind].name ), name );
}

static HRESULT WINAPI args_get_Uri( struct args *args, void **uri ) { return create_uri( args->uri, uri ); }
static HRESULT WINAPI args_get_Cancel( struct args *args, BOOLEAN *cancel ) { *cancel = args->cancel; return S_OK; }
static HRESULT WINAPI args_put_Cancel( struct args *args, BOOLEAN cancel ) { args->cancel = cancel; return S_OK; }
static HRESULT WINAPI args_get_IsSuccess( struct args *args, BOOLEAN *success ) { *success = args->success; return S_OK; }
static HRESULT WINAPI args_get_WebErrorStatus( struct args *args, int *status ) { *status = args->status; return S_OK; }
static HRESULT WINAPI args_get_Value( struct args *args, HSTRING *value ) { return WindowsDuplicateString( args->value, value ); }

#define ARGS_BASE args_QueryInterface, args_AddRef, args_Release, any_GetIids, args_GetRuntimeClassName, any_GetTrustLevel
static void *starting_vtbl[] = { ARGS_BASE, args_get_Uri, args_get_Cancel, args_put_Cancel };
static void *completed_vtbl[] = { ARGS_BASE, args_get_Uri, args_get_IsSuccess, args_get_WebErrorStatus };
static void *address_vtbl[] = { ARGS_BASE, args_get_Uri };
static void *notify_vtbl[] = { ARGS_BASE, args_get_Value };
static void **const args_vtbls[] = { starting_vtbl, completed_vtbl, address_vtbl, address_vtbl, notify_vtbl };

static struct args *args2_impl( void *iface ) { return CONTAINING_RECORD( iface, struct args, vtbl2 ); }
static HRESULT WINAPI args2_QueryInterface( void *iface, REFIID iid, void **out ) { return args_QueryInterface( args2_impl( iface ), iid, out ); }
static ULONG WINAPI args2_AddRef( void *iface ) { return args_AddRef( args2_impl( iface ) ); }
static ULONG WINAPI args2_Release( void *iface ) { return args_Release( args2_impl( iface ) ); }
static HRESULT WINAPI args2_GetRuntimeClassName( void *iface, HSTRING *name ) { return args_GetRuntimeClassName( args2_impl( iface ), name ); }
static HRESULT WINAPI args2_get_CallingUri( void *iface, void **uri ) { return create_uri( args2_impl( iface )->uri, uri ); }
static void *notify2_vtbl[] = { args2_QueryInterface, args2_AddRef, args2_Release, any_GetIids, args2_GetRuntimeClassName,
                                any_GetTrustLevel, args2_get_CallingUri };

static struct args *create_args( enum args_kind kind, const WCHAR *browser_uri, const WCHAR *streams )
{
    struct args *args = calloc( 1, sizeof(*args) );
    if (!args) return NULL;
    args->vtbl = args_vtbls[kind];
    args->vtbl2 = notify2_vtbl;
    args->ref = 1;
    args->kind = kind;
    args->uri = address_to_app( browser_uri, streams );
    return args;
}

/* ---- IAsyncOperation<HSTRING> for InvokeScriptAsync ---- */

enum { STARTED, COMPLETED, CANCELED, FAILED_ };   /* AsyncStatus */

struct operation
{
    void **vtbl;
    void **info_vtbl;
    LONG ref;
    int status;     /* AsyncStatus */
    HRESULT hr;
    HSTRING result;
    IUnknown *completed;
};

static struct operation *info_impl( void *iface ) { return CONTAINING_RECORD( iface, struct operation, info_vtbl ); }

static HRESULT WINAPI op_QueryInterface( struct operation *op, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject_ ) ||
        IsEqualGUID( iid, &IID_IAsyncOperation_String ))
        *out = &op->vtbl;
    else if (IsEqualGUID( iid, &IID_IAsyncInfo_ )) *out = &op->info_vtbl;
    else
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement( &op->ref );
    return S_OK;
}

static ULONG WINAPI op_AddRef( struct operation *op ) { return InterlockedIncrement( &op->ref ); }

static ULONG WINAPI op_Release( struct operation *op )
{
    ULONG ref = InterlockedDecrement( &op->ref );
    if (!ref)
    {
        WindowsDeleteString( op->result );
        RELEASE( op->completed );
        free( op );
    }
    return ref;
}

static HRESULT WINAPI op_GetRuntimeClassName( void *iface, HSTRING *name )
{
    static const WCHAR str[] = L"Windows.Foundation.IAsyncOperation`1<String>";
    return WindowsCreateString( str, ARRAY_SIZE(str) - 1, name );
}

static HRESULT WINAPI op_put_Completed( struct operation *op, IUnknown *handler )
{
    if (op->completed) return E_ILLEGAL_DELEGATE_ASSIGNMENT;
    if (!handler) return S_OK;
    IUnknown_AddRef( handler );
    op->completed = handler;
    if (op->status != STARTED) CALL( fn_async_done, handler, 3, op, op->status );
    return S_OK;
}

static HRESULT WINAPI op_get_Completed( struct operation *op, IUnknown **handler )
{
    if ((*handler = op->completed)) IUnknown_AddRef( *handler );
    return S_OK;
}

static HRESULT WINAPI op_GetResults( struct operation *op, HSTRING *result )
{
    *result = NULL;
    if (op->status == STARTED) return E_ILLEGAL_METHOD_CALL;
    if (FAILED(op->hr)) return op->hr;
    return WindowsDuplicateString( op->result, result );
}

static void op_finish( struct operation *op, HRESULT hr, HSTRING result )
{
    op->hr = hr;
    op->result = result;
    op->status = FAILED(hr) ? FAILED_ : COMPLETED;
    if (op->completed) CALL( fn_async_done, op->completed, 3, op, op->status );
}

static HRESULT WINAPI info_QueryInterface( void *iface, REFIID iid, void **out ) { return op_QueryInterface( info_impl( iface ), iid, out ); }
static ULONG WINAPI info_AddRef( void *iface ) { return op_AddRef( info_impl( iface ) ); }
static ULONG WINAPI info_Release( void *iface ) { return op_Release( info_impl( iface ) ); }
static HRESULT WINAPI info_get_Id( void *iface, UINT32 *id ) { *id = 1; return S_OK; }
static HRESULT WINAPI info_get_Status( void *iface, int *status ) { *status = info_impl( iface )->status; return S_OK; }
static HRESULT WINAPI info_get_ErrorCode( void *iface, HRESULT *hr ) { *hr = info_impl( iface )->hr; return S_OK; }
static HRESULT WINAPI info_Cancel( void *iface ) { return S_OK; }
static HRESULT WINAPI info_Close( void *iface ) { return S_OK; }

static void *op_vtbl[] = { op_QueryInterface, op_AddRef, op_Release, any_GetIids, op_GetRuntimeClassName, any_GetTrustLevel,
                           op_put_Completed, op_get_Completed, op_GetResults };
static void *op_info_vtbl[] = { info_QueryInterface, info_AddRef, info_Release, any_GetIids, op_GetRuntimeClassName,
                                any_GetTrustLevel, info_get_Id, info_get_Status, info_get_ErrorCode, info_Cancel, info_Close };

/* ---- the control ---- */

enum event
{
    EVENT_LOAD_COMPLETED, EVENT_SCRIPT_NOTIFY, EVENT_NAVIGATION_FAILED, EVENT_STARTING, EVENT_CONTENT, EVENT_DOM,
    EVENT_COMPLETED, EVENT_OTHER, EVENT_COUNT
};

struct listener
{
    struct listener *next;
    IUnknown *handler;
    INT64 id;
    enum event event;
};

struct script   /* waiting for the browser */
{
    struct script *next;
    struct operation *op;
    WCHAR *code;
};

/* The browser's side. Its callbacks hold references, so it can outlive the control for a moment. */
struct page
{
    LONG ref;
    struct webview *view;       /* NULL once the control is gone */
    HWND window, timer;
    void *environment, *controller, *browser;
    void *resolver;             /* IUriToStreamResolver */
    WCHAR *streams;             /* ms-local-stream://name/, which the resolver serves */
    BOOL ready, shown;
    RECT bounds;
    WCHAR *address, *html;      /* what to load when the browser is ready */
    struct script *scripts;
};

struct webview
{
    void **vtbl;                /* the control's identity: IInspectable */
    void **webview_vtbl;
    void **webview2_vtbl;
    LONG ref;
    IInspectable *inner;        /* the Grid's own IInspectable */
    struct page *page;
    struct listener *listeners;
    INT64 next_id;
    WCHAR *source;
    color background;
};

static void page_release( struct page *page )
{
    struct script *script;

    if (InterlockedDecrement( &page->ref )) return;
    while ((script = page->scripts))
    {
        page->scripts = script->next;
        op_Release( script->op );
        free( script->code );
        free( script );
    }
    RELEASE( page->browser );
    RELEASE( page->controller );
    RELEASE( page->environment );
    RELEASE( page->resolver );
    free( page->streams );
    free( page->address );
    free( page->html );
    free( page );
}

static void view_raise( struct webview *view, enum event event, struct args *args )
{
    struct listener *l;
    IUnknown *handlers[16];
    unsigned i, count = 0;

    if (!args) return;
    /* a handler may add or remove listeners, or drop the control */
    for (l = view->listeners; l && count < ARRAY_SIZE(handlers); l = l->next)
    {
        if (l->event != event) continue;
        IUnknown_AddRef( l->handler );
        handlers[count++] = l->handler;
    }
    IUnknown_AddRef( (IUnknown *)view );
    TRACE( "event %d %s to %u listeners\n", event, debugstr_w( args->uri ), count );
    for (i = 0; i < count; i++)
    {
        CALL( fn_ptr2, handlers[i], 3 /* Invoke */, &view->webview_vtbl, args );
        IUnknown_Release( handlers[i] );
    }
    IUnknown_Release( (IUnknown *)view );
}

/* ---- WebView2's callbacks ---- */

typedef HRESULT (*callback_fn)( struct page *page, void *context, void *a, void *b );

struct callback
{
    void **vtbl;
    LONG ref;
    struct page *page;
    void *context;
    callback_fn fn;
};

static HRESULT WINAPI callback_QueryInterface( struct callback *cb, REFIID iid, void **out )
{
    /* the runtime asks for the handler's own interface, whose id says nothing we need */
    if (IsEqualGUID( iid, &IID_IMarshal ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        (IsEqualGUID( iid, &IID_IAgileObject_ ) && cb->page))
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    *out = cb;
    InterlockedIncrement( &cb->ref );
    return S_OK;
}

static ULONG WINAPI callback_AddRef( struct callback *cb ) { return InterlockedIncrement( &cb->ref ); }

static ULONG WINAPI callback_Release( struct callback *cb )
{
    ULONG ref = InterlockedDecrement( &cb->ref );
    if (!ref)
    {
        if (cb->page) page_release( cb->page );
        free( cb );
    }
    return ref;
}

/* completion handlers get (HRESULT, result), event handlers (sender, args) */
static HRESULT WINAPI callback_Invoke( struct callback *cb, void *a, void *b )
{
    return cb->fn( cb->page, cb->context, a, b );
}

static void *callback_vtbl[] = { callback_QueryInterface, callback_AddRef, callback_Release, callback_Invoke };

static struct callback *create_callback( struct page *page, callback_fn fn, void *context )
{
    struct callback *cb = calloc( 1, sizeof(*cb) );
    if (!cb) return NULL;
    cb->vtbl = callback_vtbl;
    cb->ref = 1;
    cb->page = page;
    cb->fn = fn;
    cb->context = context;
    if (page) InterlockedIncrement( &page->ref );
    return cb;
}

static void page_listen( struct page *page, int slot, callback_fn fn )
{
    struct callback *cb = create_callback( page, fn, NULL );
    token unused;
    HRESULT hr;

    if (!cb) return;
    if (FAILED(hr = CALL( fn_ptr2, page->browser, slot, cb, &unused ))) WARN( "slot %d -> %#lx\n", slot, hr );
    callback_Release( cb );
}

static WCHAR *page_source( struct page *page )
{
    WCHAR *source = NULL;
    if (page->browser) CALL( fn_ptr, page->browser, WV_get_Source, &source );
    return source;
}

static HRESULT on_starting( struct page *page, void *context, void *sender, void *event )
{
    struct args *args;
    WCHAR *uri = NULL;

    if (!page->view) return S_OK;
    CALL( fn_ptr, event, 3 /* get_Uri */, &uri );
    if ((args = create_args( ARGS_STARTING, uri, page->streams )))
    {
        view_raise( page->view, EVENT_STARTING, args );
        if (args->cancel) CALL( fn_int, event, 8 /* put_Cancel */, TRUE );
        args_Release( args );
    }
    CoTaskMemFree( uri );
    return S_OK;
}

static void raise_address( struct page *page, enum event event, enum args_kind kind )
{
    WCHAR *uri = page_source( page );
    struct args *args;

    if (page->view && (args = create_args( kind, uri, page->streams )))
    {
        view_raise( page->view, event, args );
        args_Release( args );
    }
    CoTaskMemFree( uri );
}

static HRESULT on_content( struct page *page, void *context, void *sender, void *event )
{
    raise_address( page, EVENT_CONTENT, ARGS_CONTENT );
    return S_OK;
}

static HRESULT on_dom( struct page *page, void *context, void *sender, void *event )
{
    raise_address( page, EVENT_DOM, ARGS_DOM );
    return S_OK;
}

static HRESULT on_completed( struct page *page, void *context, void *sender, void *event )
{
    /* COREWEBVIEW2_WEB_ERROR_STATUS from 12 on: CannotConnect, HostNameNotResolved, OperationCanceled, RedirectFailed */
    static const int statuses[] = { 14, 15, 16, 17 };
    WCHAR *uri = page_source( page );
    BOOL success = FALSE;
    struct args *args;
    int status = 0;

    CALL( fn_ptr, event, 3 /* get_IsSuccess */, &success );
    CALL( fn_ptr, event, 4 /* get_WebErrorStatus */, &status );
    TRACE( "%s success %d status %d\n", debugstr_w( uri ), success, status );
    if (page->view && (args = create_args( ARGS_COMPLETED, uri, page->streams )))
    {
        args->success = !!success;
        args->status = status < 12 ? status : status - 12 < ARRAY_SIZE(statuses) ? statuses[status - 12] : 0;
        view_raise( page->view, EVENT_COMPLETED, args );
        args_Release( args );
    }
    CoTaskMemFree( uri );
    return S_OK;
}

static HRESULT on_message( struct page *page, void *context, void *sender, void *event )
{
    WCHAR *uri = NULL, *message = NULL;
    struct args *args;

    if (!page->view) return S_OK;
    CALL( fn_ptr, event, 3 /* get_Source */, &uri );
    if (!may_notify( uri )) WARN( "message from %s dropped\n", debugstr_w( uri ) );
    else if (SUCCEEDED(CALL( fn_ptr, event, 5 /* TryGetWebMessageAsString */, &message )) && message &&
             (args = create_args( ARGS_NOTIFY, uri, page->streams )))
    {
        TRACE( "notify %s\n", debugstr_w( message ) );
        WindowsCreateString( message, wcslen( message ), &args->value );
        view_raise( page->view, EVENT_SCRIPT_NOTIFY, args );
        args_Release( args );
    }
    CoTaskMemFree( message );
    CoTaskMemFree( uri );
    return S_OK;
}

/* a link for a new window opens in the user's browser, as in Windows */
static HRESULT on_new_window( struct page *page, void *context, void *sender, void *event )
{
    WCHAR *uri = NULL;
    BOOL user = FALSE;

    CALL( fn_int, event, 6 /* put_Handled */, TRUE );
    CALL( fn_ptr, event, 8 /* get_IsUserInitiated */, &user );
    CALL( fn_ptr, event, 3 /* get_Uri */, &uri );
    TRACE( "%s user %d\n", debugstr_w( uri ), user );
    if (user && uri && (!_wcsnicmp( uri, L"https://", 8 ) || !_wcsnicmp( uri, L"http://", 7 )))
        ShellExecuteW( NULL, L"open", uri, NULL, NULL, SW_SHOWNORMAL );
    CoTaskMemFree( uri );
    return S_OK;
}

static HRESULT on_script_done( struct page *page, void *context, void *hr, void *json )
{
    struct operation *op = context;
    TRACE( "%#lx %s\n", (HRESULT)(LONG_PTR)hr, debugstr_w( json ) );
    op_finish( op, (HRESULT)(LONG_PTR)hr, string_from_json( json ) );
    op_Release( op );
    return S_OK;
}

static void page_run_script( struct page *page, struct operation *op, const WCHAR *code )
{
    struct callback *cb = create_callback( page, on_script_done, op );
    HRESULT hr = E_OUTOFMEMORY;

    op_AddRef( op );
    if (cb) hr = CALL( fn_ptr2, page->browser, WV_ExecuteScript, (void *)code, cb );
    if (FAILED(hr))
    {
        op_finish( op, hr, NULL );
        op_Release( op );
    }
    if (cb) callback_Release( cb );
}

static HRESULT page_load( struct page *page )
{
    HRESULT hr = S_OK;

    if (!page->ready) return S_OK;
    if (page->html) hr = CALL( fn_ptr, page->browser, WV_NavigateToString, page->html );
    else if (page->address) hr = CALL( fn_ptr, page->browser, WV_Navigate, page->address );
    TRACE( "%s -> %#lx\n", page->html ? "string" : debugstr_w( page->address ), hr );
    free( page->html );
    free( page->address );
    page->html = page->address = NULL;
    return hr;
}

static HRESULT on_bridge_added( struct page *page, void *context, void *hr, void *id )
{
    struct script *script;

    page->ready = TRUE;
    page_load( page );
    while ((script = page->scripts))
    {
        page->scripts = script->next;
        page_run_script( page, script->op, script->code );
        op_Release( script->op );
        free( script->code );
        free( script );
    }
    return S_OK;
}

/* ---- pages the app serves itself ---- */

struct request
{
    struct page *page;
    void *event, *deferral;     /* WebView2's */
    void *async;                /* what the app or its stream is busy with */
    void *input;                /* IInputStream, once the app gave it */
    IStream *data;
    WCHAR *path;
};

#define WM_REQUEST (WM_USER + 1)

/* The app's operations complete on any thread, the rest belongs on the control's. */
static HRESULT on_async_done( struct page *page, void *context, void *async, void *status )
{
    PostMessageW( context, WM_REQUEST, (int)(LONG_PTR)status, (LPARAM)async );
    return S_OK;
}

static const WCHAR *content_type( const WCHAR *path )
{
    static const struct { const WCHAR *ext, *type; } types[] =
    {
        { L".html", L"text/html" }, { L".htm", L"text/html" }, { L".css", L"text/css" }, { L".js", L"text/javascript" },
        { L".mjs", L"text/javascript" }, { L".json", L"application/json" }, { L".xml", L"text/xml" }, { L".txt", L"text/plain" },
        { L".svg", L"image/svg+xml" }, { L".png", L"image/png" }, { L".jpg", L"image/jpeg" }, { L".jpeg", L"image/jpeg" },
        { L".gif", L"image/gif" }, { L".webp", L"image/webp" }, { L".ico", L"image/x-icon" }, { L".woff", L"font/woff" },
        { L".woff2", L"font/woff2" }, { L".ttf", L"font/ttf" }, { L".otf", L"font/otf" }, { L".mp3", L"audio/mpeg" },
        { L".ogg", L"audio/ogg" }, { L".wav", L"audio/wav" }, { L".mp4", L"video/mp4" }, { L".webm", L"video/webm" },
        { L".wasm", L"application/wasm" },
    };
    size_t len = wcscspn( path, L"?#" ), ext;
    int i;

    for (i = 0; i < ARRAY_SIZE(types); i++)
    {
        ext = wcslen( types[i].ext );
        if (len >= ext && !_wcsnicmp( path + len - ext, types[i].ext, ext )) return types[i].type;
    }
    return L"application/octet-stream";
}

static void request_finish( struct request *req, HRESULT hr )
{
    static const LARGE_INTEGER zero;
    void *response = NULL;
    WCHAR headers[96];

    TRACE( "%s -> %#lx\n", debugstr_w( req->path ), hr );
    swprintf( headers, ARRAY_SIZE(headers), L"Content-Type: %s", content_type( req->path ) );
    if (SUCCEEDED(hr)) IStream_Seek( req->data, zero, STREAM_SEEK_SET, NULL );
    if (SUCCEEDED(CALL( fn_response, req->page->environment, ENV_CreateWebResourceResponse, SUCCEEDED(hr) ? req->data : NULL,
                        SUCCEEDED(hr) ? 200 : 404, SUCCEEDED(hr) ? L"OK" : L"Not Found", SUCCEEDED(hr) ? headers : L"", &response )))
        CALL( fn_ptr, req->event, 5 /* put_Response */, response );
    CALL( fn_void, req->deferral, 3 /* Complete */ );
    RELEASE( response );
    RELEASE( req->async );
    RELEASE( req->input );
    RELEASE( req->data );
    RELEASE( req->deferral );
    RELEASE( req->event );
    page_release( req->page );
    free( req->path );
    free( req );
}

static struct request *requests[64];    /* waiting for an operation; the control's thread only */

/* wait for req->async, whose put_Completed is at the slot */
static void request_wait( struct request *req, int slot )
{
    struct callback *cb = create_callback( NULL, on_async_done, req->page->timer );
    HRESULT hr = E_OUTOFMEMORY;
    int i;

    for (i = 0; i < ARRAY_SIZE(requests) && requests[i]; i++) /* a free place */;
    if (cb && i < ARRAY_SIZE(requests))
    {
        requests[i] = req;
        if (FAILED(hr = CALL( fn_ptr, req->async, slot, cb ))) requests[i] = NULL;
    }
    if (cb) callback_Release( cb );
    if (FAILED(hr)) request_finish( req, hr );
}

static void request_read( struct request *req )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.Buffer";
    void *factory, *buffer = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = get_factory( name, &IID_IBufferFactory_, &factory )))
    {
        hr = CALL( fn_buffer, factory, 6 /* Create */, 0x10000, &buffer );
        RELEASE( factory );
    }
    if (SUCCEEDED(hr)) hr = CALL( fn_read, req->input, 6 /* ReadAsync */, buffer, 0x10000, 1 /* Partial */, &req->async );
    RELEASE( buffer );
    if (FAILED(hr)) request_finish( req, hr );
    else request_wait( req, 8 /* IAsyncOperationWithProgress put_Completed */ );
}

static void request_continue( void *async, int status )
{
    void *buffer = NULL, *access;
    struct request *req;
    UINT32 len = 0;
    BYTE *data;
    HRESULT hr;
    int i;

    for (i = 0; i < ARRAY_SIZE(requests) && (!requests[i] || requests[i]->async != async); i++) /* the one that waits for it */;
    if (i == ARRAY_SIZE(requests)) return;
    req = requests[i];
    requests[i] = NULL;
    if (status != COMPLETED) return request_finish( req, E_FAIL );
    if (!req->input)
    {
        hr = CALL( fn_ptr, async, 8 /* GetResults */, &req->input );
        RELEASE( req->async );
        if (FAILED(hr) || !req->input) return request_finish( req, E_FAIL );
        return request_read( req );
    }
    hr = CALL( fn_ptr, async, 10 /* GetResults */, &buffer );
    RELEASE( req->async );
    if (FAILED(hr) || !buffer) return request_finish( req, E_FAIL );
    CALL( fn_ptr, buffer, 7 /* get_Length */, &len );
    if (len && SUCCEEDED(hr = IUnknown_QueryInterface( (IUnknown *)buffer, &IID_IBufferByteAccess_, &access )))
    {
        if (SUCCEEDED(hr = CALL( fn_ptr, access, 3 /* Buffer */, &data ))) hr = IStream_Write( req->data, data, len, NULL );
        RELEASE( access );
    }
    RELEASE( buffer );
    if (FAILED(hr) || !len) request_finish( req, hr );
    else request_read( req );
}

static HRESULT on_resource( struct page *page, void *context, void *sender, void *event )
{
    void *request = NULL, *app_uri = NULL;
    struct request *req;
    WCHAR *uri = NULL, *address;
    HRESULT hr;

    if (!page->resolver || !page->view || !(req = calloc( 1, sizeof(*req) ))) return S_OK;
    CALL( fn_ptr, event, 3 /* get_Request */, &request );
    if (request) CALL( fn_ptr, request, 3 /* get_Uri */, &uri );
    RELEASE( request );
    address = address_to_app( uri, page->streams );
    CoTaskMemFree( uri );
    if (!address || FAILED(CALL( fn_ptr, event, 6 /* GetDeferral */, &req->deferral )))
    {
        free( address );
        free( req );
        return S_OK;
    }
    InterlockedIncrement( &page->ref );
    req->page = page;
    req->path = address;
    req->event = event;
    IUnknown_AddRef( (IUnknown *)event );
    if (SUCCEEDED(hr = CreateStreamOnHGlobal( NULL, TRUE, &req->data )) && SUCCEEDED(hr = create_uri( address, &app_uri )))
        hr = CALL( fn_ptr2, page->resolver, 6 /* UriToStreamAsync */, app_uri, &req->async );
    RELEASE( app_uri );
    if (FAILED(hr) || !req->async) request_finish( req, E_FAIL );
    else request_wait( req, 6 /* IAsyncOperation put_Completed */ );
    return S_OK;
}

/* the popup can't be seen through, so a transparent page stays on white */
static void page_background( struct page *page )
{
    void *controller2;
    color c = page->view->background;

    if (!page->controller || c.a != 255) return;
    if (FAILED(IUnknown_QueryInterface( (IUnknown *)page->controller, &IID_Controller2, &controller2 ))) return;
    CALL( fn_color, controller2, CTL_put_DefaultBackgroundColor, c );
    RELEASE( controller2 );
}

static const WCHAR bridge[] =
    L"(function(){var w=window.chrome&&chrome.webview;if(!w||!window.external||'notify' in window.external)return;"
    L"window.external.notify=function(s){w.postMessage(String(s));};})();";

static HRESULT on_controller( struct page *page, void *context, void *hr, void *composition )
{
    void *settings, *browser3;
    struct callback *cb;
    int i;

    if (FAILED((HRESULT)(LONG_PTR)hr) || !composition)
    {
        ERR( "no WebView2 controller, hr %#lx\n", (HRESULT)(LONG_PTR)hr );
        return S_OK;
    }
    if (FAILED(IUnknown_QueryInterface( (IUnknown *)composition, &IID_Controller, &page->controller ))) return S_OK;
    if (!page->view)
    {
        CALL( fn_void, page->controller, CTL_Close );
        return S_OK;
    }
    CALL( fn_int, page->controller, CTL_put_IsVisible, FALSE );
    page_background( page );
    if (FAILED(CALL( fn_ptr, page->controller, CTL_get_CoreWebView2, &page->browser ))) return S_OK;
    if (SUCCEEDED(CALL( fn_ptr, page->browser, WV_get_Settings, &settings )))
    {
        CALL( fn_int, settings, SET_put_IsStatusBarEnabled, FALSE );
        CALL( fn_int, settings, SET_put_AreDevToolsEnabled, FALSE );
        CALL( fn_int, settings, SET_put_AreDefaultContextMenusEnabled, FALSE );
        CALL( fn_int, settings, SET_put_AreHostObjectsAllowed, FALSE );
        RELEASE( settings );
    }
    page_listen( page, WV_add_NavigationStarting, on_starting );
    page_listen( page, WV_add_ContentLoading, on_content );
    page_listen( page, WV_add_NavigationCompleted, on_completed );
    page_listen( page, WV_add_WebMessageReceived, on_message );
    page_listen( page, WV_add_NewWindowRequested, on_new_window );
    page_listen( page, WV_add_WebResourceRequested, on_resource );
    CALL( fn_filter, page->browser, WV_AddWebResourceRequestedFilter, L"https://ms-local-stream.example/*", 0 /* all */ );
    if (SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)page->browser, &IID_WebView2_3, &browser3 )))
    {
        page_listen( page, WV_add_DOMContentLoaded, on_dom );
        /* no other site may read the app's files */
        for (i = 0; i < ARRAY_SIZE(places); i++)
            if (places[i].dir[0]) CALL( fn_map, browser3, WV_SetVirtualHostNameToFolderMapping, places[i].host, places[i].dir, 0 /* deny */ );
        RELEASE( browser3 );
    }
    if ((cb = create_callback( page, on_bridge_added, NULL )))
    {
        if (FAILED(CALL( fn_ptr2, page->browser, WV_AddScript, (void *)bridge, cb ))) on_bridge_added( page, NULL, NULL, NULL );
        callback_Release( cb );
    }
    return S_OK;
}

static HRESULT on_environment( struct page *page, void *context, void *hr, void *env )
{
    struct callback *cb;

    if (FAILED((HRESULT)(LONG_PTR)hr) || !env)
    {
        ERR( "no WebView2 environment, hr %#lx\n", (HRESULT)(LONG_PTR)hr );
        return S_OK;
    }
    if (!page->view || FAILED(IUnknown_QueryInterface( (IUnknown *)env, &IID_Environment3, &page->environment ))) return S_OK;
    if ((cb = create_callback( page, on_controller, NULL )))
    {
        CALL( fn_create, page->environment, ENV_CreateCompositionController, page->window, cb );
        callback_Release( cb );
    }
    return S_OK;
}

/* ---- where the page is shown ---- */

static BOOL ancestors_visible( void *element )
{
    void *parent, *iface;
    BOOL visible = TRUE;
    int depth;

    IUnknown_AddRef( (IUnknown *)element );
    for (depth = 0; element && visible && depth < 200; depth++)
    {
        if (SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)element, &IID_IUIElement_, &iface )))
        {
            double opacity = 1;
            int collapsed = 0;
            CALL( fn_ptr, iface, ELEMENT_get_Visibility, &collapsed );
            CALL( fn_ptr, iface, ELEMENT_get_Opacity, &opacity );
            if (collapsed || opacity <= 0) visible = FALSE;
            RELEASE( iface );
        }
        if (SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)element, &IID_IPopup_, &iface )))
        {
            BOOLEAN open = TRUE;
            CALL( fn_ptr, iface, POPUP_get_IsOpen, &open );
            if (!open) visible = FALSE;
            RELEASE( iface );
        }
        parent = NULL;
        if (SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)element, &IID_IFrameworkElement_, &iface )))
        {
            CALL( fn_ptr, iface, FRAMEWORK_get_Parent, &parent );
            RELEASE( iface );
        }
        IUnknown_Release( (IUnknown *)element );
        element = parent;
    }
    if (element) IUnknown_Release( (IUnknown *)element );
    return visible;
}

/* the element's place in the window's client area; FALSE if it is not on screen */
static BOOL view_bounds( struct webview *view, RECT *rect )
{
    void *element, *framework, *transform = NULL;
    double w = 0, h = 0;
    rectf in = {0}, out = {0};
    BOOL ret = FALSE;
    float scale;

    if (FAILED(IInspectable_QueryInterface( view->inner, &IID_IFrameworkElement_, &framework ))) return FALSE;
    CALL( fn_ptr, framework, FRAMEWORK_get_ActualWidth, &w );
    CALL( fn_ptr, framework, FRAMEWORK_get_ActualHeight, &h );
    RELEASE( framework );
    if (w < 1 || h < 1 || !ancestors_visible( view )) return FALSE;
    if (FAILED(IInspectable_QueryInterface( view->inner, &IID_IUIElement_, &element ))) return FALSE;
    in.w = w;
    in.h = h;
    if (SUCCEEDED(CALL( fn_ptr2, element, ELEMENT_TransformToVisual, NULL, &transform )) && transform &&
        SUCCEEDED(CALL( fn_rectf, transform, TRANSFORM_TransformBounds, in, &out )))
    {
        scale = GetDpiForWindow( view->page->window ) / 96.0f;
        SetRect( rect, out.x * scale, out.y * scale, (out.x + out.w) * scale + 0.5f, (out.y + out.h) * scale + 0.5f );
        ret = rect->right > rect->left && rect->bottom > rect->top;
    }
    RELEASE( transform );
    RELEASE( element );
    return ret;
}

static void page_place( struct page *page )
{
    RECT rect;
    BOOL shown;

    if (!page->view || !page->controller) return;
    shown = view_bounds( page->view, &rect );
    if (shown && !EqualRect( &rect, &page->bounds ))
    {
        TRACE( "bounds %s\n", wine_dbgstr_rect( &rect ) );
        page->bounds = rect;
        CALL( fn_rect, page->controller, CTL_put_Bounds, rect );
    }
    if (shown != page->shown)
    {
        TRACE( "shown %d\n", shown );
        page->shown = shown;
        CALL( fn_int, page->controller, CTL_put_IsVisible, shown );
    }
}

static LRESULT CALLBACK timer_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    struct page *page = (struct page *)GetWindowLongPtrW( hwnd, GWLP_USERDATA );

    if (msg == WM_TIMER && page)
    {
        page_place( page );
        return 0;
    }
    if (msg == WM_REQUEST)
    {
        request_continue( (void *)lp, wp );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

static HWND current_window(void)
{
    void *statics, *window = NULL, *interop;
    HWND hwnd = NULL;

    if (FAILED(get_factory( L"Windows.UI.Core.CoreWindow", &IID_ICoreWindowStatic_, &statics ))) return NULL;
    CALL( fn_ptr, statics, 6 /* GetForCurrentThread */, &window );
    if (window && SUCCEEDED(IUnknown_QueryInterface( (IUnknown *)window, &IID_ICoreWindowInterop_, &interop )))
    {
        CALL( fn_ptr, interop, 3 /* get_WindowHandle */, &hwnd );
        RELEASE( interop );
    }
    RELEASE( window );
    RELEASE( statics );
    return hwnd;
}

/* the runtime's EmbeddedBrowserWebView.dll, which is webview2host */
static BOOL find_runtime( WCHAR *path, DWORD count )
{
    DWORD size = count * sizeof(WCHAR);

    if (RegGetValueW( HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\ClientState\\"
                      "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}", L"EBWebView", RRF_RT_REG_SZ, NULL, path, &size )) return FALSE;
#ifdef __x86_64__
#define HOST_DLL L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll"
#else
#define HOST_DLL L"\\EBWebView\\x86\\EmbeddedBrowserWebView.dll"
#endif
    if (wcslen( path ) + ARRAY_SIZE(HOST_DLL) > count) return FALSE;
    wcscat( path, HOST_DLL );
    return GetFileAttributesW( path ) != INVALID_FILE_ATTRIBUTES;
}

static struct page *create_page( struct webview *view )
{
    typedef HRESULT (WINAPI *create_environment_fn)( UINT_PTR, UINT_PTR, const WCHAR *, void *, void * );
    WCHAR path[MAX_PATH], data[MAX_PATH + 32], *slash;
    create_environment_fn create = NULL;
    struct callback *cb;
    struct page *page;
    HMODULE module;
    HRESULT hr;
    static BOOL registered;

    if (!(page = calloc( 1, sizeof(*page) ))) return NULL;
    page->ref = 1;
    page->view = view;
    page->window = current_window();
    if (!registered)
    {
        WNDCLASSW wc = { .lpfnWndProc = timer_proc, .hInstance = instance, .lpszClassName = L"wineuwp_xamlwebview" };
        RegisterClassW( &wc );
        registered = TRUE;
    }
    page->timer = CreateWindowW( L"wineuwp_xamlwebview", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, instance, NULL );
    SetWindowLongPtrW( page->timer, GWLP_USERDATA, (LONG_PTR)page );
    SetTimer( page->timer, 1, 60, NULL );

    init_places();
    lstrcpynW( data, data_dirs[0], MAX_PATH );
    if ((slash = wcsrchr( data, '\\' ))) wcscpy( slash, L"\\LocalCache\\WebView2" );
    if (find_runtime( path, ARRAY_SIZE(path) ) && (module = LoadLibraryW( path )))
        create = (void *)GetProcAddress( module, "CreateWebViewEnvironmentWithOptionsInternal" );
    if (create && (cb = create_callback( page, on_environment, NULL )))
    {
        hr = create( TRUE, 0, slash ? data : NULL, NULL, cb );
        TRACE( "window %p, data %s, environment -> %#lx\n", page->window, debugstr_w( data ), hr );
        callback_Release( cb );
    }
    else ERR( "no WebView2 runtime\n" );
    return page;
}

static void page_close( struct page *page )
{
    int i;

    page->view = NULL;
    for (i = 0; i < ARRAY_SIZE(requests); i++)
    {
        struct request *req = requests[i];
        if (!req || req->page != page) continue;
        requests[i] = NULL;
        request_finish( req, E_ABORT );
    }
    SetWindowLongPtrW( page->timer, GWLP_USERDATA, 0 );
    DestroyWindow( page->timer );
    if (page->controller) CALL( fn_void, page->controller, CTL_Close );
    page_release( page );
}

/* ---- the control's identity ---- */

static HRESULT WINAPI view_QueryInterface( struct webview *view, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable )) *out = &view->vtbl;
    else if (IsEqualGUID( iid, &IID_IWebView_ )) *out = &view->webview_vtbl;
    else if (IsEqualGUID( iid, &IID_IWebView2_ )) *out = &view->webview2_vtbl;
    else
    {
        HRESULT hr;
        *out = NULL;
        if (!view->inner) return E_NOINTERFACE;
        if (FAILED(hr = IInspectable_QueryInterface( view->inner, iid, out ))) TRACE( "no %s\n", debugstr_guid( iid ) );
        return hr;
    }
    InterlockedIncrement( &view->ref );
    return S_OK;
}

static ULONG WINAPI view_AddRef( struct webview *view ) { return InterlockedIncrement( &view->ref ); }

static ULONG WINAPI view_Release( struct webview *view )
{
    ULONG ref = InterlockedDecrement( &view->ref );
    struct listener *l;

    if (ref) return ref;
    TRACE( "%p\n", view );
    view->ref = 0x10000;    /* the Grid takes and drops references while it goes away */
    if (view->page) page_close( view->page );
    while ((l = view->listeners))
    {
        view->listeners = l->next;
        IUnknown_Release( l->handler );
        free( l );
    }
    if (view->inner) IInspectable_Release( view->inner );
    free( view->source );
    free( view );
    return 0;
}

static HRESULT WINAPI view_GetRuntimeClassName( void *iface, HSTRING *name )
{
    return WindowsCreateString( class_name, ARRAY_SIZE(class_name) - 1, name );
}

static void *view_vtbl[] = { view_QueryInterface, view_AddRef, view_Release, any_GetIids, view_GetRuntimeClassName, any_GetTrustLevel };

static HRESULT view_listen( struct webview *view, enum event event, IUnknown *handler, token *out )
{
    struct listener *l, **tail;

    if (!handler) return E_INVALIDARG;
    if (event == EVENT_OTHER || event == EVENT_LOAD_COMPLETED || event == EVENT_NAVIGATION_FAILED) FIXME( "event %d is never raised\n", event );
    if (!(l = calloc( 1, sizeof(*l) ))) return E_OUTOFMEMORY;
    IUnknown_AddRef( handler );
    l->handler = handler;
    l->event = event;
    l->id = ++view->next_id;
    for (tail = &view->listeners; *tail; tail = &(*tail)->next) /* called in the order they were added */;
    *tail = l;
    out->value = l->id;
    return S_OK;
}

static HRESULT view_unlisten( struct webview *view, token id )
{
    struct listener **p, *l;

    for (p = &view->listeners; (l = *p); p = &l->next)
    {
        if (l->id != id.value) continue;
        *p = l->next;
        IUnknown_Release( l->handler );
        free( l );
        break;
    }
    return S_OK;
}

static HRESULT view_navigate( struct webview *view, void *uri )
{
    HSTRING str = NULL;
    HRESULT hr;

    if (!uri) return E_INVALIDARG;
    if (!view->page) return E_FAIL;
    if (FAILED(hr = CALL( fn_ptr, uri, 6 /* get_AbsoluteUri */, &str ))) return hr;
    free( view->source );
    view->source = wcsdup( WindowsGetStringRawBuffer( str, NULL ) );
    WindowsDeleteString( str );
    free( view->page->address );
    free( view->page->html );
    view->page->html = NULL;
    view->page->address = address_to_browser( view->source );
    TRACE( "%s as %s\n", debugstr_w( view->source ), debugstr_w( view->page->address ) );
    return page_load( view->page );
}

/* ---- IWebView ---- */

static struct webview *wv_impl( void *iface ) { return CONTAINING_RECORD( iface, struct webview, webview_vtbl ); }
static HRESULT WINAPI wv_QueryInterface( void *iface, REFIID iid, void **out ) { return view_QueryInterface( wv_impl( iface ), iid, out ); }
static ULONG WINAPI wv_AddRef( void *iface ) { return view_AddRef( wv_impl( iface ) ); }
static ULONG WINAPI wv_Release( void *iface ) { return view_Release( wv_impl( iface ) ); }

static HRESULT WINAPI wv_get_Source( void *iface, void **uri ) { return create_uri( wv_impl( iface )->source, uri ); }
static HRESULT WINAPI wv_put_Source( void *iface, void *uri ) { return view_navigate( wv_impl( iface ), uri ); }

static HRESULT WINAPI wv_no_object( void *iface, void **out )
{
    FIXME( "\n" );
    *out = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI wv_put_AllowedScriptNotifyUris( void *iface, void *uris )
{
    FIXME( "ignored\n" );
    return S_OK;
}

static HRESULT WINAPI wv_add_LoadCompleted( void *iface, IUnknown *h, token *t ) { return view_listen( wv_impl( iface ), EVENT_LOAD_COMPLETED, h, t ); }
static HRESULT WINAPI wv_add_ScriptNotify( void *iface, IUnknown *h, token *t ) { return view_listen( wv_impl( iface ), EVENT_SCRIPT_NOTIFY, h, t ); }
static HRESULT WINAPI wv_add_NavigationFailed( void *iface, IUnknown *h, token *t ) { return view_listen( wv_impl( iface ), EVENT_NAVIGATION_FAILED, h, t ); }
static HRESULT WINAPI wv_remove( void *iface, token t ) { return view_unlisten( wv_impl( iface ), t ); }

static HRESULT WINAPI wv_InvokeScript( void *iface, HSTRING name, UINT32 count, HSTRING *args, HSTRING *result )
{
    FIXME( "%s: only the asynchronous call is there\n", debugstr_w( WindowsGetStringRawBuffer( name, NULL ) ) );
    *result = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI wv_Navigate( void *iface, void *uri ) { return view_navigate( wv_impl( iface ), uri ); }

static HRESULT WINAPI wv_NavigateToString( void *iface, HSTRING html )
{
    struct page *page = wv_impl( iface )->page;

    if (!page) return E_FAIL;
    TRACE( "%s\n", debugstr_w( WindowsGetStringRawBuffer( html, NULL ) ) );
    free( page->address );
    free( page->html );
    page->address = NULL;
    page->html = wcsdup( WindowsGetStringRawBuffer( html, NULL ) );
    return page_load( page );
}

static void *webview_vtbl[] =
{
    wv_QueryInterface, wv_AddRef, wv_Release, any_GetIids, view_GetRuntimeClassName, any_GetTrustLevel,
    wv_get_Source, wv_put_Source, wv_no_object /* get_AllowedScriptNotifyUris */, wv_put_AllowedScriptNotifyUris,
    wv_no_object /* get_DataTransferPackage */, wv_add_LoadCompleted, wv_remove, wv_add_ScriptNotify, wv_remove,
    wv_add_NavigationFailed, wv_remove, wv_InvokeScript, wv_Navigate, wv_NavigateToString,
};

/* ---- IWebView2 ---- */

static struct webview *wv2_impl( void *iface ) { return CONTAINING_RECORD( iface, struct webview, webview2_vtbl ); }
static HRESULT WINAPI wv2_QueryInterface( void *iface, REFIID iid, void **out ) { return view_QueryInterface( wv2_impl( iface ), iid, out ); }
static ULONG WINAPI wv2_AddRef( void *iface ) { return view_AddRef( wv2_impl( iface ) ); }
static ULONG WINAPI wv2_Release( void *iface ) { return view_Release( wv2_impl( iface ) ); }

static void *wv2_browser( void *iface )
{
    struct page *page = wv2_impl( iface )->page;
    return page && page->ready ? page->browser : NULL;
}

static HRESULT browser_flag( void *iface, int slot, BOOLEAN *flag )
{
    void *browser = wv2_browser( iface );
    BOOL value = FALSE;
    if (browser) CALL( fn_ptr, browser, slot, &value );
    *flag = !!value;
    return S_OK;
}

static HRESULT browser_do( void *iface, int slot )
{
    void *browser = wv2_browser( iface );
    return browser ? CALL( fn_void, browser, slot ) : S_OK;
}

static HRESULT WINAPI wv2_get_CanGoBack( void *iface, BOOLEAN *flag ) { return browser_flag( iface, WV_get_CanGoBack, flag ); }
static HRESULT WINAPI wv2_get_CanGoForward( void *iface, BOOLEAN *flag ) { return browser_flag( iface, WV_get_CanGoForward, flag ); }

static HRESULT WINAPI wv2_get_DocumentTitle( void *iface, HSTRING *title )
{
    void *browser = wv2_browser( iface );
    WCHAR *str = NULL;
    HRESULT hr = S_OK;

    *title = NULL;
    if (browser) CALL( fn_ptr, browser, WV_get_DocumentTitle, &str );
    if (str) hr = WindowsCreateString( str, wcslen( str ), title );
    CoTaskMemFree( str );
    return hr;
}

static HRESULT WINAPI wv2_add_NavigationStarting( void *iface, IUnknown *h, token *t ) { return view_listen( wv2_impl( iface ), EVENT_STARTING, h, t ); }
static HRESULT WINAPI wv2_add_ContentLoading( void *iface, IUnknown *h, token *t ) { return view_listen( wv2_impl( iface ), EVENT_CONTENT, h, t ); }
static HRESULT WINAPI wv2_add_DOMContentLoaded( void *iface, IUnknown *h, token *t ) { return view_listen( wv2_impl( iface ), EVENT_DOM, h, t ); }
static HRESULT WINAPI wv2_add_NavigationCompleted( void *iface, IUnknown *h, token *t ) { return view_listen( wv2_impl( iface ), EVENT_COMPLETED, h, t ); }
static HRESULT WINAPI wv2_add_other( void *iface, IUnknown *h, token *t ) { return view_listen( wv2_impl( iface ), EVENT_OTHER, h, t ); }
static HRESULT WINAPI wv2_remove( void *iface, token t ) { return view_unlisten( wv2_impl( iface ), t ); }

static HRESULT WINAPI wv2_GoForward( void *iface ) { return browser_do( iface, WV_GoForward ); }
static HRESULT WINAPI wv2_GoBack( void *iface ) { return browser_do( iface, WV_GoBack ); }
static HRESULT WINAPI wv2_Refresh( void *iface ) { return browser_do( iface, WV_Reload ); }
static HRESULT WINAPI wv2_Stop( void *iface ) { return browser_do( iface, WV_Stop ); }

static HRESULT WINAPI wv2_not_there( void *iface, void *arg, void **out )
{
    FIXME( "%p %p\n", arg, out );
    if (out) *out = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI wv2_CaptureSelectedContent( void *iface, void **out ) { return wv2_not_there( iface, NULL, out ); }

static HRESULT WINAPI wv2_NavigateToLocalStreamUri( void *iface, void *uri, void *resolver )
{
    struct page *page = wv2_impl( iface )->page;
    const WCHAR *str, *path;
    struct text address = {0};
    HSTRING absolute = NULL;
    HRESULT hr;

    if (!uri || !resolver) return E_INVALIDARG;
    if (!page) return E_FAIL;
    if (FAILED(hr = CALL( fn_ptr, uri, 6 /* get_AbsoluteUri */, &absolute ))) return hr;
    str = WindowsGetStringRawBuffer( absolute, NULL );
    TRACE( "%s resolver %p\n", debugstr_w( str ), resolver );
    if (wcsncmp( str, L"ms-local-stream://", 18 ) || !(path = wcschr( str + 18, '/' ))) hr = E_INVALIDARG;
    else
    {
        path++;
        free( page->streams );
        if ((page->streams = calloc( path - str + 1, sizeof(WCHAR) ))) memcpy( page->streams, str, (path - str) * sizeof(WCHAR) );
        IUnknown_AddRef( (IUnknown *)resolver );
        RELEASE( page->resolver );
        page->resolver = resolver;
        free( wv2_impl( iface )->source );
        wv2_impl( iface )->source = wcsdup( str );
        text_puts( &address, stream_host );
        text_puts( &address, path );
        free( page->address );
        free( page->html );
        page->html = NULL;
        page->address = address.s;
        hr = page_load( page );
    }
    WindowsDeleteString( absolute );
    return hr;
}

/* ms-local-stream://package_id/path, the id in hexadecimal as it may hold any character */
static HRESULT WINAPI wv2_BuildLocalStreamUri( void *iface, HSTRING id, HSTRING path, void **uri )
{
    LONG (WINAPI *get_name)( UINT32 *, WCHAR * );
    WCHAR family[128], hex[8];
    struct text t = {0};
    const WCHAR *str;
    UINT32 i, len = ARRAY_SIZE(family);
    HRESULT hr;

    get_name = (void *)GetProcAddress( GetModuleHandleW( L"kernelbase.dll" ), "GetCurrentPackageFamilyName" );
    if (!get_name || get_name( &len, family )) wcscpy( family, L"app" );
    text_puts( &t, L"ms-local-stream://" );
    text_puts( &t, _wcslwr( family ) );
    text_puts( &t, L"_" );
    str = WindowsGetStringRawBuffer( id, &len );
    for (i = 0; i < len; i++) text_add( &t, hex, swprintf( hex, ARRAY_SIZE(hex), L"%02x", str[i] ) );
    str = WindowsGetStringRawBuffer( path, NULL );
    if (*str != '/') text_puts( &t, L"/" );
    text_puts( &t, str );
    TRACE( "%s\n", debugstr_w( t.s ) );
    hr = create_uri( t.s, uri );
    free( t.s );
    return hr;
}

static HRESULT WINAPI wv2_NavigateWithHttpRequestMessage( void *iface, void *message ) { return wv2_not_there( iface, message, NULL ); }

/* name(arguments...) in the page, whose result comes back as a string */
static HRESULT WINAPI wv2_InvokeScriptAsync( void *iface, HSTRING name, void *arguments, void **out )
{
    struct webview *view = wv2_impl( iface );
    struct operation *op;
    struct text code = {0};
    const WCHAR *str;
    UINT32 len;
    void *it;

    *out = NULL;
    str = WindowsGetStringRawBuffer( name, &len );
    text_puts( &code, L"(function(){var f=window[" );
    text_literal( &code, str, len );
    text_puts( &code, L"],r=f(" );
    if (arguments && SUCCEEDED(CALL( fn_ptr, arguments, 6 /* First */, &it )) && it)
    {
        BOOLEAN more = FALSE;
        BOOL first = TRUE;

        CALL( fn_ptr, it, 7 /* get_HasCurrent */, &more );
        while (more)
        {
            HSTRING arg = NULL;
            if (FAILED(CALL( fn_ptr, it, 6 /* get_Current */, &arg ))) break;
            str = WindowsGetStringRawBuffer( arg, &len );
            if (!first) text_puts( &code, L"," );
            text_literal( &code, str, len );
            first = FALSE;
            WindowsDeleteString( arg );
            if (FAILED(CALL( fn_ptr, it, 8 /* MoveNext */, &more ))) break;
        }
        RELEASE( it );
    }
    text_puts( &code, L");return r===undefined||r===null?\"\":String(r);})()" );
    TRACE( "%s\n", debugstr_w( code.s ) );

    if (!view->page || !code.s || !(op = calloc( 1, sizeof(*op) )))
    {
        free( code.s );
        return E_FAIL;
    }
    op->vtbl = op_vtbl;
    op->info_vtbl = op_info_vtbl;
    op->ref = 1;
    op->status = STARTED;
    if (view->page->ready)
    {
        page_run_script( view->page, op, code.s );
        free( code.s );
    }
    else
    {
        struct script *script = calloc( 1, sizeof(*script) ), **tail;
        if (!script)
        {
            free( code.s );
            op_Release( op );
            return E_OUTOFMEMORY;
        }
        script->code = code.s;
        script->op = op;
        op_AddRef( op );
        for (tail = &view->page->scripts; *tail; tail = &(*tail)->next) /* in order */;
        *tail = script;
    }
    *out = op;
    return S_OK;
}

static HRESULT WINAPI wv2_get_DefaultBackgroundColor( void *iface, color *out )
{
    *out = wv2_impl( iface )->background;
    return S_OK;
}

static HRESULT WINAPI wv2_put_DefaultBackgroundColor( void *iface, color value )
{
    TRACE( "a %d r %d g %d b %d\n", value.a, value.r, value.g, value.b );
    wv2_impl( iface )->background = value;
    if (value.a != 255) FIXME( "transparent background\n" );
    if (wv2_impl( iface )->page) page_background( wv2_impl( iface )->page );
    return S_OK;
}

static HRESULT WINAPI wv2_Focus( void *iface, int state, BOOLEAN *focused )
{
    struct page *page = wv2_impl( iface )->page;
    *focused = page && page->shown;
    if (*focused) CALL( fn_int, page->controller, CTL_MoveFocus, 0 /* programmatic */ );
    return S_OK;
}

static void *webview2_vtbl[] =
{
    wv2_QueryInterface, wv2_AddRef, wv2_Release, any_GetIids, view_GetRuntimeClassName, any_GetTrustLevel,
    wv2_get_CanGoBack, wv2_get_CanGoForward, wv2_get_DocumentTitle,
    wv2_add_NavigationStarting, wv2_remove, wv2_add_ContentLoading, wv2_remove, wv2_add_DOMContentLoaded, wv2_remove,
    wv2_GoForward, wv2_GoBack, wv2_Refresh, wv2_Stop,
    wv2_not_there /* CapturePreviewToStreamAsync */, wv2_InvokeScriptAsync, wv2_CaptureSelectedContent,
    wv2_NavigateToLocalStreamUri, wv2_BuildLocalStreamUri, wv2_get_DefaultBackgroundColor, wv2_put_DefaultBackgroundColor,
    wv2_add_NavigationCompleted, wv2_remove,
    wv2_add_other, wv2_remove, wv2_add_other, wv2_remove, wv2_add_other, wv2_remove, wv2_add_other, wv2_remove, /* Frame... */
    wv2_add_other, wv2_remove, wv2_add_other, wv2_remove, wv2_add_other, wv2_remove, /* LongRunningScript, Unsafe, Unviewable */
    wv2_NavigateWithHttpRequestMessage, wv2_Focus,
};

static HRESULT create_webview( void **out )
{
    static const color white = { 255, 255, 255, 255 };
    void *factory, *grid = NULL;
    struct webview *view;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = get_factory( L"Windows.UI.Xaml.Controls.Grid", &IID_IGridFactory_, &factory ))) return hr;
    if (!(view = calloc( 1, sizeof(*view) )))
    {
        RELEASE( factory );
        return E_OUTOFMEMORY;
    }
    view->vtbl = view_vtbl;
    view->webview_vtbl = webview_vtbl;
    view->webview2_vtbl = webview2_vtbl;
    view->ref = 1;
    view->background = white;
    hr = ((HRESULT (WINAPI *)( void *, void *, void **, void ** ))VTBL(factory)[6])( factory, view, (void **)&view->inner, &grid );
    RELEASE( factory );
    TRACE( "%p, grid %p inner %p -> %#lx\n", view, grid, view->inner, hr );
    if (FAILED(hr))
    {
        view_Release( view );
        return hr;
    }
    RELEASE( grid );    /* counted on the control itself */
    view->page = create_page( view );
    *out = view;
    return S_OK;
}

/* ---- the factory ---- */

static void *factory_vtbl[], *factory4_vtbl[];
static struct { void **vtbl, **vtbl4; } factory = { factory_vtbl, factory4_vtbl };

static HRESULT WINAPI factory_QueryInterface( void *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject_ ) ||
        IsEqualGUID( iid, &IID_IActivationFactory ))
        *out = &factory.vtbl;
    else if (IsEqualGUID( iid, &IID_IWebViewFactory4_ )) *out = &factory.vtbl4;
    else
    {
        FIXME( "no %s\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

static ULONG WINAPI factory_AddRef( void *iface ) { return 2; }
static ULONG WINAPI factory_Release( void *iface ) { return 1; }
static HRESULT WINAPI factory_ActivateInstance( void *iface, void **out ) { return create_webview( out ); }

static HRESULT WINAPI factory4_CreateInstanceWithExecutionMode( void *iface, int mode, void **out )
{
    HRESULT hr;
    void *view;

    TRACE( "mode %d\n", mode );
    *out = NULL;
    if (FAILED(hr = create_webview( &view ))) return hr;
    *out = &((struct webview *)view)->webview_vtbl;
    return S_OK;
}

static void *factory_vtbl[] = { factory_QueryInterface, factory_AddRef, factory_Release, any_GetIids, view_GetRuntimeClassName,
                                any_GetTrustLevel, factory_ActivateInstance };
static void *factory4_vtbl[] = { factory_QueryInterface, factory_AddRef, factory_Release, any_GetIids, view_GetRuntimeClassName,
                                 any_GetTrustLevel, factory4_CreateInstanceWithExecutionMode };

HRESULT WINAPI DllGetActivationFactory( HSTRING name, IActivationFactory **out )
{
    const WCHAR *str = WindowsGetStringRawBuffer( name, NULL );
    WCHAR path[MAX_PATH];

    TRACE( "%s\n", debugstr_w( str ) );
    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (wcscmp( str, class_name )) return CLASS_E_CLASSNOTAVAILABLE;
    if (!find_runtime( path, ARRAY_SIZE(path) ))
    {
        HRESULT (WINAPI *get)( HSTRING, IActivationFactory ** );
        HMODULE xaml = LoadLibraryW( L"windows.ui.xaml.dll" );

        WARN( "no WebView2 runtime: Windows' own WebView, which has no EdgeHTML to show pages with\n" );
        if (!xaml || !(get = (void *)GetProcAddress( xaml, "DllGetActivationFactory" ))) return CLASS_E_CLASSNOTAVAILABLE;
        return get( name, out );
    }
    *out = (IActivationFactory *)&factory.vtbl;
    return S_OK;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;
}

BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        instance = inst;
        DisableThreadLibraryCalls( inst );
    }
    return TRUE;
}
