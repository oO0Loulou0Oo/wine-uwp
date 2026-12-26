/* ApplicationData.Version and SetVersionAsync
 *
 * Copyright (C) 2023 Mohamad Al-Jaf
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

#include "private.h"

WINE_DEFAULT_DEBUG_CHANNEL(data);

/* The version is a number the app gives to the layout of its own data, 0 until it sets one. SetVersionAsync hands the app's
 * handler a request in which to convert the data; the new version is only written once the handler, and every deferral it
 * took, is done. */

static BOOL version_file( WCHAR *path, SIZE_T size )
{
    WCHAR family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1];
    UINT32 family_len = ARRAY_SIZE(family);
    const WCHAR *parts[] = { L"\\Packages\\", family, L"\\Settings", L"\\wine-version.dat" };
    SIZE_T len, i;

    if (GetCurrentPackageFamilyName( &family_len, family )) return FALSE;
    if (!(len = GetEnvironmentVariableW( L"LOCALAPPDATA", path, size )) || len >= size) return FALSE;
    for (i = 0; i < ARRAY_SIZE(parts); i++)
    {
        if (len + wcslen( parts[i] ) >= size) return FALSE;
        wcscpy( path + len, parts[i] );
        len += wcslen( parts[i] );
        if (i == 1 || i == 2) CreateDirectoryW( path, NULL );
    }
    return TRUE;
}

UINT32 application_data_version(void)
{
    WCHAR path[MAX_PATH];
    UINT32 version = 0;
    HANDLE file;
    DWORD read;

    if (!version_file( path, ARRAY_SIZE(path) )) return 0;
    file = CreateFileW( path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile( file, &version, sizeof(version), &read, NULL ) || read != sizeof(version)) version = 0;
    CloseHandle( file );
    return version;
}

