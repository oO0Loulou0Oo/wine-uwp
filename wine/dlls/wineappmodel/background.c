/* Windows.ApplicationModel.Background.BackgroundTaskRegistration, BackgroundTaskBuilder and TimeTrigger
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
 *
 * Windows' (biwinrt.dll) are clients of the Background Infrastructure service, which Wine doesn't have: listing the
 * tasks throws EPT_S_NOT_REGISTERED, and PACNINJA MAN, which does it at startup, closes. Here an app has no task from an
 * earlier run, and a task it registers is accepted but never started: nothing runs while the app is closed.
 */

#include <stdarg.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "objbase.h"
#include "winstring.h"
#include "eventtoken.h"
#include "activation.h"
#include "initguid.h"   /* last: main.c already defines the GUIDs of the headers above */
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(appmodel);

/* any of the interfaces below; the vtables are written by hand, Wine's IDL has no BackgroundTaskBuilder */
struct object
{
    const void *const *vtbl;
};

DEFINE_GUID( IID_IBackgroundTaskRegistrationStatics_local, 0x4c542f69, 0xb000, 0x42ba, 0xa0, 0x93, 0x6a, 0x56, 0x3c, 0x65, 0xe3, 0xf8 );
DEFINE_GUID( IID_IBackgroundTaskRegistrationStatics2_local, 0x174b671e, 0xb20d, 0x4fa9, 0xad, 0x9a, 0xe9, 0x3a, 0xd6, 0xc7, 0x1e, 0x01 );
DEFINE_GUID( IID_IBackgroundTaskRegistration_local, 0x10654cc2, 0xa26e, 0x43bf, 0x8c, 0x12, 0x1f, 0xb4, 0x0d, 0xbf, 0xbf, 0xa0 );
DEFINE_GUID( IID_IBackgroundTaskBuilder_local, 0x0351550e, 0x3e64, 0x4572, 0xa9, 0x3a, 0x84, 0x07, 0x5a, 0x37, 0xc9, 0x17 );
DEFINE_GUID( IID_IBackgroundTaskBuilder2_local, 0x6ae7cfb1, 0x104f, 0x406d, 0x8d, 0xb6, 0x84, 0x4a, 0x57, 0x0f, 0x42, 0xbb );
DEFINE_GUID( IID_IBackgroundTaskBuilder3_local, 0x28c74f4a, 0x8ba9, 0x4c09, 0xa2, 0x4f, 0x19, 0x68, 0x3e, 0x2c, 0x92, 0x4c );
DEFINE_GUID( IID_ITimeTrigger_local, 0x656e5556, 0x0b2a, 0x4377, 0xba, 0x70, 0x3b, 0x45, 0xa9, 0x35, 0x54, 0x7f );
DEFINE_GUID( IID_ITimeTriggerFactory_local, 0x38c682fe, 0x9b54, 0x45e6, 0xb2, 0xf3, 0x26, 0x9b, 0x87, 0xa6, 0xf7, 0x34 );
DEFINE_GUID( IID_IBackgroundTrigger_local, 0x84b3a058, 0x6027, 0x4b87, 0x97, 0x90, 0xbd, 0xf3, 0xf7, 0x57, 0xdb, 0xd7 );
/* IMapView<Guid, IBackgroundTaskRegistration>, and the IIterable and IIterator of its pairs */
DEFINE_GUID( IID_IMapView_Task, 0x78c880f6, 0xa7dc, 0x5172, 0x89, 0xda, 0x77, 0x49, 0xfc, 0x82, 0xaa, 0x82 );
DEFINE_GUID( IID_IIterable_Task, 0x80fb0327, 0x5a00, 0x55cc, 0x85, 0xdb, 0xa8, 0x52, 0x71, 0x99, 0x81, 0xb9 );
DEFINE_GUID( IID_IIterator_Task, 0x2001aea5, 0x1a86, 0x517e, 0x8b, 0xe5, 0x11, 0xd7, 0xfb, 0x59, 0x35, 0xb2 );
/* the same for IMapView<String, BackgroundTaskRegistrationGroup> */
DEFINE_GUID( IID_IMapView_Group, 0xf6a9dc12, 0x01f7, 0x54f0, 0xa2, 0x57, 0xc4, 0x04, 0x81, 0x5b, 0x9c, 0x1c );
DEFINE_GUID( IID_IIterable_Group, 0x04428524, 0x7d54, 0x59b4, 0xbf, 0x17, 0xac, 0x57, 0xc4, 0xce, 0x6b, 0x40 );
DEFINE_GUID( IID_IIterator_Group, 0x4c21744b, 0xb583, 0x559d, 0x89, 0xf7, 0xd4, 0x13, 0x8c, 0xff, 0xff, 0xbc );

