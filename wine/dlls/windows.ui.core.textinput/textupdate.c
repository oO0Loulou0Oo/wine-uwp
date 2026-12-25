/* Typed characters for a CoreTextEditContext: the TextUpdating event and its SelectionRequested question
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

#include "private.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(textinput);

extern HRESULT get_input_language( ILanguage **value );                                      /* services.c */
extern void edit_context_set_selection( ICoreTextEditContext *iface, CoreTextRange selection );   /* editcontext.c */

/* ---- the deferral of TextUpdating: nothing waits for the app, so completing one changes nothing ---- */

static HRESULT WINAPI deferral_QueryInterface( IDeferral *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IDeferral ))
    {
        *out = iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI deferral_AddRef( IDeferral *iface ) { return 2; }
static ULONG WINAPI deferral_Release( IDeferral *iface ) { return 1; }
static HRESULT WINAPI deferral_GetIids( IDeferral *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}
static HRESULT WINAPI deferral_GetRuntimeClassName( IDeferral *iface, HSTRING *name )
{
    return WindowsCreateString( L"Windows.Foundation.Deferral", 27, name );
}
static HRESULT WINAPI deferral_GetTrustLevel( IDeferral *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}
static HRESULT WINAPI deferral_Complete( IDeferral *iface ) { return S_OK; }

static const IDeferralVtbl deferral_vtbl =
{
    deferral_QueryInterface, deferral_AddRef, deferral_Release,
    deferral_GetIids, deferral_GetRuntimeClassName, deferral_GetTrustLevel, deferral_Complete
};
static IDeferral deferral = { &deferral_vtbl };

/* IUnknown and IInspectable of a class with one interface, a ref count and a cleanup of its own */
#define DEFINE_OBJECT( pfx, type, impl_type, class_name, cleanup ) \
static inline struct impl_type *pfx##_impl( type *iface ) { return CONTAINING_RECORD( iface, struct impl_type, type##_iface ); } \
static HRESULT WINAPI pfx##_QueryInterface( type *iface, REFIID iid, void **out ) \
{ \
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || \
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_##type )) \
    { \
        *out = iface; \
        InterlockedIncrement( &pfx##_impl( iface )->ref ); \
        return S_OK; \
    } \
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) ); \
    *out = NULL; \
    return E_NOINTERFACE; \
} \
static ULONG WINAPI pfx##_AddRef( type *iface ) { return InterlockedIncrement( &pfx##_impl( iface )->ref ); } \
static ULONG WINAPI pfx##_Release( type *iface ) \
{ \
    struct impl_type *impl = pfx##_impl( iface ); \
    ULONG ref = InterlockedDecrement( &impl->ref ); \
    if (!ref) { cleanup; free( impl ); } \
    return ref; \
} \
static HRESULT WINAPI pfx##_GetIids( type *iface, ULONG *count, IID **iids ) \
{ \
    *count = 0; \
    *iids = NULL; \
    return S_OK; \
} \
static HRESULT WINAPI pfx##_GetRuntimeClassName( type *iface, HSTRING *name ) \
{ \
    return WindowsCreateString( class_name, wcslen( class_name ), name ); \
} \
static HRESULT WINAPI pfx##_GetTrustLevel( type *iface, TrustLevel *level ) \
{ \
    *level = BaseTrust; \
    return S_OK; \
}
#define OBJECT_METHODS( pfx ) \
    pfx##_QueryInterface, pfx##_AddRef, pfx##_Release, pfx##_GetIids, pfx##_GetRuntimeClassName, pfx##_GetTrustLevel

/* ---- CoreTextSelectionRequest and the arguments that carry it ---- */

struct selection_request
{
    ICoreTextSelectionRequest ICoreTextSelectionRequest_iface;
    LONG ref;
    ICoreTextEditContext *context;
    CoreTextRange selection;
    BOOL answered, deferred;
};
DEFINE_OBJECT( request, ICoreTextSelectionRequest, selection_request, L"Windows.UI.Text.Core.CoreTextSelectionRequest",
               ICoreTextEditContext_Release( impl->context ) )

