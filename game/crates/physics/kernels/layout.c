/* The kernels' interface structs as this compiler lays them out: what src/ffi.rs's test holds the Rust side to, in
   the order of its rust_layout. */
#include <stddef.h>
#include <stdint.h>
#include "physics_vbox.h"
#include "physics_worldbox.h"
#include "physics_bodybox.h"
#include "physics_contact.h"
#include "physics_epabox.h"
#include "physics_support.h"
#include "physics_relxf.h"
#include "physics_triangle.h"

#define F(t, f) (uint64_t)offsetof(t, f)

const uint64_t physics_layout[] = {
    sizeof(PhysicsVBoxCall), F(PhysicsVBoxCall, initial), F(PhysicsVBoxCall, flush_to_zero), F(PhysicsVBoxCall, range),
    sizeof(PhysicsWorldBoxCall), F(PhysicsWorldBoxCall, stack_top), F(PhysicsWorldBoxCall, flush_to_zero),
    F(PhysicsWorldBoxCall, range), F(PhysicsWorldBoxCall, writable),
    sizeof(PhysicsBodyBoxCall), F(PhysicsBodyBoxCall, constants), F(PhysicsBodyBoxCall, vertex_initial),
    F(PhysicsBodyBoxCall, shape_box), F(PhysicsBodyBoxCall, flush_to_zero), F(PhysicsBodyBoxCall, status_already_set),
    F(PhysicsBodyBoxCall, range), PHYSICS_BODYBOX_QC,
    sizeof(ContactCall), F(ContactCall, stack), F(ContactCall, one_body), F(ContactCall, impulse_sum),
    F(ContactCall, block_size), F(ContactCall, fz), F(ContactCall, range), F(ContactCall, store),
    sizeof(ContactStore), F(ContactStore, len), F(ContactStore, off),
    sizeof(ContactOut), F(ContactOut, store), F(ContactOut, bytes), CONTACT_MAX_STORES, CONTACT_STORE_BYTES,
    sizeof(PhysicsEpaBoxCall), F(PhysicsEpaBoxCall, count), F(PhysicsEpaBoxCall, initial),
    F(PhysicsEpaBoxCall, flush_to_zero), F(PhysicsEpaBoxCall, range),
    sizeof(PhysicsSupportTables), F(PhysicsSupportTables, first_label), F(PhysicsSupportTables, three_way),
    F(PhysicsSupportTables, grouping_verified),
    sizeof(PhysicsSupportCall), F(PhysicsSupportCall, tables), F(PhysicsSupportCall, flush_to_zero),
    F(PhysicsSupportCall, range),
    sizeof(PhysicsRelXfCall), F(PhysicsRelXfCall, flush_to_zero), F(PhysicsRelXfCall, range),
    sizeof(PhysicsTriangleCall), F(PhysicsTriangleCall, range), F(PhysicsTriangleCall, writable),
};