static BOOL is_base_iid( REFIID iid )
{
    return IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject );
}

static HRESULT no_interface( REFIID iid, void **out )
{
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

/* what the static objects share */
static ULONG WINAPI static_AddRef( struct object *iface ) { return 2; }
static ULONG WINAPI static_Release( struct object *iface ) { return 1; }
static HRESULT WINAPI object_GetIids( struct object *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}
static HRESULT WINAPI object_GetRuntimeClassName( struct object *iface, HSTRING *name )
{
    *name = NULL;
    return S_OK;
}
static HRESULT WINAPI object_GetTrustLevel( struct object *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

#define STATIC_METHODS( query_interface ) \
    query_interface, static_AddRef, static_Release, object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel

/* ---- an empty map, with its iterable and iterator ---- */

struct empty_map
{
    struct object map, iterable, iterator;
    const GUID *map_iid, *iterable_iid, *iterator_iid;
};

static HRESULT empty_map_query( struct empty_map *impl, REFIID iid, void **out )
{
    if (is_base_iid( iid ) || IsEqualGUID( iid, impl->map_iid )) *out = &impl->map;
    else if (IsEqualGUID( iid, impl->iterable_iid )) *out = &impl->iterable;
    else return no_interface( iid, out );
    return S_OK;
}
static HRESULT WINAPI map_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    return empty_map_query( CONTAINING_RECORD( iface, struct empty_map, map ), iid, out );
}
static HRESULT WINAPI iterable_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    return empty_map_query( CONTAINING_RECORD( iface, struct empty_map, iterable ), iid, out );
}
static HRESULT WINAPI iterator_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    struct empty_map *impl = CONTAINING_RECORD( iface, struct empty_map, iterator );

    if (!is_base_iid( iid ) && !IsEqualGUID( iid, impl->iterator_iid )) return no_interface( iid, out );
    *out = iface;
    return S_OK;
}

/* the keys are passed in a register whatever their type: a Guid by reference, a String as a handle */
static HRESULT WINAPI map_Lookup( struct object *iface, void *key, void **value )
{
    *value = NULL;
    return E_BOUNDS;
}
static HRESULT WINAPI map_get_Size( struct object *iface, UINT32 *value )
{
    *value = 0;
    return S_OK;
}
static HRESULT WINAPI map_HasKey( struct object *iface, void *key, boolean *found )
{
    *found = FALSE;
    return S_OK;
}
static HRESULT WINAPI map_Split( struct object *iface, void **first, void **second )
{
    *first = *second = NULL;
    return S_OK;
}
static HRESULT WINAPI iterable_First( struct object *iface, struct object **value )
{
    *value = &CONTAINING_RECORD( iface, struct empty_map, iterable )->iterator;
    return S_OK;
}
static HRESULT WINAPI iterator_get_Current( struct object *iface, void **value )
{
    *value = NULL;
    return E_BOUNDS;
}
/* HasCurrent and MoveNext */
static HRESULT WINAPI iterator_no_more( struct object *iface, boolean *value )
{
    *value = FALSE;
    return S_OK;
}
static HRESULT WINAPI iterator_GetMany( struct object *iface, UINT32 size, void **items, UINT32 *count )
{
    *count = 0;
    return S_OK;
}

static const void *const map_vtbl[] =
{
    STATIC_METHODS( map_QueryInterface ), map_Lookup, map_get_Size, map_HasKey, map_Split
};
static const void *const iterable_vtbl[] = { STATIC_METHODS( iterable_QueryInterface ), iterable_First };
static const void *const iterator_vtbl[] =
{
    STATIC_METHODS( iterator_QueryInterface ), iterator_get_Current, iterator_no_more, iterator_no_more, iterator_GetMany
};

static struct empty_map no_tasks =
{
    { map_vtbl }, { iterable_vtbl }, { iterator_vtbl }, &IID_IMapView_Task, &IID_IIterable_Task, &IID_IIterator_Task
};
static struct empty_map no_groups =
{
    { map_vtbl }, { iterable_vtbl }, { iterator_vtbl }, &IID_IMapView_Group, &IID_IIterable_Group, &IID_IIterator_Group
};