/* Unity answers from another thread, once the event has returned */
struct request_deferral
{
    IDeferral IDeferral_iface;
    LONG ref;
    struct selection_request *request;
};
DEFINE_OBJECT( request_deferral, IDeferral, request_deferral, L"Windows.Foundation.Deferral",
               request_Release( &impl->request->ICoreTextSelectionRequest_iface ) )

static HRESULT WINAPI request_deferral_Complete( IDeferral *iface )
{
    struct selection_request *request = request_deferral_impl( iface )->request;

    TRACE( "answered %d, selection %d-%d\n", request->answered, request->selection.StartCaretPosition,
           request->selection.EndCaretPosition );
    if (request->answered) edit_context_set_selection( request->context, request->selection );
    return S_OK;
}
static const IDeferralVtbl request_deferral_vtbl = { OBJECT_METHODS( request_deferral ), request_deferral_Complete };

static HRESULT WINAPI request_get_Selection( ICoreTextSelectionRequest *iface, CoreTextRange *value )
{
    *value = request_impl( iface )->selection;
    return S_OK;
}
static HRESULT WINAPI request_put_Selection( ICoreTextSelectionRequest *iface, CoreTextRange value )
{
    request_impl( iface )->selection = value;
    request_impl( iface )->answered = TRUE;
    return S_OK;
}
static HRESULT WINAPI request_get_IsCanceled( ICoreTextSelectionRequest *iface, boolean *value )
{
    *value = FALSE;
    return S_OK;
}
static HRESULT WINAPI request_GetDeferral( ICoreTextSelectionRequest *iface, IDeferral **value )
{
    struct request_deferral *impl;

    *value = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IDeferral_iface.lpVtbl = &request_deferral_vtbl;
    impl->ref = 1;
    impl->request = request_impl( iface );
    request_AddRef( iface );
    impl->request->deferred = TRUE;
    *value = &impl->IDeferral_iface;
    return S_OK;
}
static const ICoreTextSelectionRequestVtbl request_vtbl =
{
    OBJECT_METHODS( request ), request_get_Selection, request_put_Selection, request_get_IsCanceled, request_GetDeferral
};

struct selection_requested
{
    ICoreTextSelectionRequestedEventArgs ICoreTextSelectionRequestedEventArgs_iface;
    LONG ref;
    struct selection_request *request;
};
DEFINE_OBJECT( requested, ICoreTextSelectionRequestedEventArgs, selection_requested,
               L"Windows.UI.Text.Core.CoreTextSelectionRequestedEventArgs",
               request_Release( &impl->request->ICoreTextSelectionRequest_iface ) )

static HRESULT WINAPI requested_get_Request( ICoreTextSelectionRequestedEventArgs *iface, ICoreTextSelectionRequest **value )
{
    *value = &requested_impl( iface )->request->ICoreTextSelectionRequest_iface;
    request_AddRef( *value );
    return S_OK;
}
static const ICoreTextSelectionRequestedEventArgsVtbl requested_vtbl = { OBJECT_METHODS( requested ), requested_get_Request };

/* ask the app where its selection is; the answer goes to edit_context_set_selection(), now or when the deferral completes */
void raise_selection_requested( ICoreTextEditContext *context,
                                ITypedEventHandler_CoreTextEditContext_CoreTextSelectionRequestedEventArgs *handler )
{
    struct selection_requested *args = calloc( 1, sizeof(*args) );
    struct selection_request *request = calloc( 1, sizeof(*request) );

    if (!args || !request)
    {
        free( args );
        free( request );
        return;
    }
    request->ICoreTextSelectionRequest_iface.lpVtbl = &request_vtbl;
    request->ref = 1;
    request->context = context;
    ICoreTextEditContext_AddRef( context );
    args->ICoreTextSelectionRequestedEventArgs_iface.lpVtbl = &requested_vtbl;
    args->ref = 1;
    args->request = request;
    ITypedEventHandler_CoreTextEditContext_CoreTextSelectionRequestedEventArgs_Invoke( handler, context,
            &args->ICoreTextSelectionRequestedEventArgs_iface );
    if (request->answered && !request->deferred) edit_context_set_selection( context, request->selection );
    requested_Release( &args->ICoreTextSelectionRequestedEventArgs_iface );
}