static HRESULT write_version( UINT32 version )
{
    WCHAR path[MAX_PATH];
    HRESULT hr = S_OK;
    DWORD written;
    HANDLE file;

    if (!version_file( path, ARRAY_SIZE(path) )) return E_FAIL;
    file = CreateFileW( path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
    if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32( GetLastError() );
    if (!WriteFile( file, &version, sizeof(version), &written, NULL )) hr = HRESULT_FROM_WIN32( GetLastError() );
    CloseHandle( file );
    return hr;
}

/* the IAsyncAction, which also holds what its worker needs */
struct set_version
{
    IAsyncAction IAsyncAction_iface;
    IAsyncInfo IAsyncInfo_iface;
    LONG ref;
    LONG pending;   /* the handler's call and its deferrals */
    UINT32 current, desired;
    IApplicationDataSetVersionHandler *handler;

    CRITICAL_SECTION cs;
    IAsyncActionCompletedHandler *completed;
    BOOL completed_set;
    AsyncStatus status;
    HRESULT hr;
};

static void set_version_done( struct set_version *impl, HRESULT hr )
{
    IAsyncActionCompletedHandler *completed;

    if (SUCCEEDED(hr)) hr = write_version( impl->desired );
    TRACE( "version %u -> %u, hr %#lx\n", impl->current, impl->desired, hr );

    EnterCriticalSection( &impl->cs );
    if (impl->status != Started)
    {
        LeaveCriticalSection( &impl->cs );
        return;
    }
    impl->hr = hr;
    impl->status = SUCCEEDED(hr) ? Completed : Error;
    completed = impl->completed;
    impl->completed = NULL;
    LeaveCriticalSection( &impl->cs );

    if (completed)
    {
        IAsyncActionCompletedHandler_Invoke( completed, &impl->IAsyncAction_iface, impl->status );
        IAsyncActionCompletedHandler_Release( completed );
    }
}

static void set_version_unhold( struct set_version *impl )
{
    if (!InterlockedDecrement( &impl->pending )) set_version_done( impl, S_OK );
}

static inline struct set_version *impl_from_IAsyncAction( IAsyncAction *iface )
{
    return CONTAINING_RECORD( iface, struct set_version, IAsyncAction_iface );
}

static HRESULT WINAPI action_QueryInterface( IAsyncAction *iface, REFIID iid, void **out )
{
    struct set_version *impl = impl_from_IAsyncAction( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IAsyncAction ))
        *out = &impl->IAsyncAction_iface;
    else if (IsEqualGUID( iid, &IID_IAsyncInfo ))
        *out = &impl->IAsyncInfo_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI action_AddRef( IAsyncAction *iface )
{
    return InterlockedIncrement( &impl_from_IAsyncAction( iface )->ref );
}

static ULONG WINAPI action_Release( IAsyncAction *iface )
{
    struct set_version *impl = impl_from_IAsyncAction( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        if (impl->handler) IApplicationDataSetVersionHandler_Release( impl->handler );
        if (impl->completed) IAsyncActionCompletedHandler_Release( impl->completed );
        DeleteCriticalSection( &impl->cs );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI action_GetIids( IAsyncAction *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI action_GetRuntimeClassName( IAsyncAction *iface, HSTRING *name )
{
    return WindowsCreateString( L"Windows.Foundation.IAsyncAction", 31, name );
}

static HRESULT WINAPI action_GetTrustLevel( IAsyncAction *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI action_put_Completed( IAsyncAction *iface, IAsyncActionCompletedHandler *handler )
{
    struct set_version *impl = impl_from_IAsyncAction( iface );
    AsyncStatus status;

    TRACE( "iface %p, handler %p.\n", iface, handler );

    EnterCriticalSection( &impl->cs );
    if (impl->completed_set)
    {
        LeaveCriticalSection( &impl->cs );
        return E_ILLEGAL_DELEGATE_ASSIGNMENT;
    }
    impl->completed_set = TRUE;
    if ((status = impl->status) == Started && handler)
        IAsyncActionCompletedHandler_AddRef( (impl->completed = handler) );
    LeaveCriticalSection( &impl->cs );

    if (status != Started && handler) IAsyncActionCompletedHandler_Invoke( handler, iface, status );
    return S_OK;
}

static HRESULT WINAPI action_get_Completed( IAsyncAction *iface, IAsyncActionCompletedHandler **handler )
{
    struct set_version *impl = impl_from_IAsyncAction( iface );

    EnterCriticalSection( &impl->cs );
    if ((*handler = impl->completed)) IAsyncActionCompletedHandler_AddRef( *handler );
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

static HRESULT WINAPI action_GetResults( IAsyncAction *iface )
{
    struct set_version *impl = impl_from_IAsyncAction( iface );
    HRESULT hr;

    EnterCriticalSection( &impl->cs );
    hr = impl->status == Started ? E_ILLEGAL_METHOD_CALL : impl->hr;
    LeaveCriticalSection( &impl->cs );
    return hr;
}

static const struct IAsyncActionVtbl action_vtbl =
{
    action_QueryInterface,
    action_AddRef,
    action_Release,
    /* IInspectable methods */
    action_GetIids,
    action_GetRuntimeClassName,
    action_GetTrustLevel,
    /* IAsyncAction methods */
    action_put_Completed,
    action_get_Completed,
    action_GetResults,
};

DEFINE_IINSPECTABLE_( info, IAsyncInfo, struct set_version, info_impl_from_IAsyncInfo, IAsyncInfo_iface, &impl->IAsyncAction_iface )

static HRESULT WINAPI info_get_Id( IAsyncInfo *iface, UINT32 *id )
{
    *id = 1;
    return S_OK;
}

static HRESULT WINAPI info_get_Status( IAsyncInfo *iface, AsyncStatus *status )
{
    struct set_version *impl = info_impl_from_IAsyncInfo( iface );

    EnterCriticalSection( &impl->cs );
    *status = impl->status;
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

static HRESULT WINAPI info_get_ErrorCode( IAsyncInfo *iface, HRESULT *code )
{
    struct set_version *impl = info_impl_from_IAsyncInfo( iface );

    EnterCriticalSection( &impl->cs );
    *code = impl->hr;
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

/* a conversion under way isn't interrupted */
static HRESULT WINAPI info_Cancel( IAsyncInfo *iface ) { return S_OK; }
static HRESULT WINAPI info_Close( IAsyncInfo *iface ) { return S_OK; }

static const struct IAsyncInfoVtbl info_vtbl =
{
    info_QueryInterface,
    info_AddRef,
    info_Release,
    /* IInspectable methods */
    info_GetIids,
    info_GetRuntimeClassName,
    info_GetTrustLevel,
    /* IAsyncInfo methods */
    info_get_Id,
    info_get_Status,
    info_get_ErrorCode,
    info_Cancel,
    info_Close,
};

/* SetVersionRequest, and the SetVersionDeferral it gives */
struct request
{
    ISetVersionRequest ISetVersionRequest_iface;
    ISetVersionDeferral ISetVersionDeferral_iface;
    LONG ref;
    LONG completed;
    struct set_version *op;
    BOOL deferral;
};

static HRESULT request_create( struct set_version *op, BOOL deferral, struct request **out );

static inline struct request *impl_from_ISetVersionRequest( ISetVersionRequest *iface )
{
    return CONTAINING_RECORD( iface, struct request, ISetVersionRequest_iface );
}

static HRESULT WINAPI request_QueryInterface( ISetVersionRequest *iface, REFIID iid, void **out )
{
    struct request *impl = impl_from_ISetVersionRequest( iface );
    IInspectable *object = impl->deferral ? (IInspectable *)&impl->ISetVersionDeferral_iface
                                          : (IInspectable *)&impl->ISetVersionRequest_iface;

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) ||
        IsEqualGUID( iid, impl->deferral ? &IID_ISetVersionDeferral : &IID_ISetVersionRequest ))
    {
        IInspectable_AddRef( (*out = object) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI request_AddRef( ISetVersionRequest *iface )
{
    return InterlockedIncrement( &impl_from_ISetVersionRequest( iface )->ref );
}

static ULONG WINAPI request_Release( ISetVersionRequest *iface )
{
    struct request *impl = impl_from_ISetVersionRequest( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        /* an app that drops its deferral would otherwise wait for ever */
        if (impl->deferral && !InterlockedExchange( &impl->completed, 1 )) set_version_unhold( impl->op );
        IAsyncAction_Release( &impl->op->IAsyncAction_iface );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI request_GetIids( ISetVersionRequest *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI request_GetRuntimeClassName( ISetVersionRequest *iface, HSTRING *name )
{
    const WCHAR *class_name = impl_from_ISetVersionRequest( iface )->deferral ? L"Windows.Storage.SetVersionDeferral"
                                                                              : L"Windows.Storage.SetVersionRequest";
    return WindowsCreateString( class_name, wcslen( class_name ), name );
}

static HRESULT WINAPI request_GetTrustLevel( ISetVersionRequest *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI request_get_CurrentVersion( ISetVersionRequest *iface, UINT32 *value )
{
    *value = impl_from_ISetVersionRequest( iface )->op->current;
    return S_OK;
}

static HRESULT WINAPI request_get_DesiredVersion( ISetVersionRequest *iface, UINT32 *value )
{
    *value = impl_from_ISetVersionRequest( iface )->op->desired;
    return S_OK;
}

static HRESULT WINAPI request_GetDeferral( ISetVersionRequest *iface, ISetVersionDeferral **value )
{
    struct request *deferral;
    HRESULT hr;

    TRACE( "iface %p, value %p.\n", iface, value );

    *value = NULL;
    if (FAILED(hr = request_create( impl_from_ISetVersionRequest( iface )->op, TRUE, &deferral ))) return hr;
    *value = &deferral->ISetVersionDeferral_iface;
    return S_OK;
}

static const struct ISetVersionRequestVtbl request_vtbl =
{
    request_QueryInterface,
    request_AddRef,
    request_Release,
    /* IInspectable methods */
    request_GetIids,
    request_GetRuntimeClassName,
    request_GetTrustLevel,
    /* ISetVersionRequest methods */
    request_get_CurrentVersion,
    request_get_DesiredVersion,
    request_GetDeferral,
};

DEFINE_IINSPECTABLE( deferral, ISetVersionDeferral, struct request, ISetVersionRequest_iface )

static HRESULT WINAPI deferral_Complete( ISetVersionDeferral *iface )
{
    struct request *impl = impl_from_ISetVersionDeferral( iface );

    TRACE( "iface %p.\n", iface );
    if (!InterlockedExchange( &impl->completed, 1 )) set_version_unhold( impl->op );
    return S_OK;
}

static const struct ISetVersionDeferralVtbl deferral_vtbl =
{
    deferral_QueryInterface,
    deferral_AddRef,
    deferral_Release,
    /* IInspectable methods */
    deferral_GetIids,
    deferral_GetRuntimeClassName,
    deferral_GetTrustLevel,
    /* ISetVersionDeferral methods */
    deferral_Complete,
};

static HRESULT request_create( struct set_version *op, BOOL deferral, struct request **out )
{
    struct request *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->ISetVersionRequest_iface.lpVtbl = &request_vtbl;
    impl->ISetVersionDeferral_iface.lpVtbl = &deferral_vtbl;
    impl->ref = 1;
    impl->deferral = deferral;
    impl->op = op;
    IAsyncAction_AddRef( &op->IAsyncAction_iface );
    if (deferral) InterlockedIncrement( &op->pending );
    *out = impl;
    return S_OK;
}

static DWORD WINAPI set_version_thread( void *arg )
{
    struct set_version *impl = arg;
    struct request *request;
    HRESULT hr = S_OK, init;

    init = RoInitialize( RO_INIT_MULTITHREADED );
    if (impl->handler && impl->current != impl->desired && SUCCEEDED(hr = request_create( impl, FALSE, &request )))
    {
        hr = IApplicationDataSetVersionHandler_Invoke( impl->handler, &request->ISetVersionRequest_iface );
        ISetVersionRequest_Release( &request->ISetVersionRequest_iface );
    }
    if (FAILED(hr)) set_version_done( impl, hr );
    else set_version_unhold( impl );

    IAsyncAction_Release( &impl->IAsyncAction_iface );
    if (SUCCEEDED(init)) RoUninitialize();
    return 0;
}

HRESULT application_data_set_version( UINT32 version, IApplicationDataSetVersionHandler *handler, IAsyncAction **out )
{
    struct set_version *impl;
    HANDLE thread;

    if (!out) return E_POINTER;
    *out = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IAsyncAction_iface.lpVtbl = &action_vtbl;
    impl->IAsyncInfo_iface.lpVtbl = &info_vtbl;
    impl->ref = 2;   /* the caller's and the thread's */
    impl->pending = 1;
    impl->status = Started;
    impl->current = application_data_version();
    impl->desired = version;
    if ((impl->handler = handler)) IApplicationDataSetVersionHandler_AddRef( handler );
    InitializeCriticalSection( &impl->cs );

    if (!(thread = CreateThread( NULL, 0, set_version_thread, impl, 0, NULL )))
    {
        HRESULT hr = HRESULT_FROM_WIN32( GetLastError() );
        impl->ref = 1;
        IAsyncAction_Release( &impl->IAsyncAction_iface );
        return hr;
    }
    CloseHandle( thread );
    *out = &impl->IAsyncAction_iface;
    return S_OK;
}