/* ---- IBackgroundTaskRegistration: what Register returns ---- */

struct registration
{
    struct object iface;
    LONG ref;
    GUID id;
    HSTRING name;
};

static HRESULT WINAPI registration_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    if (!is_base_iid( iid ) && !IsEqualGUID( iid, &IID_IBackgroundTaskRegistration_local )) return no_interface( iid, out );
    InterlockedIncrement( &CONTAINING_RECORD( iface, struct registration, iface )->ref );
    *out = iface;
    return S_OK;
}
static ULONG WINAPI registration_AddRef( struct object *iface )
{
    return InterlockedIncrement( &CONTAINING_RECORD( iface, struct registration, iface )->ref );
}
static ULONG WINAPI registration_Release( struct object *iface )
{
    struct registration *impl = CONTAINING_RECORD( iface, struct registration, iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        WindowsDeleteString( impl->name );
        free( impl );
    }
    return ref;
}
static HRESULT WINAPI registration_get_TaskId( struct object *iface, GUID *value )
{
    *value = CONTAINING_RECORD( iface, struct registration, iface )->id;
    return S_OK;
}
static HRESULT WINAPI registration_get_Name( struct object *iface, HSTRING *value )
{
    return WindowsDuplicateString( CONTAINING_RECORD( iface, struct registration, iface )->name, value );
}
/* Progress and Completed: the task never runs, so they are never raised */
static HRESULT WINAPI registration_add_event( struct object *iface, void *handler, EventRegistrationToken *token )
{
    token->value = 1;
    return S_OK;
}
static HRESULT WINAPI registration_remove_event( struct object *iface, EventRegistrationToken token ) { return S_OK; }
static HRESULT WINAPI registration_Unregister( struct object *iface, boolean cancel ) { return S_OK; }

static const void *const registration_vtbl[] =
{
    registration_QueryInterface, registration_AddRef, registration_Release,
    object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel,
    registration_get_TaskId, registration_get_Name, registration_add_event, registration_remove_event,
    registration_add_event, registration_remove_event, registration_Unregister
};

/* ---- BackgroundTaskBuilder ---- */

struct builder
{
    struct object iface, iface2, iface3;
    LONG ref;
    HSTRING entry_point, name;
    boolean cancel_on_loss, network;
};

static HRESULT builder_query( struct builder *impl, REFIID iid, void **out )
{
    if (is_base_iid( iid ) || IsEqualGUID( iid, &IID_IBackgroundTaskBuilder_local )) *out = &impl->iface;
    else if (IsEqualGUID( iid, &IID_IBackgroundTaskBuilder2_local )) *out = &impl->iface2;
    else if (IsEqualGUID( iid, &IID_IBackgroundTaskBuilder3_local )) *out = &impl->iface3;
    else return no_interface( iid, out );
    InterlockedIncrement( &impl->ref );
    return S_OK;
}
static ULONG builder_release( struct builder *impl )
{
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        WindowsDeleteString( impl->entry_point );
        WindowsDeleteString( impl->name );
        free( impl );
    }
    return ref;
}

#define BUILDER_IUNKNOWN( member ) \
static HRESULT WINAPI member##_QueryInterface( struct object *iface, REFIID iid, void **out ) \
{ \
    return builder_query( CONTAINING_RECORD( iface, struct builder, member ), iid, out ); \
} \
static ULONG WINAPI member##_AddRef( struct object *iface ) \
{ \
    return InterlockedIncrement( &CONTAINING_RECORD( iface, struct builder, member )->ref ); \
} \
static ULONG WINAPI member##_Release( struct object *iface ) \
{ \
    return builder_release( CONTAINING_RECORD( iface, struct builder, member ) ); \
}
BUILDER_IUNKNOWN( iface )
BUILDER_IUNKNOWN( iface2 )
BUILDER_IUNKNOWN( iface3 )

static HRESULT replace_string( HSTRING *field, HSTRING value )
{
    HSTRING copy;
    HRESULT hr = WindowsDuplicateString( value, &copy );

    if (FAILED( hr )) return hr;
    WindowsDeleteString( *field );
    *field = copy;
    return S_OK;
}