/* ---- CoreTextTextUpdatingEventArgs ---- */

struct text_updating
{
    ICoreTextTextUpdatingEventArgs ICoreTextTextUpdatingEventArgs_iface;
    LONG ref;
    CoreTextRange range, new_selection;
    HSTRING text;
    CoreTextTextUpdatingResult result;
};
DEFINE_OBJECT( updating, ICoreTextTextUpdatingEventArgs, text_updating,
               L"Windows.UI.Text.Core.CoreTextTextUpdatingEventArgs", WindowsDeleteString( impl->text ) )

static HRESULT WINAPI updating_get_Range( ICoreTextTextUpdatingEventArgs *iface, CoreTextRange *value )
{
    *value = updating_impl( iface )->range;
    return S_OK;
}
static HRESULT WINAPI updating_get_Text( ICoreTextTextUpdatingEventArgs *iface, HSTRING *value )
{
    return WindowsDuplicateString( updating_impl( iface )->text, value );
}
static HRESULT WINAPI updating_get_NewSelection( ICoreTextTextUpdatingEventArgs *iface, CoreTextRange *value )
{
    *value = updating_impl( iface )->new_selection;
    return S_OK;
}
static HRESULT WINAPI updating_get_InputLanguage( ICoreTextTextUpdatingEventArgs *iface, ILanguage **value )
{
    return get_input_language( value );
}
static HRESULT WINAPI updating_get_Result( ICoreTextTextUpdatingEventArgs *iface, CoreTextTextUpdatingResult *value )
{
    *value = updating_impl( iface )->result;
    return S_OK;
}
static HRESULT WINAPI updating_put_Result( ICoreTextTextUpdatingEventArgs *iface, CoreTextTextUpdatingResult value )
{
    updating_impl( iface )->result = value;
    return S_OK;
}
static HRESULT WINAPI updating_get_IsCanceled( ICoreTextTextUpdatingEventArgs *iface, boolean *value )
{
    *value = FALSE;
    return S_OK;
}
static HRESULT WINAPI updating_GetDeferral( ICoreTextTextUpdatingEventArgs *iface, IDeferral **value )
{
    *value = &deferral;
    return S_OK;
}
static const ICoreTextTextUpdatingEventArgsVtbl updating_vtbl =
{
    OBJECT_METHODS( updating ), updating_get_Range, updating_get_Text, updating_get_NewSelection, updating_get_InputLanguage,
    updating_get_Result, updating_put_Result, updating_get_IsCanceled, updating_GetDeferral
};

/* put text in place of the selection, which becomes the caret after it if the app takes the text */
HRESULT raise_text_updating( ICoreTextEditContext *context,
                             ITypedEventHandler_CoreTextEditContext_CoreTextTextUpdatingEventArgs *handler,
                             const WCHAR *text, UINT32 len, CoreTextRange *selection )
{
    struct text_updating *args;
    HRESULT hr;

    if (!(args = calloc( 1, sizeof(*args) ))) return E_OUTOFMEMORY;
    if (FAILED( hr = WindowsCreateString( text, len, &args->text ) ))
    {
        free( args );
        return hr;
    }
    args->ICoreTextTextUpdatingEventArgs_iface.lpVtbl = &updating_vtbl;
    args->ref = 1;
    args->range = *selection;
    args->new_selection.StartCaretPosition = args->new_selection.EndCaretPosition = selection->StartCaretPosition + len;
    args->result = CoreTextTextUpdatingResult_Succeeded;
    hr = ITypedEventHandler_CoreTextEditContext_CoreTextTextUpdatingEventArgs_Invoke( handler, context,
            &args->ICoreTextTextUpdatingEventArgs_iface );
    TRACE( "%s at %d-%d: hr %#lx, result %d\n", debugstr_wn( text, len ), args->range.StartCaretPosition,
           args->range.EndCaretPosition, hr, args->result );
    if (SUCCEEDED( hr ) && args->result == CoreTextTextUpdatingResult_Succeeded) *selection = args->new_selection;
    updating_Release( &args->ICoreTextTextUpdatingEventArgs_iface );
    return hr;
}