static HRESULT WINAPI builder_put_TaskEntryPoint( struct object *iface, HSTRING value )
{
    return replace_string( &CONTAINING_RECORD( iface, struct builder, iface )->entry_point, value );
}
static HRESULT WINAPI builder_get_TaskEntryPoint( struct object *iface, HSTRING *value )
{
    return WindowsDuplicateString( CONTAINING_RECORD( iface, struct builder, iface )->entry_point, value );
}
/* SetTrigger and AddCondition */
static HRESULT WINAPI builder_ignore( struct object *iface, void *value ) { return S_OK; }
static HRESULT WINAPI builder_put_Name( struct object *iface, HSTRING value )
{
    return replace_string( &CONTAINING_RECORD( iface, struct builder, iface )->name, value );
}
static HRESULT WINAPI builder_get_Name( struct object *iface, HSTRING *value )
{
    return WindowsDuplicateString( CONTAINING_RECORD( iface, struct builder, iface )->name, value );
}
static HRESULT WINAPI builder_Register( struct object *iface, struct object **value )
{
    struct builder *impl = CONTAINING_RECORD( iface, struct builder, iface );
    struct registration *task;
    HRESULT hr;

    FIXME( "task %s, entry point %s: it will never run.\n", debugstr_hstring( impl->name ), debugstr_hstring( impl->entry_point ) );

    *value = NULL;
    if (!(task = calloc( 1, sizeof(*task) ))) return E_OUTOFMEMORY;
    task->iface.vtbl = registration_vtbl;
    task->ref = 1;
    if (FAILED( hr = CoCreateGuid( &task->id ) ) || FAILED( hr = WindowsDuplicateString( impl->name, &task->name ) ))
    {
        free( task );
        return hr;
    }
    *value = &task->iface;
    return S_OK;
}

#define BUILDER_BOOL( member, name, field ) \
static HRESULT WINAPI builder_put_##name( struct object *iface, boolean value ) \
{ \
    CONTAINING_RECORD( iface, struct builder, member )->field = value; \
    return S_OK; \
} \
static HRESULT WINAPI builder_get_##name( struct object *iface, boolean *value ) \
{ \
    *value = CONTAINING_RECORD( iface, struct builder, member )->field; \
    return S_OK; \
}
BUILDER_BOOL( iface2, CancelOnConditionLoss, cancel_on_loss )
BUILDER_BOOL( iface3, IsNetworkRequested, network )

static const void *const builder_vtbl[] =
{
    iface_QueryInterface, iface_AddRef, iface_Release, object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel,
    builder_put_TaskEntryPoint, builder_get_TaskEntryPoint, builder_ignore, builder_ignore,
    builder_put_Name, builder_get_Name, builder_Register
};
static const void *const builder2_vtbl[] =
{
    iface2_QueryInterface, iface2_AddRef, iface2_Release, object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel,
    builder_put_CancelOnConditionLoss, builder_get_CancelOnConditionLoss
};
static const void *const builder3_vtbl[] =
{
    iface3_QueryInterface, iface3_AddRef, iface3_Release, object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel,
    builder_put_IsNetworkRequested, builder_get_IsNetworkRequested
};

/* ---- TimeTrigger ---- */

struct time_trigger
{
    struct object iface;   /* ITimeTrigger; IBackgroundTrigger has no method of its own, so this serves for both */
    LONG ref;
    UINT32 minutes;
    boolean one_shot;
};

static HRESULT WINAPI trigger_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    if (!is_base_iid( iid ) && !IsEqualGUID( iid, &IID_ITimeTrigger_local ) &&
        !IsEqualGUID( iid, &IID_IBackgroundTrigger_local )) return no_interface( iid, out );
    InterlockedIncrement( &CONTAINING_RECORD( iface, struct time_trigger, iface )->ref );
    *out = iface;
    return S_OK;
}
static ULONG WINAPI trigger_AddRef( struct object *iface )
{
    return InterlockedIncrement( &CONTAINING_RECORD( iface, struct time_trigger, iface )->ref );
}
static ULONG WINAPI trigger_Release( struct object *iface )
{
    struct time_trigger *impl = CONTAINING_RECORD( iface, struct time_trigger, iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref) free( impl );
    return ref;
}
static HRESULT WINAPI trigger_get_FreshnessTime( struct object *iface, UINT32 *value )
{
    *value = CONTAINING_RECORD( iface, struct time_trigger, iface )->minutes;
    return S_OK;
}
static HRESULT WINAPI trigger_get_OneShot( struct object *iface, boolean *value )
{
    *value = CONTAINING_RECORD( iface, struct time_trigger, iface )->one_shot;
    return S_OK;
}
static const void *const trigger_vtbl[] =
{
    trigger_QueryInterface, trigger_AddRef, trigger_Release, object_GetIids, object_GetRuntimeClassName, object_GetTrustLevel,
    trigger_get_FreshnessTime, trigger_get_OneShot
};

/* ---- the factories ---- */

static struct object registration_factory, registration_statics, registration_statics2;
static struct object trigger_factory, trigger_create;

static HRESULT WINAPI registration_factory_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    if (is_base_iid( iid ) || IsEqualGUID( iid, &IID_IActivationFactory )) *out = &registration_factory;
    else if (IsEqualGUID( iid, &IID_IBackgroundTaskRegistrationStatics_local )) *out = &registration_statics;
    else if (IsEqualGUID( iid, &IID_IBackgroundTaskRegistrationStatics2_local )) *out = &registration_statics2;
    else return no_interface( iid, out );
    return S_OK;
}
static HRESULT WINAPI builder_factory_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    if (!is_base_iid( iid ) && !IsEqualGUID( iid, &IID_IActivationFactory )) return no_interface( iid, out );
    *out = iface;
    return S_OK;
}
static HRESULT WINAPI trigger_factory_QueryInterface( struct object *iface, REFIID iid, void **out )
{
    if (is_base_iid( iid ) || IsEqualGUID( iid, &IID_IActivationFactory )) *out = &trigger_factory;
    else if (IsEqualGUID( iid, &IID_ITimeTriggerFactory_local )) *out = &trigger_create;
    else return no_interface( iid, out );
    return S_OK;
}
static HRESULT WINAPI trigger_Create( struct object *iface, UINT32 minutes, boolean one_shot, struct object **value )
{
    struct time_trigger *impl;

    *value = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->iface.vtbl = trigger_vtbl;
    impl->ref = 1;
    impl->minutes = minutes;
    impl->one_shot = one_shot;
    *value = &impl->iface;
    return S_OK;
}
static HRESULT WINAPI no_ActivateInstance( struct object *iface, void **instance )
{
    *instance = NULL;
    return E_NOTIMPL;
}
static HRESULT WINAPI builder_ActivateInstance( struct object *iface, void **instance )
{
    struct builder *impl;

    *instance = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->iface.vtbl = builder_vtbl;
    impl->iface2.vtbl = builder2_vtbl;
    impl->iface3.vtbl = builder3_vtbl;
    impl->ref = 1;
    *instance = &impl->iface;
    return S_OK;
}
static HRESULT WINAPI statics_get_AllTasks( struct object *iface, struct object **value )
{
    *value = &no_tasks.map;
    return S_OK;
}
static HRESULT WINAPI statics2_get_AllTaskGroups( struct object *iface, struct object **value )
{
    *value = &no_groups.map;
    return S_OK;
}
static HRESULT WINAPI statics2_GetTaskGroup( struct object *iface, HSTRING id, void **value )
{
    *value = NULL;
    return S_OK;
}

static const void *const registration_factory_vtbl[] =
{
    STATIC_METHODS( registration_factory_QueryInterface ), no_ActivateInstance
};
static const void *const registration_statics_vtbl[] =
{
    STATIC_METHODS( registration_factory_QueryInterface ), statics_get_AllTasks
};
static const void *const registration_statics2_vtbl[] =
{
    STATIC_METHODS( registration_factory_QueryInterface ), statics2_get_AllTaskGroups, statics2_GetTaskGroup
};
static const void *const builder_factory_vtbl[] =
{
    STATIC_METHODS( builder_factory_QueryInterface ), builder_ActivateInstance
};

static const void *const trigger_factory_vtbl[] =
{
    STATIC_METHODS( trigger_factory_QueryInterface ), no_ActivateInstance
};
static const void *const trigger_create_vtbl[] = { STATIC_METHODS( trigger_factory_QueryInterface ), trigger_Create };

static struct object trigger_factory = { trigger_factory_vtbl };
static struct object trigger_create = { trigger_create_vtbl };
static struct object registration_factory = { registration_factory_vtbl };
static struct object registration_statics = { registration_statics_vtbl };
static struct object registration_statics2 = { registration_statics2_vtbl };
static struct object builder_factory = { builder_factory_vtbl };

IActivationFactory *background_task_registration_factory = (IActivationFactory *)&registration_factory;
IActivationFactory *time_trigger_factory = (IActivationFactory *)&trigger_factory;
IActivationFactory *background_task_builder_factory = (IActivationFactory *)&builder_factory;
