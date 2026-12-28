/* Keep the shared world/record bindings, exclude every legacy movie API. */
#define DIY_NO_DIRECT_UI 1
#define luaopen_DIYBaseSlots open_existing_bindings
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "lua.h"
#include "lauxlib.h"

/* Steam 38.2 (16535856). The installer checks the full game and loader hashes. */
enum {
    SLOT_RESOURCE_SIZE = 0xa0,
    SLOT_RECORD_SIZE = 0xb40,
    HOME_RECORDS = 0x980,
    HOME_RECORD_COUNT = 0x11780,
    HOME_RECORD_CAPACITY = 24,
    SLOT_RECORD_MAP = 0x930,
    BASE_SLOT_RESOURCES = 0x2d0,
    RESOURCE_ROTATION = 0x40,
    RESOURCE_SIZE_TYPE = 0x70,
    RESOURCE_SHELTER_TYPE = 0x71,
    OWNING_COMMUNITY = 0x570,
    FACILITY_DEFINITIONS = 0x23600,
    FACILITY_DEFINITION_CAPACITY = 41,
    RECORD_FACILITY = 0xb20,
    ACTOR_SLOT_ID = 0x368,
    ACTOR_FACILITY_MANAGER = 0x480,
    RECORD_POSITION = 0xb28,
    RUNTIME_RESOURCE_CAPACITY = 1024
};

typedef struct {
    _Alignas(16) unsigned char data[SLOT_RESOURCE_SIZE];
    wchar_t menu_name[48];
    unsigned char *manager;
    unsigned char *record;
    uint64_t id;
} RuntimeResource;

typedef void (*InitializeRecord)(unsigned char *, const unsigned char *, void *, unsigned char *);
typedef void (*SetObject)(unsigned char *, unsigned char *);
typedef void (*AddListener)(unsigned char *, uint64_t *, unsigned char *, const void *);
typedef void (*AddRecordToMap)(unsigned char *, uint64_t *, const void *, void *);
typedef void (*RemoveRecordFromMap)(unsigned char *, uint64_t);
typedef unsigned char *(*FindActor)(unsigned char *, uint64_t);
typedef unsigned char (*HasRecord)(unsigned char *, uint64_t);
typedef void (*ResetRecord)(unsigned char *);

typedef struct {
    wchar_t *data;
    int32_t count;
    int32_t capacity;
} GameString;

typedef void (*GetSlotUtilities)(unsigned char *manager, const unsigned char *record,
                                 uint8_t *power, uint8_t *water, GameString *power_label, GameString *water_label);
typedef void (*FreeGameMemory)(void *);

#ifndef DIY_NO_DIRECT_UI
typedef struct { uint64_t opaque[5]; } IggyPath;

static struct {
    const IggyPath *(*root_path)(void *);
    int (*name_path)(IggyPath *, const IggyPath *, const char *);
    void (*array_path)(IggyPath *, const IggyPath *, int);
    int (*get_int)(const IggyPath *, void *, void *, int *);
    int (*get_float)(const IggyPath *, void *, void *, float *);
    int (*get_bool)(const IggyPath *, void *, void *, int *);
    int (*get_text)(const IggyPath *, void *, void *, int, char *, int *);
    int (*set_string)(const IggyPath *, void *, void *, const wchar_t *, int);
} iggy;
#endif

static RuntimeResource resources[RUNTIME_RESOURCE_CAPACITY];
/* Home records are inline. Keep a valid localized resource for native iteration over a freed cell. */
static _Alignas(16) unsigned char unused_slot[SLOT_RESOURCE_SIZE];
static wchar_t unused_menu[] = L"__DIYBaseRemovedSlot";
static struct {
    unsigned char *manager;
    unsigned char *record;
    const unsigned char *source;
    uint64_t id;
    float position[3];
} removals[HOME_RECORD_CAPACITY];

static uint32_t uint_at(const unsigned char *base, size_t offset) {
    uint32_t value;
    memcpy(&value, base + offset, sizeof(value));
    return value;
}

static unsigned char *pointer_at(const unsigned char *base, size_t offset) {
    unsigned char *value;
    memcpy(&value, base + offset, sizeof(value));
    return value;
}

static int fail(lua_State *lua, const char *message) {
    lua_pushnil(lua);
    lua_pushstring(lua, message);
    return 2;
}

static unsigned char *game_image(void) {
    unsigned char *image = (unsigned char *)GetModuleHandleW(L"StateOfDecay2-Win64-Shipping.exe");
    if (!image || memcmp(image + 0x49bf70, "\x40\x55\x53\x56\x41\x56\x41\x57", 8) ||
                  memcmp(image + 0x13bd550, "\x48\x89\x5c\x24\x08", 5)) return NULL;
    return image;
}

static unsigned char *object_argument(lua_State *lua, int index) {
    int valid;
    lua_Integer address = lua_tointegerx(lua, index, &valid);
    return valid && address > 0 ? (unsigned char *)(uintptr_t)address : NULL;
}

static int coordinates(lua_State *lua, int first, float values[6]) {
    for (int i = 0; i < 6; ++i) {
        int valid;
        lua_Number number = lua_tonumberx(lua, first + i, &valid);
        if (!valid || !isfinite(number) || fabs(number) >= (i < 3 ? 100000.0 : 10000000.0)) return 0;
        values[i] = (float)number;
    }
    return 1;
}

static int rotation(lua_State *lua, int index, float quat[4]) {
    if (lua_isnoneornil(lua, index)) return 0;
    int valid;
    lua_Number yaw = lua_tonumberx(lua, index, &valid);
    if (!valid || !isfinite(yaw) || fabs(yaw) > 180.0) return -1;
    double half = yaw * (3.14159265358979323846 / 360.0);
    quat[0] = quat[1] = 0.0f;
    quat[2] = (float)sin(half);
    quat[3] = (float)cos(half);
    return 1;
}

static uint64_t name_argument(lua_State *lua, int index) {
    int valid;
    lua_Integer id = lua_tointegerx(lua, index, &valid);
    return valid && id > 0 && id <= UINT32_MAX ? (uint32_t)id : 0;
}

static RuntimeResource *find_resource(unsigned char *manager, uint64_t id) {
    for (size_t i = 0; i < RUNTIME_RESOURCE_CAPACITY; ++i) {
        RuntimeResource *resource = &resources[i];
        if (resource->manager == manager && resource->id == id &&
                pointer_at(resource->record, 0) == resource->data) return resource;
    }
    return NULL;
}

static void register_record(unsigned char *image, unsigned char *manager, unsigned char *record,
                            const unsigned char *source, uint64_t id, const float position[3]) {
    ((InitializeRecord)(image + 0x49bf70))(record, source, NULL, pointer_at(manager, OWNING_COMMUNITY));
    ((SetObject)(image + 0x1600a0))(record + 0x10, manager);
    struct { void *method; uint64_t flags; } listener = {image + 0x46f150, 0};
    uint64_t handle = 0;
    ((AddListener)(image + 0x266bd0))(record + 0x10, &handle, manager, &listener);
    struct { const uint64_t *id; unsigned char **record; } pair = {&id, &record};
    uint64_t index = 0;
    ((AddRecordToMap)(image + 0x13bd550))(manager + SLOT_RECORD_MAP, &index, &pair, NULL);
    memcpy(record + RECORD_POSITION, position, 3 * sizeof(float));
}

static void clear_record(unsigned char *image, unsigned char *record) {
    ((ResetRecord)(image + 0x4561a0))(record);
    memset(record, 0, SLOT_RECORD_SIZE);
    ((ResetRecord)(image + 0x454c00))(record);
}

static void unlink_record(unsigned char *image, unsigned char *manager, unsigned char *record, uint64_t id) {
    memcpy(unused_slot, pointer_at(record, 0), SLOT_RESOURCE_SIZE);
    memset(unused_slot + 8, 0, sizeof(id));
    const GameString menu = {unused_menu, sizeof(unused_menu) / sizeof(*unused_menu),
                             sizeof(unused_menu) / sizeof(*unused_menu)};
    memcpy(unused_slot + 0x10, &menu, sizeof(menu));
    ((RemoveRecordFromMap)(image + 0x13b93f0))(manager + SLOT_RECORD_MAP, id);
    clear_record(image, record);
    ((InitializeRecord)(image + 0x49bf70))(record, unused_slot, NULL, pointer_at(manager, OWNING_COMMUNITY));
    ((SetObject)(image + 0x1600a0))(record + 0x10, manager);
}

#include "Config.h"
/* The 24 embedded records end exactly at the manager's count. Never resize them.
   Stable addresses are required by listeners, the ID map and the menu. */
#define SENTINEL 0x2812345678ABCDEFULL
static int is_bank_owner(unsigned char *m);
static int bank_ok(unsigned char *m);

typedef struct {
    uint64_t id, before;
    _Alignas(16) unsigned char bytes[SLOT_RECORD_SIZE];
    uint64_t after;
} Cell;
static struct {
    unsigned char *owner;
    unsigned used;
    Cell slots[EXTRA_HOME];
} extension;

static unsigned extra_count(unsigned char *m) {
    return extension.owner == m ? extension.used : 0;
}

static unsigned char *record_at(unsigned char *m, unsigned i) {
    return i < HOME_RECORD_CAPACITY ? m + HOME_RECORDS + i * SLOT_RECORD_SIZE :
           extension.slots[i - HOME_RECORD_CAPACITY].bytes;
}

_Static_assert(HOME_RECORDS + HOME_RECORD_CAPACITY * SLOT_RECORD_SIZE == HOME_RECORD_COUNT, "inline capacity");

static int is_parking_resource(const unsigned char *res) {
    if (!res || res == unused_slot) return 0;
    GameString name;
    memcpy(&name, res + 16, sizeof name);
    return name.data && name.count >= 21 && name.count <= 48 && name.count <= name.capacity &&
           _wcsnicmp(name.data, L"btn_facility_parking", 20) == 0;
}

static unsigned occupied_count(unsigned char *m) {
    unsigned n = 0;
    int migrated = is_bank_owner(m);
    unsigned limit = migrated ? SHARED_CAPACITY : 31;
    unsigned defs = migrated ? OFF_FACILITY_DEFS : 0x1e580;
    for (unsigned i = 1; i <= limit; i++)
        n += pointer_at(m, defs + 8 * i) != NULL;
    return n;
}

static unsigned total_demand(unsigned char *m) {
    unsigned demand = occupied_count(m);
    unsigned count = uint_at(m, HOME_RECORD_COUNT);
    if (count > HOME_RECORD_CAPACITY) return SHARED_CAPACITY + 1;
    int migrated = is_bank_owner(m);
    unsigned defs = migrated ? OFF_FACILITY_DEFS : 0x1e580;
    unsigned limit = migrated ? SHARED_CAPACITY : 31;
    for (unsigned i = 0; i < count + extra_count(m); ++i) {
        unsigned char *r = record_at(m, i), *res = pointer_at(r, 0);
        if (!res || res == unused_slot) continue;
        unsigned idx = uint_at(r, RECORD_FACILITY);
        if (idx > limit) return SHARED_CAPACITY + 1;
        /* DIY parking spots share a native parking definition index and never allocate new shared IDs. */
        if (is_parking_resource(res)) continue;
        if (!idx || !pointer_at(m, defs + 8 * idx)) ++demand;
    }
    return demand;
}

static Cell *available(unsigned char *m) {
    if (uint_at(m, HOME_RECORD_COUNT) != HOME_RECORD_CAPACITY ||
        (extension.owner && extension.owner != m)) return NULL;
    for (unsigned i = 0; i < extension.used; i++)
        if (pointer_at(extension.slots[i].bytes, 0) == unused_slot) {
            unsigned k = 0;
            while (k < HOME_RECORD_CAPACITY && removals[k].record != extension.slots[i].bytes) ++k;
            if (k == HOME_RECORD_CAPACITY) return &extension.slots[i];
        }
    return extension.used < EXTRA_HOME ? &extension.slots[extension.used] : NULL;
}

static void begin_cell(unsigned char *im, unsigned char *m, Cell *c, uint64_t id) {
    c->before = c->after = SENTINEL;
    c->id = id;
    if (!pointer_at(c->bytes, 0)) ((ResetRecord)(im + 0x454c00))(c->bytes);
    extension.owner = m;
    if (c == extension.slots + extension.used) ++extension.used;
}

static void reset_extension_for_manager(unsigned char *im, unsigned char *m) {
    if (extension.owner == m) {
        for (unsigned i = 0; i < extension.used; i++) {
            Cell *c = &extension.slots[i];
            if (pointer_at(c->bytes, 0)) {
                ((ResetRecord)(im + 0x4561a0))(c->bytes);
            }
            memset(c, 0, sizeof *c);
        }
        extension.owner = NULL;
        extension.used = 0;
    }
    for (size_t i = 0; i < RUNTIME_RESOURCE_CAPACITY; ++i) {
        if (resources[i].manager == m) memset(&resources[i], 0, sizeof resources[i]);
    }
    for (size_t i = 0; i < HOME_RECORD_CAPACITY; ++i) {
        if (removals[i].manager == m) memset(&removals[i], 0, sizeof removals[i]);
    }
}

static int phase_status(lua_State *L) {
    unsigned char *m = object_argument(L, 1);
    if (!game_image() || !m || uint_at(m, HOME_RECORD_COUNT) > HOME_RECORD_CAPACITY ||
        (extension.owner && (extension.owner != m || uint_at(m, HOME_RECORD_COUNT) != HOME_RECORD_CAPACITY)))
        return fail(L, "Invalid manager");
    int migrated = is_bank_owner(m);
    if (migrated && !bank_ok(m)) return fail(L, "Bank not migrated or guards changed");
    unsigned limit = migrated ? SHARED_CAPACITY : 31;
    unsigned defs = migrated ? OFF_FACILITY_DEFS : 0x1e580;
    unsigned slot_ids = migrated ? OFF_SLOT_IDS : 0x1e480;
    unsigned count = uint_at(m, HOME_RECORD_COUNT), built = 0, active = 0;
    uint64_t mask = 0, parking_mask = 0;
    for (unsigned i = 0; i < count + extra_count(m); i++) {
        unsigned char *r = record_at(m, i), *res = pointer_at(r, 0);
        if (i >= HOME_RECORD_CAPACITY) {
            Cell *c = &extension.slots[i - HOME_RECORD_CAPACITY];
            if (c->before != SENTINEL || c->after != SENTINEL) return fail(L, "Changed guard");
            if (res == unused_slot) continue;
            if (!res || memcmp(res + 8, &c->id, 8) || !((HasRecord)(game_image() + 0x46a370))(m, c->id))
                return fail(L, "Lost extension ID");
            ++active;
        }
        unsigned n = uint_at(r, RECORD_FACILITY);
        if (n > limit) return fail(L, "Invalid definition index");
        if (!n) continue;
        unsigned char *def = pointer_at(m, defs + 8 * n);
        if (!res || !def) return fail(L, "Bad facility binding");
        int parking = is_parking_resource(res);
        if (!parking && memcmp(res + 8, m + slot_ids + 8 * n, 8))
            return fail(L, "Bad facility binding");
        if (mask & (1ULL << n)) {
            if (!parking || !(parking_mask & (1ULL << n)))
                return fail(L, "Duplicate index");
            /* Shared DIY parking record referencing an existing native parking definition. */
            continue;
        }
        mask |= 1ULL << n;
        if (parking) parking_mask |= 1ULL << n;
        built++;
    }
    lua_pushinteger(L, count);
    lua_pushinteger(L, built);
    lua_pushinteger(L, occupied_count(m));
    lua_pushinteger(L, active);
    lua_pushinteger(L, uint_at(m, 0x1cb90));
    lua_pushinteger(L, uint_at(m, 0x1e220));
    for (unsigned i = 0; i < extra_count(m); i++)
        lua_pushinteger(L, uint_at(extension.slots[i].bytes, RECORD_FACILITY));
    return 6 + extra_count(m);
}

/* Production capacity breakdown query (works in both expanded and degraded modes). */
static int capacity_breakdown(lua_State *L) {
    unsigned char *m = object_argument(L, 1);
    if (!game_image() || !m) return fail(L, "Invalid manager");
    unsigned count = uint_at(m, HOME_RECORD_COUNT);
    if (count > HOME_RECORD_CAPACITY) return fail(L, "Invalid manager");
    int migrated = is_bank_owner(m) && bank_ok(m);
    unsigned limit = migrated ? SHARED_CAPACITY : 31;
    unsigned defs = migrated ? OFF_FACILITY_DEFS : 0x1e580;
    unsigned actions = migrated ? OFF_CURRENT_ACTIONS : 0x1e280;
    unsigned home_total = 0, home_built = 0, home_empty = 0, extra_active = 0, extra_busy = 0, extra_built = 0;
    uint64_t seen_defs = 0;
    for (unsigned i = 0; i < count + extra_count(m); ++i) {
        unsigned char *r = record_at(m, i), *res = pointer_at(r, 0);
        if (!res || res == unused_slot) continue;
        ++home_total;
        if (i >= HOME_RECORD_CAPACITY) ++extra_active;
        unsigned idx = uint_at(r, RECORD_FACILITY);
        int parking = is_parking_resource(res);
        if (idx && idx <= limit && pointer_at(m, defs + 8 * idx)) {
            if (!(seen_defs & (1ULL << idx))) {
                seen_defs |= 1ULL << idx;
                ++home_built;
            }
            if (i >= HOME_RECORD_CAPACITY) {
                ++extra_built;
                if (pointer_at(m, actions + 8 * idx) != NULL) ++extra_busy;
            }
        } else if (!parking) {
            ++home_empty;
        }
    }
    unsigned occupied = occupied_count(m);
    unsigned demand = total_demand(m);
    lua_pushinteger(L, count);
    lua_pushinteger(L, home_total);
    lua_pushinteger(L, home_built);
    lua_pushinteger(L, home_empty);
    lua_pushinteger(L, occupied);
    lua_pushinteger(L, demand);
    lua_pushinteger(L, extra_active);
    lua_pushinteger(L, extra_built);
    lua_pushinteger(L, extra_busy);
    lua_pushboolean(L, migrated);
    lua_pushinteger(L, limit);
    lua_pushinteger(L, migrated ? HOME_CAPACITY : HOME_RECORD_CAPACITY);
    lua_pushinteger(L, SHARED_RESERVE);
    return 13;
}

static int phase_action(lua_State *L) {
    unsigned char *obj = object_argument(L, 1);
    if (!game_image() || !obj || !(uint_at(obj, 8) & 0x10) || uint_at(obj, 24) != name_argument(L, 2))
        return fail(L, "Expected original action");
    lua_pushinteger(L, uint_at(obj, 12));
    return 1;
}

static unsigned char *empty_record(unsigned char *manager, uint64_t id) {
    uint32_t count = uint_at(manager, HOME_RECORD_COUNT);
    if (count > HOME_RECORD_CAPACITY) return NULL;
    for (uint32_t i = 0; i < count + extra_count(manager); ++i) {
        unsigned char *record = record_at(manager, i);
        const unsigned char *source = pointer_at(record, 0);
        if (!source || source == unused_slot) continue;
        uint64_t name;
        memcpy(&name, source + 8, sizeof(name));
        if (name != id) continue;
        uint32_t facility = uint_at(record, RECORD_FACILITY);
        if (!source[0] && !uint_at(source, 0x80) && !uint_at(source, 0x90) &&
                facility < (is_bank_owner(manager) ? TABLE_ROWS : 32) && !pointer_at(manager, (is_bank_owner(manager) ? OFF_FACILITY_DEFS : 0x1e580) + facility * 8))
            return record;
        break;
    }
    return NULL;
}

static int add_empty_slot(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    const unsigned char *settings = object_argument(lua, 2);
    if (!image || !manager || !settings) return fail(lua, "Invalid game or active base");
    int valid;
    lua_Integer donor_index = lua_tointegerx(lua, 3, &valid);
    uint64_t id = name_argument(lua, 4);
    if (!valid || donor_index < 1 || !id) return fail(lua, "Invalid facility slot template or ID");
    float points[6];
    if (!coordinates(lua, 5, points)) return fail(lua, "Invalid facility slot position");
    float quat[4];
    int rotate = rotation(lua, 14, quat);
    if (rotate < 0) return fail(lua, "Invalid facility slot rotation");
    size_t menu_length;
    const char *menu = lua_tolstring(lua, 11, &menu_length);
    if (!menu || menu_length < 4 || menu_length >= 48) return fail(lua, "Invalid facility menu slot");
    int valid_size, valid_shelter;
    lua_Integer size_type = lua_tointegerx(lua, 12, &valid_size);
    lua_Integer shelter_type = lua_tointegerx(lua, 13, &valid_shelter);
    if (!valid_size || !valid_shelter || size_type < 0 || size_type > 1 || shelter_type < 0 || shelter_type > 1)
        return fail(lua, "Invalid facility size or shelter type");

    const unsigned char *rows = pointer_at(settings, BASE_SLOT_RESOURCES);
    uint32_t row_count = uint_at(settings, BASE_SLOT_RESOURCES + 8);
    uint32_t count = uint_at(manager, HOME_RECORD_COUNT);
    unsigned char *community = pointer_at(manager, OWNING_COMMUNITY);
    if (!rows || donor_index > row_count || !community || count > HOME_RECORD_CAPACITY)
        return fail(lua, "The active base has no free facility record");
    if (((HasRecord)(image + 0x46a370))(manager, id)) return fail(lua, "This facility slot ID is already registered");

    const unsigned char *donor = rows + (donor_index - 1) * SLOT_RESOURCE_SIZE;
    if (donor[0] != 0 || uint_at(donor, 0x80) || uint_at(donor, 0x90))
        return fail(lua, "The template is not an empty buildable facility slot");
    uint32_t cell = 0;
    for (; cell < count; ++cell) {
        if (pointer_at(manager, HOME_RECORDS + cell * SLOT_RECORD_SIZE) == unused_slot) break;
    }
    int extra = cell == HOME_RECORD_CAPACITY;
    Cell *next = extra ? available(manager) : NULL;
    if (extra && (!next || !bank_ok(manager) || total_demand(manager) + 1 > SHARED_CAPACITY - SHARED_RESERVE))
        return fail(lua, "Extension unavailable");
    unsigned char *record = extra ? next->bytes : manager + HOME_RECORDS + cell * SLOT_RECORD_SIZE;
    if (cell == count && pointer_at(record, 0) && pointer_at(record, 0) != unused_slot)
        return fail(lua, "The next facility record is occupied");

    RuntimeResource *resource = NULL;
    for (size_t i = 0; i < RUNTIME_RESOURCE_CAPACITY; ++i) {
        if (!resources[i].manager) {
            resource = &resources[i];
            break;
        }
    }
    if (!resource) return fail(lua, "No runtime facility resources are available");

    memcpy(resource->data, donor, SLOT_RESOURCE_SIZE);
    resource->data[RESOURCE_SIZE_TYPE] = (unsigned char)size_type;
    resource->data[RESOURCE_SHELTER_TYPE] = (unsigned char)shelter_type;
    memcpy(resource->data + 8, &id, sizeof(id));
    for (size_t i = 0; i < menu_length; ++i) resource->menu_name[i] = (wchar_t)(unsigned char)menu[i];
    resource->menu_name[menu_length] = 0;
    struct { wchar_t *data; uint32_t count; uint32_t capacity; } menu_value = {
        resource->menu_name, (uint32_t)menu_length + 1, (uint32_t)menu_length + 1
    };
    memcpy(resource->data + 0x10, &menu_value, sizeof(menu_value));
    if (rotate) memcpy(resource->data + RESOURCE_ROTATION, quat, sizeof(quat));
    memcpy(resource->data + 0x50, points, 3 * sizeof(float));

    if (pointer_at(record, 0) == unused_slot) clear_record(image, record);
    if (extra) {
        begin_cell(image, manager, next, id);
    }
    if (!extra && cell == count) {
        ++count;
        memcpy(manager + HOME_RECORD_COUNT, &count, sizeof(count));
    }
    register_record(image, manager, record, resource->data, id, points + 3);
    resource->record = record;
    resource->id = id;
    resource->manager = manager;
    lua_pushboolean(lua, 1);
    return 1;
}

static int bind_slot_actor(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    unsigned char *actor = object_argument(lua, 2);
    if (!image || !manager || !actor) return fail(lua, "Invalid facility actor or manager");
    uint64_t id;
    memcpy(&id, actor + ACTOR_SLOT_ID, sizeof(id));
    if (!((HasRecord)(image + 0x46a370))(manager, id) || pointer_at(actor, ACTOR_FACILITY_MANAGER) != manager)
        return fail(lua, "The new facility actor was not initialized");
    FindActor lookup = (FindActor)(image + 0x465790);
    if (lookup(manager, id) != actor) ((SetObject)(image + 0x46f0d0))(manager, actor);
    if (lookup(manager, id) != actor) return fail(lua, "Native lookup missed the new facility actor");
    lua_pushboolean(lua, 1);
    return 1;
}

static int rollback_empty_slot(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    uint64_t id = name_argument(lua, 2);
    RuntimeResource *resource = manager && id ? find_resource(manager, id) : NULL;
    if (!image || !resource) return fail(lua, "No newly registered facility to roll back");
    if (empty_record(manager, id) != resource->record || ((FindActor)(image + 0x465790))(manager, id))
        return fail(lua, "The new facility is no longer safe to roll back");
    unlink_record(image, manager, resource->record, id);
    memset(resource, 0, sizeof(*resource));
    lua_pushboolean(lua, 1);
    return 1;
}

static int detach_empty_slot(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    uint64_t id = name_argument(lua, 2);
    unsigned char *record = image && manager && id ? empty_record(manager, id) : NULL;
    if (!record || !((HasRecord)(image + 0x46a370))(manager, id))
        return fail(lua, "Only an empty buildable facility slot can be removed");
    size_t i = 0;
    while (i < HOME_RECORD_CAPACITY && removals[i].record) ++i;
    if (i == HOME_RECORD_CAPACITY) return fail(lua, "Too many simultaneous removals");
    removals[i].manager = manager;
    removals[i].record = record;
    removals[i].source = pointer_at(record, 0);
    removals[i].id = id;
    memcpy(removals[i].position, record + RECORD_POSITION, sizeof(removals[i].position));
    unlink_record(image, manager, record, id);
    lua_pushboolean(lua, 1);
    return 1;
}

static int finish_removal(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    uint64_t id = name_argument(lua, 2);
    if (!image || !manager || !id) return fail(lua, "Invalid facility removal");
    for (size_t i = 0; i < HOME_RECORD_CAPACITY; ++i) {
        if (removals[i].manager != manager || removals[i].id != id) continue;
        if (lua_toboolean(lua, 3)) {
            for (size_t j = 0; j < RUNTIME_RESOURCE_CAPACITY; ++j) {
                if (resources[j].data == removals[i].source) memset(&resources[j], 0, sizeof(resources[j]));
            }
        } else {
            unsigned char *record = removals[i].record;
            if (pointer_at(record, 0) != unused_slot) return fail(lua, "The removed facility record is occupied");
            clear_record(image, record);
            register_record(image, manager, record, removals[i].source, id, removals[i].position);
        }
        memset(&removals[i], 0, sizeof(removals[i]));
        lua_pushboolean(lua, 1);
        return 1;
    }
    return fail(lua, "No such pending facility removal");
}

static int move_runtime_slot(lua_State *lua) {
    unsigned char *manager = object_argument(lua, 1);
    uint64_t id = name_argument(lua, 2);
    RuntimeResource *resource = manager && id ? find_resource(manager, id) : NULL;
    float points[6];
    if (!game_image() || !resource || !coordinates(lua, 3, points))
        return fail(lua, "No runtime facility slot at the requested position");
    float quat[4];
    int rotate = rotation(lua, 9, quat);
    if (rotate < 0) return fail(lua, "Invalid facility slot rotation");
    if (rotate) memcpy(resource->data + RESOURCE_ROTATION, quat, sizeof(quat));
    memcpy(resource->data + 0x50, points, 3 * sizeof(float));
    memcpy(resource->record + RECORD_POSITION, points + 3, 3 * sizeof(float));
    lua_pushboolean(lua, 1);
    return 1;
}

static const char *utility_source(uint8_t supplied, const GameString *label) {
    if (!supplied) return "OFF";
    if (label->data && label->count == 6 && memcmp(label->data, L"local", 6 * sizeof(wchar_t)) == 0)
        return "LOCAL";
    return "ON";
}

static int slot_utilities(lua_State *lua) {
    unsigned char *image = game_image();
    unsigned char *manager = object_argument(lua, 1);
    uint64_t id = name_argument(lua, 2);
    if (!image || !manager || !id || !pointer_at(manager, OWNING_COMMUNITY) ||
            memcmp(image + 0x468de0, "\x48\x89\x5c\x24\x08\x48\x89\x6c\x24\x10", 10))
        return 0;
    uint32_t count = uint_at(manager, HOME_RECORD_COUNT);
    if (count > HOME_RECORD_CAPACITY) return 0;

    for (uint32_t index = 0; index < count + extra_count(manager); ++index) {
        const unsigned char *record = record_at(manager, index);
        const unsigned char *resource = pointer_at(record, 0);
        uint64_t record_id;
        if (!resource) continue;
        memcpy(&record_id, resource + 8, sizeof(record_id));
        if (record_id != id) continue;

        /* Use the same game-thread query as BaseManagementUI. The game owns both strings. */
        GameString water_label = {0}, power_label = {0};
        uint8_t water = 0, power = 0;
        ((GetSlotUtilities)(image + 0x468de0))(manager, record, &power, &water, &power_label, &water_label);
        lua_pushstring(lua, utility_source(water, &water_label));
        lua_pushstring(lua, utility_source(power, &power_label));
        FreeGameMemory free_game = (FreeGameMemory)(image + 0x10ab810);
        if (water_label.data) free_game(water_label.data);
        if (power_label.data) free_game(power_label.data);
        return 2;
    }
    return 0;
}

#ifndef DIY_NO_DIRECT_UI
static const IggyPath *base_movie_root(lua_State *lua) {
    unsigned char *image = game_image();
    const unsigned char *movie = object_argument(lua, 1);
    if (!image || !movie) return NULL;

    /* Resolve the same live player as UI movie Invoke, including the handle generation check. */
    const unsigned char *peer = pointer_at(movie, 0x28);
    if (!peer) return NULL;
    const unsigned char *vtable = pointer_at(peer, 0);
    if (!vtable || pointer_at(vtable, 0x1f0) != image + 0x29c4d50) return NULL;
    uint32_t handle = uint_at(peer, 0xc8);
    uint32_t index = handle & 0xffff;
    if (index < 1 || index > 29) return NULL;
    uint32_t generation = uint_at(image, 0x474ce10 + index * 4);
    if ((generation & 0xffff) != handle >> 16 || (generation & 0x80000)) return NULL;
    unsigned char *player = pointer_at(image, 0x474bb60 + index * 0x48);
    if (!player) return NULL;

    if (!iggy.root_path) {
        HMODULE module = GetModuleHandleW(L"iggy_w64.dll");
        if (!module) return NULL;
        iggy.name_path = (void *)GetProcAddress(module, "IggyValuePathMakeNameRef");
        iggy.array_path = (void *)GetProcAddress(module, "IggyValuePathMakeArrayRef");
        iggy.get_int = (void *)GetProcAddress(module, "IggyValueGetS32RS");
        iggy.get_float = (void *)GetProcAddress(module, "IggyValueGetF32RS");
        iggy.get_bool = (void *)GetProcAddress(module, "IggyValueGetBooleanRS");
        iggy.get_text = (void *)GetProcAddress(module, "IggyValueGetStringUTF8RS");
        iggy.set_string = (void *)GetProcAddress(module, "IggyValueSetStringUTF16RS");
        if (!iggy.name_path || !iggy.array_path || !iggy.get_int || !iggy.get_float ||
                !iggy.get_bool || !iggy.get_text || !iggy.set_string) return NULL;
        iggy.root_path = (void *)GetProcAddress(module, "IggyPlayerRootPath");
        if (!iggy.root_path) return NULL;
    }
    return iggy.root_path(player);
}

static int base_menu_state(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    IggyPath path;
    int state;
    if (!root || !iggy.name_path(&path, root, "uiStateIndex") ||
            iggy.get_int(&path, NULL, NULL, &state) != 0 || state < 0 || state >= 18)
        return 0;
    lua_pushinteger(lua, state);
    return 1;
}

static void push_movie_text(lua_State *lua, const IggyPath *parent, const char *key) {
    IggyPath path;
    char text[4096] = {0};
    int length = 0;
    if (iggy.name_path(&path, parent, key) &&
            iggy.get_text(&path, NULL, NULL, sizeof(text), text, &length) == 0)
        text[sizeof(text) - 1] = 0;
    else
        text[0] = 0;
    lua_pushstring(lua, text);
}

static int base_focused_slot(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    if (!root) return 0;
    push_movie_text(lua, root, "m_currentFacilitySlotID");
    return 1;
}

static int base_slot_text(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    const char *name = lua_tostring(lua, 2);
    IggyPath info, slots, record;
    if (!root || !name || !*name || strlen(name) >= 48 ||
            !iggy.name_path(&info, root, "m_facilitySlotInfo") ||
            !iggy.name_path(&slots, &info, "m_slots") ||
            !iggy.name_path(&record, &slots, name)) return 0;
    push_movie_text(lua, &record, "m_facilityInSlotFlyoutName");
    push_movie_text(lua, &record, "m_facilitySlotSubtitle");
    push_movie_text(lua, &record, "m_description");
    return 3;
}

static int movie_number(const IggyPath *parent, const char *name, float *result) {
    IggyPath path;
    return iggy.name_path(&path, parent, name) && iggy.get_float(&path, NULL, NULL, result) == 0 &&
           isfinite(*result);
}

static int movie_bounds(const IggyPath *clip, float bounds[4]) {
    IggyPath transform, rect;
    float width, height;
    if (!iggy.name_path(&transform, clip, "transform") || !iggy.name_path(&rect, &transform, "pixelBounds") ||
            !movie_number(&rect, "x", &bounds[0]) || !movie_number(&rect, "y", &bounds[1]) ||
            !movie_number(&rect, "width", &width) || !movie_number(&rect, "height", &height) ||
            width <= 0 || height <= 0) return 0;
    bounds[2] = bounds[0] + width;
    bounds[3] = bounds[1] + height;
    return 1;
}

static int diy_panel(const IggyPath *root, IggyPath *background, IggyPath *panel) {
    IggyPath field;
    int ready = 0;
    /* A child path retains its parent address through the final Iggy access. */
    return root && iggy.name_path(background, root, "menu_base") &&
        iggy.name_path(panel, background, "diyControls") && iggy.name_path(&field, panel, "ready") &&
        iggy.get_bool(&field, NULL, NULL, &ready) == 0 && ready;
}

static int diy_page_click(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    IggyPath background, panel, field;
    int clicked;
    if (!diy_panel(root, &background, &panel) || !iggy.name_path(&field, &panel, "clicked") ||
            iggy.get_int(&field, NULL, NULL, &clicked) != 0) return 0;
    lua_pushinteger(lua, clicked);
    return 1;
}

static int diy_page_config(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    size_t length;
    const char *config = lua_tolstring(lua, 2, &length);
    IggyPath background, panel, field;
    if (!config || length > 4096 || !diy_panel(root, &background, &panel) ||
            !iggy.name_path(&field, &panel, "config")) return 0;
    wchar_t wide[4097];
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = config[i];
        if (!byte || byte >= 128) return 0;
        wide[i] = byte;
    }
    wide[length] = 0;
    lua_pushboolean(lua, iggy.set_string(&field, NULL, NULL, wide, (int)length));
    return 1;
}

static int diy_card_rect(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    const char *name = lua_tostring(lua, 2);
    IggyPath background, panel, cards, card, visible, stage;
    float bounds[4], width, height;
    int shown = 0;
    if (!name || strncmp(name, "btn_facility_", 13) || !diy_panel(root, &background, &panel) ||
            !iggy.name_path(&cards, &panel, "cards") || !iggy.name_path(&card, &cards, name) ||
            !iggy.name_path(&visible, &card, "visible") || iggy.get_bool(&visible, NULL, NULL, &shown) != 0 ||
            !shown || !movie_bounds(&card, bounds) || !iggy.name_path(&stage, root, "stage") ||
            !movie_number(&stage, "stageWidth", &width) || !movie_number(&stage, "stageHeight", &height) ||
            width <= 0 || height <= 0) return 0;
    for (int i = 0; i < 4; ++i) lua_pushnumber(lua, bounds[i] / (i % 2 ? height : width));
    return 4;
}

static int planning_hud(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    IggyPath timer, panel, field;
    size_t length;
    const char *config = lua_tolstring(lua, 2, &length);
    if (!root || !config || length > 4096 ||
            !iggy.name_path(&timer, root, "menu_demo_timer") ||
            !iggy.name_path(&panel, &timer, "diyPlanning") ||
            !iggy.name_path(&field, &panel, "config")) return 0;

    wchar_t wide[4097];
    int chars = length ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, config, (int)length, wide, 4096) : 0;
    if (!chars && length) return 0;
    wide[chars] = 0;
    if (!iggy.set_string(&field, NULL, NULL, wide, chars)) return 0;
    int shown = 0;
    if (!iggy.name_path(&field, &panel, "visible") ||
            iggy.get_bool(&field, NULL, NULL, &shown) != 0) return 0;
    lua_pushboolean(lua, shown);
    return 1;
}

static int base_slot_center(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    const char *name = lua_tostring(lua, 2);
    IggyPath array, overview, layout, card, stage, visible;
    int shown = 0;
    float bounds[4], width, height;
    if (!root || !name || !*name || !iggy.name_path(&array, root, "uiStates")) return 0;
    iggy.array_path(&overview, &array, 0);
    if (!iggy.name_path(&layout, &overview, "m_facilityLocations") ||
            !iggy.name_path(&card, &layout, name) || !iggy.name_path(&visible, &card, "visible") ||
            iggy.get_bool(&visible, NULL, NULL, &shown) != 0 || !shown || !movie_bounds(&card, bounds) ||
            !iggy.name_path(&stage, root, "stage") || !movie_number(&stage, "stageWidth", &width) ||
            !movie_number(&stage, "stageHeight", &height) || width <= 0 || height <= 0) return 0;
    lua_pushnumber(lua, (bounds[0] + bounds[2]) / (2 * width));
    lua_pushnumber(lua, (bounds[1] + bounds[3]) / (2 * height));
    return 2;
}

static int base_flyout_rect(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    if (!root) return 0;
    int state = (int)lua_tointeger(lua, 2);
    const char *side = NULL;
    switch (state) {
        case 2: side = "btn_buffs"; break;
        case 3: side = "btn_resources"; break;
        case 6: side = "btn_population"; break;
        case 7: side = "btn_morale"; break;
        case 9: side = "btn_noise"; break;
        case 11: side = "btn_threat"; break;
    }

    IggyPath part[4], visible, stage;
    const IggyPath *clip = &part[3];
    if (state == 0) {
        if (!iggy.name_path(&part[0], root, "uiStates")) return 0;
        iggy.array_path(&part[1], &part[0], 0);
        if (!iggy.name_path(&part[2], &part[1], "m_flyout") ||
                !iggy.name_path(&part[3], &part[2], "clip")) return 0;
    } else {
        if (!side || !iggy.name_path(&part[0], root, "menu_stats") ||
                !iggy.name_path(&part[1], &part[0], "container_stats") ||
                !iggy.name_path(&part[2], &part[1], side) ||
                !iggy.name_path(&part[3], &part[2], "container_stat_info")) return 0;
    }
    int shown = 0;
    float bounds[4], stage_width, stage_height;
    if (!iggy.name_path(&visible, clip, "visible") || iggy.get_bool(&visible, NULL, NULL, &shown) != 0 || !shown ||
            !iggy.name_path(&stage, root, "stage") || !movie_number(&stage, "stageWidth", &stage_width) ||
            !movie_number(&stage, "stageHeight", &stage_height) || stage_width <= 0 || stage_height <= 0)
        return 0;
    IggyPath info, panel, box, arrow;
    if (state == 0 && iggy.name_path(&info, clip, "container_facility_slot_info") &&
            iggy.name_path(&panel, &info, "container_info_panel") &&
            iggy.name_path(&box, &panel, "container_box_small") && movie_bounds(&box, bounds)) {
        float pointer[4];
        if (iggy.name_path(&arrow, &info, "container_flyout_arrow") && movie_bounds(&arrow, pointer)) {
            bounds[0] = fminf(bounds[0], pointer[0]);
            bounds[1] = fminf(bounds[1], pointer[1]);
            bounds[2] = fmaxf(bounds[2], pointer[2]);
            bounds[3] = fmaxf(bounds[3], pointer[3]);
        }
    } else if (!movie_bounds(clip, bounds)) {
        return 0;
    }
    if (bounds[2] - bounds[0] > stage_width || bounds[3] - bounds[1] > stage_height) return 0;
    lua_pushnumber(lua, bounds[0] / stage_width);
    lua_pushnumber(lua, bounds[1] / stage_height);
    lua_pushnumber(lua, bounds[2] / stage_width);
    lua_pushnumber(lua, bounds[3] / stage_height);
    return 4;
}

static int focus_base_slot(lua_State *lua) {
    const IggyPath *root = base_movie_root(lua);
    size_t length;
    const char *name = lua_tolstring(lua, 2, &length);
    if (!root || !name || length < 14 || length >= 48 || memcmp(name, "btn_facility_", 13))
        return fail(lua, "The Base page or facility name is unavailable");

    wchar_t wide_name[48];
    for (size_t i = 0; i < length; ++i) {
        unsigned char ch = name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_'))
            return fail(lua, "The facility name is invalid");
        wide_name[i] = ch;
    }
    wide_name[length] = 0;

    IggyPath info, slots, record, type, focus;
    int slot_type;
    if (!iggy.name_path(&info, root, "m_facilitySlotInfo") || !iggy.name_path(&slots, &info, "m_slots") ||
            !iggy.name_path(&record, &slots, name) || !iggy.name_path(&type, &record, "m_slotType") ||
            iggy.get_int(&type, NULL, NULL, &slot_type) != 0 || (slot_type != 1 && slot_type != 2))
        return fail(lua, "The Base page has not loaded this building slot");
    if (!iggy.name_path(&focus, root, "m_currentFacilitySlotID") ||
            !iggy.set_string(&focus, NULL, NULL, wide_name, (int)length))
        return fail(lua, "The Base page could not focus the building slot");
    lua_pushboolean(lua, 1);
    return 1;
}

#endif
__declspec(dllexport) int luaopen_DIYBaseSlots(lua_State *lua) {
    static const luaL_Reg methods[] = {
        {"add_empty_slot", add_empty_slot},
        {"bind_slot_actor", bind_slot_actor},
        {"rollback_empty_slot", rollback_empty_slot},
        {"detach_empty_slot", detach_empty_slot},
        {"finish_removal", finish_removal},
        {"move_runtime_slot", move_runtime_slot},
        {"slot_utilities", slot_utilities},
#ifndef DIY_NO_DIRECT_UI
        {"base_menu_state", base_menu_state},
        {"base_focused_slot", base_focused_slot},
        {"base_slot_text", base_slot_text},
        {"base_flyout_rect", base_flyout_rect},
        {"base_slot_center", base_slot_center},
        {"diy_page_click", diy_page_click},
        {"diy_page_config", diy_page_config},
        {"diy_card_rect", diy_card_rect},
        {"planning_hud", planning_hud},
        {"focus_base_slot", focus_base_slot},
#endif
        {NULL, NULL}
    };
    luaL_newlib(lua, methods);
    return 1;
}

#include "Tables.h"
/* Single active community at a time (Phase7). Group layouts by the final inline ID.
   The first enumeration migrates the shared bank even without overflow plots and
   registers overflow slots before deserialization. Partial hook install failures
   cleanly unwind MinHook state. */
#include <MinHook.h>
typedef struct { void (*visit)(void *, unsigned char *); void *arg; } SlotVisitor;
static void (*walk)(unsigned char *, SlotVisitor *);
static unsigned char *(*by_label)(unsigned char *, GameString *);
static unsigned long visits, restores, seen, anchored, managerSize, plannedCalls;
static int hooks_ready;

typedef struct {
    RuntimeResource resource;
    uint64_t anchor;
    float pos[3];
} Plan;
static Plan plans[64 * EXTRA_HOME];
static unsigned plan_count;

static void ensure_records(unsigned char *m) {
    ++seen;
    if (!m || extension.owner || bank.error) return;
    unsigned count = uint_at(m, HOME_RECORD_COUNT);
    if (!count || count > HOME_RECORD_CAPACITY || !pointer_at(m, OWNING_COMMUNITY)) return;
    /* Migrate the shared table even if there are no preloaded overflow plots. */
    if (!bank.owner && !start_bank(game_image(), m)) return;
    if (bank.owner != m || !plan_count) return;
    ++plannedCalls;
    managerSize = uint_at(m, HOME_RECORD_COUNT);
    if (managerSize != HOME_RECORD_CAPACITY) return;
    unsigned char *im = game_image(), *tail = pointer_at(m, HOME_RECORDS + (HOME_RECORD_CAPACITY - 1) * SLOT_RECORD_SIZE);
    if (!im || !tail || tail == unused_slot) return;
    uint64_t anchor;
    memcpy(&anchor, tail + 8, 8);
    HasRecord has = (HasRecord)(im + 0x46a370);
    if (!anchor || !has(m, anchor)) return;
    Plan *matched[EXTRA_HOME];
    unsigned n = 0;
    for (unsigned i = 0; i < plan_count; i++) {
        Plan *p = &plans[i];
        if (anchor != p->anchor) continue;
        if (n >= EXTRA_HOME || has(m, p->resource.id)) return;
        matched[n++] = p;
    }
    if (!n) return;
    if (occupied_count(m) + n > SHARED_CAPACITY) {
        bank.error = 4;
        bank.failed_manager = m;
        return;
    }
    if (!bank_ok(m)) return;
    ++anchored;
    for (unsigned i = 0; i < n; i++) {
        Plan *p = matched[i];
        Cell *c = &extension.slots[i];
        begin_cell(im, m, c, p->resource.id);
        register_record(im, m, c->bytes, p->resource.data, c->id, p->pos);
        ++restores;
    }
}

static int phase_bind(lua_State *L) {
    unsigned char *m = object_argument(L, 1), *im = game_image();
    if (!hooks_ready) return fail(L, "Expansion hooks not installed");
    if (!im || !m || !pointer_at(m, OWNING_COMMUNITY) ||
        uint_at(m, HOME_RECORD_COUNT) > HOME_RECORD_CAPACITY ||
        !start_bank(im, m) || !bank_ok(m)) return fail(L, "Cannot bind facility bank");
    /* The engine reuses its manager when relocating within one map.
       Only release records after all old IDs have left both live tables. */
    if (extension.owner == m) {
        unsigned linked = 0, active_cells = 0;
        HasRecord has = (HasRecord)(im + 0x46a370);
        for (unsigned i = 0; i < extension.used; ++i) {
            Cell *c = &extension.slots[i];
            if (c->before != SENTINEL || c->after != SENTINEL)
                return fail(L, "Changed relocation guard");
            if (pointer_at(c->bytes, 0) == unused_slot) continue;
            ++active_cells;
            if (has(m, c->id)) { ++linked; continue; }
            for (unsigned j = 1; j <= SHARED_CAPACITY; ++j)
                if (pointer_at(m, OFF_FACILITY_DEFS + 8 * j) &&
                    !memcmp(m + OFF_SLOT_IDS + 8 * j, &c->id, 8))
                    return fail(L, "Old base is still unloading");
        }
        if (linked != active_cells && linked) return fail(L, "Partial base transition");
        if (!linked && active_cells) {
            reset_extension_for_manager(im, m);
            ensure_records(m);
        }
    }
    if (!bank_ok(m)) return fail(L, "Invalid bank after relocation");
    lua_pushboolean(L, 1);
    return 1;
}

static int active(unsigned char *m, Cell *c) {
    return uint_at(m, HOME_RECORD_COUNT) == HOME_RECORD_CAPACITY &&
           pointer_at(c->bytes, 0) != unused_slot &&
           ((HasRecord)(game_image() + 0x46a370))(m, c->id);
}

static void expanded_walk(unsigned char *m, SlotVisitor *v) {
    ensure_records(m);
    walk(m, v);
    unsigned n = extra_count(m);
    for (unsigned i = 0; i < n; i++) {
        Cell *c = &extension.slots[i];
        if (active(m, c)) { ++visits; v->visit(v->arg, c->bytes); }
    }
}

static unsigned char *expanded_label(unsigned char *m, GameString *key) {
    unsigned char *match = NULL;
    for (unsigned i = 0; i < extra_count(m); i++) {
        Cell *c = &extension.slots[i];
        if (!active(m, c)) continue;
        GameString label;
        memcpy(&label, pointer_at(c->bytes, 0) + 16, sizeof label);
        if (key->data && key->count == label.count && key->count > 0 && key->count <= 48 &&
            !memcmp(key->data, label.data, key->count * sizeof(wchar_t))) {
            match = c->bytes;
            break;
        }
    }
    /* The original takes ownership of the incoming string. */
    unsigned char *found = by_label(m, key);
    return found ? found : match;
}

static int phase_plan(lua_State *L) {
    unsigned char *settings = object_argument(L, 1);
    int donor = (int)luaL_checkinteger(L, 2);
    uint64_t id = name_argument(L, 3), anchor = name_argument(L, 4);
    size_t len;
    const char *menu = luaL_checklstring(L, 12, &len);
    unsigned size = (unsigned)luaL_checkinteger(L, 13), shelter = (unsigned)luaL_checkinteger(L, 14);
    float points[6], q[4];
    if (!hooks_ready) return fail(L, "Expansion hooks not installed");
    if (!game_image() || !settings || !id || !anchor || id == anchor || plan_count >= 64 * EXTRA_HOME ||
        uint_at(settings, BASE_SLOT_RESOURCES + 8) != HOME_RECORD_CAPACITY || donor < 1 || donor > HOME_RECORD_CAPACITY ||
        len < 4 || len >= 48 || size > 1 || shelter > 1 ||
        !coordinates(L, 5, points) || rotation(L, 11, q) != 1) return fail(L, "Invalid plan");
    unsigned char *rows = pointer_at(settings, BASE_SLOT_RESOURCES);
    if (!rows || memcmp(rows + (HOME_RECORD_CAPACITY - 1) * SLOT_RESOURCE_SIZE + 8, &anchor, 8))
        return fail(L, "Bad anchor");
    unsigned char *row = rows + (donor - 1) * SLOT_RESOURCE_SIZE;
    if (row[0] || uint_at(row, 0x80) || uint_at(row, 0x90)) return fail(L, "Bad template");
    unsigned siblings = 0;
    Plan *p = NULL;
    for (unsigned i = 0; i < plan_count; i++) {
        if (plans[i].resource.id == id) {
            for (unsigned j = 0; j < extension.used; ++j)
                if (pointer_at(extension.slots[j].bytes, 0) == plans[i].resource.data)
                    return fail(L, "Slot template still in use");
            p = &plans[i];
            break;
        }
        if (plans[i].anchor == anchor) ++siblings;
    }
    if (!p) {
        if (siblings >= EXTRA_HOME) return fail(L, "Plan full");
        p = &plans[plan_count++];
    }
    memset(p, 0, sizeof *p);
    RuntimeResource *r = &p->resource;
    memcpy(r->data, row, SLOT_RESOURCE_SIZE);
    r->data[RESOURCE_SIZE_TYPE] = size;
    r->data[RESOURCE_SHELTER_TYPE] = shelter;
    memcpy(r->data + 8, &id, 8);
    for (size_t i = 0; i < len; i++) r->menu_name[i] = (unsigned char)menu[i];
    GameString label = { r->menu_name, (uint32_t)len + 1, (uint32_t)len + 1 };
    memcpy(r->data + 16, &label, sizeof label);
    memcpy(r->data + 0x40, q, 16);
    memcpy(r->data + 0x50, points, 12);
    memcpy(p->pos, points + 3, 12);
    p->anchor = anchor;
    r->id = id;
    lua_pushboolean(L, 1);
    return 1;
}

static int phase_clear_plans(lua_State *L) {
    (void)L;
    if (extension.owner || bank.owner) return fail(L, "Cannot clear plans while manager is active");
    memset(plans, 0, sizeof plans);
    plan_count = 0;
    lua_pushboolean(L, 1);
    return 1;
}

static int phase_ready(lua_State *L) {
    lua_pushboolean(L, hooks_ready != 0 && bank.error != 5);
    lua_pushinteger(L, bank.error);
    return 2;
}

/* Steam 16535856 (Phase7). The three native callers immediately use the returned
   index. Reject at their entry, before resolving actions or mutating rows.
   A direct, foreign call to the leaf gets the unassigned sentinel only.
   Zero forced process exits; zero infinite loops on full pool. */
typedef unsigned char (*OutpostCall)(unsigned char *, const void *);
static OutpostCall original_can, original_claim;
static unsigned denied_can, denied_claim, accepted, refused[4];
typedef unsigned char *Ptr;
static unsigned (*allocate_native)(Ptr, Ptr);
static void (*put_native)(Ptr, Ptr, Ptr, unsigned char);
static void (*restore_native)(Ptr, Ptr, Ptr);
static void (*build_native)(Ptr, Ptr);

static int room(Ptr m, unsigned source) {
    if (m && (!bank.owner || bank.owner == m) &&
        (!bank.owner || !bank.error) && bank.error != 5 &&
        occupied_count(m) < (is_bank_owner(m) ? SHARED_CAPACITY : 31)) return 1;
    ++refused[source];
    return 0;
}

static void guarded_put(Ptr def, Ptr m, Ptr rec, unsigned char state) {
    if (room(m, 0)) put_native(def, m, rec, state);
}

static void guarded_restore(Ptr m, Ptr rec, Ptr saved) {
    if (room(m, 1)) restore_native(m, rec, saved);
}

static void guarded_build(Ptr task, Ptr args) {
    if (room(pointer_at(args, 0), 2)) build_native(task, args);
}

static unsigned allocate_last(Ptr m, Ptr record) {
    if (!room(m, 3)) return 0;
    if (is_bank_owner(m)) {
        /* Native search starts at 1 + (cursor - 1) % 31. Select the first
           ordinary free position in 1..31 before crossing into 32..SHARED_CAPACITY. */
        unsigned start = (uint_at(m, 0x225a0) - 1) % 31;
        for (unsigned i = 0; i < 31; i++) {
            unsigned next = 1 + (start + i) % 31;
            if (!pointer_at(m, OFF_FACILITY_DEFS + 8 * next)) {
                memcpy(m + 0x225a0, &next, sizeof next);
                break;
            }
        }
    }
    return allocate_native(m, record);
}

static int claim_room(unsigned char *m) {
    if (!m || bank.error || (bank.owner && !bank_ok(m))) return 0;
    unsigned cap = is_bank_owner(m) ? SHARED_CAPACITY - SHARED_RESERVE : 31;
    return total_demand(m) < cap;
}

static unsigned char can_outpost(unsigned char *m, const void *g) {
    if (!claim_room(m)) { ++denied_can; return 0; }
    return original_can(m, g);
}

static unsigned char try_outpost(unsigned char *m, const void *g) {
    if (!claim_room(m)) { ++denied_claim; return 0; }
    unsigned char result = original_claim(m, g);
    accepted += result != 0;
    return result;
}

static int outpost_metrics(lua_State *L) {
    lua_pushinteger(L, denied_can);
    lua_pushinteger(L, denied_claim);
    lua_pushinteger(L, accepted);
    return 3;
}

/* Read-only diagnostic counters for runtime telemetry and verification. */
static int bank_diag(lua_State *L) {
    unsigned char *m = lua_isnoneornil(L, 1) ? NULL : object_argument(L, 1);
    lua_pushboolean(L, m && is_bank_owner(m) && bank_ok(m));
    lua_pushinteger(L, bank.error);
    lua_pushinteger(L, bank.migrations);
    lua_pushinteger(L, bank.releases);
    lua_pushinteger(L, refused[0]);
    lua_pushinteger(L, refused[1]);
    lua_pushinteger(L, refused[2]);
    lua_pushinteger(L, refused[3]);
    lua_pushinteger(L, denied_can);
    lua_pushinteger(L, denied_claim);
    lua_pushinteger(L, accepted);
    return 11;
}

static int install_outposts(unsigned char *im) {
    return !memcmp(im + 0x45eb90, "\x40\x57\x41\x56\x48\x83\xec\x78", 8) &&
           !memcmp(im + 0x47c830, "\x40\x55\x57\x41\x56\x41\x57\x48", 8) &&
           !memcmp(im + 0x45c3e9, "\x83\xf9\x20", 3) &&
           !memcmp(im + 0x461246, "\x83\xf8\x1f", 3) &&
           constants_ok(im, 0) &&
           !memcmp(im + 0x42fea0, "\x48\x8b\xc4\x4c\x89\x40\x18", 7) &&
           !memcmp(im + 0x45c430, "\x48\x89\x5c\x24\x10", 5) &&
           !memcmp(im + 0x46d810, "\x48\x89\x5c\x24\x18", 5) &&
           MH_CreateHook(im + 0x42fea0, guarded_put, (void **)&put_native) == MH_OK &&
           MH_CreateHook(im + 0x45c430, guarded_restore, (void **)&restore_native) == MH_OK &&
           MH_CreateHook(im + 0x46d810, guarded_build, (void **)&build_native) == MH_OK &&
           MH_CreateHook(im + 0x45c3a0, allocate_last, (void **)&allocate_native) == MH_OK &&
           MH_CreateHook(im + 0x9f17c0, release_bank, (void **)&destroy_columns) == MH_OK &&
           MH_CreateHook(im + 0x45eb90, can_outpost, (void **)&original_can) == MH_OK &&
           MH_CreateHook(im + 0x47c830, try_outpost, (void **)&original_claim) == MH_OK;
}

#include "HomeActions.h"
static int phase_install(lua_State *L) {
    unsigned char *im = game_image();
    if (hooks_ready) { lua_pushboolean(L, 1); return 1; }
    if (!im || walk || !lua_toboolean(L, 1) ||
        memcmp(im + 0x4648ee, "\x39\xb1\x80\x17\x01\x00", 6) ||
        memcmp(im + 0x468c2e, "\x39\xa9\x80\x17\x01\x00", 6) ||
        memcmp(im + 0x46b1b0, "\x40\x55\x53\x56\x57\x41\x55\x41\x57", 9))
        return fail(L, "Unexpected Steam manager");
    HMODULE module;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            (LPCWSTR)&phase_install, &module)) return fail(L, "No module");
    if (MH_Initialize() != MH_OK) return fail(L, "MinHook init failed");
    install_home_action(im);
    if (MH_CreateHook(im + 0x4648d0, expanded_walk, (void **)&walk) != MH_OK ||
        MH_CreateHook(im + 0x468c10, expanded_label, (void **)&by_label) != MH_OK ||
        !install_outposts(im) ||
        MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        walk = NULL;
        by_label = NULL;
        return fail(L, "Cannot initialize expansion");
    }
    hooks_ready = 1;
    lua_pushboolean(L, 1);
    return 1;
}

static int phase_metrics(lua_State *L) {
    lua_pushinteger(L, visits);
    lua_pushinteger(L, restores);
    lua_pushinteger(L, seen);
    lua_pushinteger(L, plannedCalls);
    lua_pushinteger(L, anchored);
    lua_pushinteger(L, managerSize);
    return 6;
}

#undef luaopen_DIYBaseSlots
#include "Viewport.h"

typedef struct { unsigned char *data; int32_t count, max; } Array;
#include "Jobs.h"
#include "Picking.h"
typedef void (*CopyValue)(void *,void *,const void *);
typedef void (*DestroyValue)(void *,void *);
typedef struct {
    Array original;
    unsigned char *object;
    int added;
    uint64_t ids[24];
    wchar_t labels[24][48];
} Registration;
static int slot_labels(lua_State *L){
    unsigned char *base=object_argument(L,1), *prop=object_argument(L,2);
    if(!game_image()||!base||!prop||uint_at(prop,0x50)!=BASE_SLOT_RESOURCES)
        return fail(L,"Unknown settings");
    Array *a=(Array *)(base+BASE_SLOT_RESOURCES);
    if(!a->data||a->count<1||a->count>24||a->max<a->count)
        return fail(L,"Invalid facility count");
    lua_createtable(L,a->count,0);
    for(int i=0;i<a->count;i++){
        GameString label;
        memcpy(&label,a->data+i*SLOT_RESOURCE_SIZE+16,sizeof(label));
        char buf[192]={0};
        if(label.count>1){
            if(!label.data||label.count>label.capacity||label.count>48||
               !WideCharToMultiByte(CP_UTF8,0,label.data,label.count-1,buf,191,NULL,NULL))
                return fail(L,"Unknown slot label");
        }
        lua_pushstring(L,buf);lua_rawseti(L,-2,i+1);
    }
    return 1;
}
static int own_row(Registration *r,unsigned char *row){
    for(int i=0;i<r->added;i++)if(!memcmp(row+8,&r->ids[i],8)){
        GameString s;
        memcpy(&s,row+16,sizeof(s));
        size_t n=wcslen(r->labels[i])+1;
        return s.data&&s.count==n&&s.capacity>=s.count&&!memcmp(s.data,r->labels[i],n*sizeof(wchar_t));
    }
    return 0;
}
static Registration registry[40];

/* Called on the game thread before a campaign loads. FArrayProperty makes its
   own copies including FString, FText and nested arrays. Never hand engine
   ownership of borrowed row memory. Never grow an array under a live manager. */
static int preload(lua_State *L) {
    unsigned char *base=object_argument(L,1), *prop=object_argument(L,2);
    int stock=(int)lua_tointeger(L,3), args=lua_gettop(L)-3;
    if (!game_image() || !base || !prop || uint_at(prop,0x50)!=BASE_SLOT_RESOURCES ||
        stock<1 || stock>24 || args%9 || stock+args/9>24)
        return fail(L,"Unsupported base schema or capacity");
    HMODULE ue=GetModuleHandleW(L"UE4SS.dll");
    CopyValue copy=(CopyValue)GetProcAddress(ue,"?CopyCompleteValue@FProperty@Unreal@RC@@QEBAXPEAXPEBX@Z");
    DestroyValue destroy=(DestroyValue)GetProcAddress(ue,"?DestroyValue@FProperty@Unreal@RC@@QEBAXPEAX@Z");
    if (!copy || !destroy) return fail(L,"Engine property services unavailable");
    Array *a=(Array *)(base+BASE_SLOT_RESOURCES);
    Registration *free_cell=NULL;
    for (int i=0;i<40;i++) {
        Registration *r=&registry[i];
        if (!r->object) {if(!free_cell)free_cell=r;continue;}
        if (r->object!=base) continue;
        if(args) return fail(L,"Release prior campaign first");
        if(a->data!=r->original.data){
            if(!a->data||a->count<1||a->count>24||a->max<a->count)
                return fail(L,"Cannot reconcile changed settings");
            _Alignas(16) unsigned char keep[24][SLOT_RESOURCE_SIZE];
            int n=0;
            for(int k=0;k<a->count;k++){
                unsigned char *row=a->data+k*SLOT_RESOURCE_SIZE;
                if(!own_row(r,row))memcpy(keep[n++],row,SLOT_RESOURCE_SIZE);
            }
            if(!n)return fail(L,"Missing base rows");
            if(n<a->count){
                // Provenance is by ID and menu label, never by array position.
                // Copy live foreign records before freeing the replaced array.
                Array src={keep[0],n,n},dst={0};
                copy(prop,&dst,&src);
                if(!dst.data||dst.count!=n||dst.max<n)return fail(L,"Slot cleanup failed");
                Array old=*a;*a=dst;
                destroy(prop,&old);
            }
            destroy(prop,&r->original);
        }
        memset(r,0,sizeof(*r));
        lua_pushboolean(L,1);
        return 1;
    }
    if (!free_cell || !args || !a->data || a->count!=stock || a->max<stock)
        return fail(L,"Unexpected stock array");
    _Alignas(16) unsigned char scratch[24][SLOT_RESOURCE_SIZE];
    wchar_t labels[24][48];
    memcpy(scratch,a->data,stock*SLOT_RESOURCE_SIZE);
    int n=stock;
    for(int j=4;j<=args+3;j+=9,n++){
        int donor=(int)lua_tointeger(L,j)-1;
        uint64_t id=name_argument(L,j+1);
        size_t len;
        const char *menu=lua_tolstring(L,j+2,&len);
        int size=(int)lua_tointeger(L,j+3), shelter=(int)lua_tointeger(L,j+4);
        if (donor<0 || donor>=stock || !id || !menu || len<4 || len>47 ||
            (unsigned)size>1 || (unsigned)shelter>1 || scratch[donor][0] ||
            uint_at(scratch[donor],0x80) || uint_at(scratch[donor],0x90))
            return fail(L,"Invalid construction template");
        for(int i=0;i<n;i++) if(!memcmp(scratch[i]+8,&id,8))return fail(L,"Duplicate slot");
        unsigned char *row=scratch[n];
        memcpy(row,scratch[donor],SLOT_RESOURCE_SIZE);
        for(size_t k=0;k<len;k++) labels[n][k]=(unsigned char)menu[k];
        labels[n][len]=0;
        GameString label={labels[n],(int)len+1,(int)len+1};
        memcpy(row+8,&id,8);
        memcpy(row+16,&label,sizeof(label));
        row[RESOURCE_SIZE_TYPE]=size;
        row[RESOURCE_SHELTER_TYPE]=shelter;
        float q[4];
        if(rotation(L,j+8,q)!=1)return fail(L,"Invalid orientation");
        memcpy(row+RESOURCE_ROTATION,q,sizeof(q));
        for(int k=0;k<3;k++){
            int ok;
            float p=(float)lua_tonumberx(L,j+5+k,&ok);
            if(!ok || !isfinite(p) || fabsf(p)>100000)return fail(L,"Invalid position");
            memcpy(row+0x50+k*4,&p,sizeof(p));
        }
    }
    Array src={scratch[0],n,n},dst={0};
    copy(prop,&dst,&src);
    if(!dst.data || dst.data==src.data || dst.count!=n || dst.max<n)
        return fail(L,"Engine rejected the new slot array");
    free_cell->object=base;
    free_cell->original=*a;
    free_cell->added=n-stock;
    for(int i=stock;i<n;i++){
        memcpy(&free_cell->ids[i-stock],scratch[i]+8,8);
        wcscpy(free_cell->labels[i-stock],labels[i]);
    }
    *a=dst;
    lua_pushboolean(L,1);
    return 1;
}

static int ask_legacy(lua_State *L){
    HWND owner=GetActiveWindow();
    DWORD pid=0;
    if (!owner || !GetWindowThreadProcessId(owner,&pid) || pid!=GetCurrentProcessId())
        return fail(L,"No game window for migration choice");
    int answer=MessageBoxW(owner,
        lua_toboolean(L,1)?
        L"Community unknown. Use your old base layout for this session?\n\n"
        L"Yes loads the old layout. No keeps the default layout.\n"
        L"DIY Base will not save changes until your community is identified. Choose Yes if existing facilities depend on old slots.":
        L"无法确认社区身份。要在本次游戏中继承旧版基地布局吗？\n\n"
        L"选择“是”会加载旧布局。选择“否”将保留原版布局。\n"
        L"在确认社区身份之前，DIY Base 不会写入布局。若已有设施依赖旧栏位，建议选择“是”。",
        L"DIY Base 4.0.0", MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON1);
    if(answer!=IDYES && answer!=IDNO)return fail(L,"Migration prompt unavailable");
    lua_pushboolean(L,answer==IDYES);
    return 1;
}

// Sample only the jump button while the local player is near custom
// climbable scenery. Never capture the event or replace normal jumps.
static int climb_key(lua_State *L){
    HWND h=GetForegroundWindow();
    DWORD pid=0;
    if (!h || GetWindowThreadProcessId(h,&pid)!=GetCurrentThreadId() || pid!=GetCurrentProcessId())return 0;
    lua_pushboolean(L,(GetKeyState(VK_SPACE)&0x8000)!=0);
    return 1;
}
#include "Page.h"
#include "FacilityActions.h"
#include "Production.h"
#include "WorkClock.h"
/* Each manager record owns a separate definition cell, including two
   instances of the same building. Never touch the class default object.
   Revalidate the record ID, unique index, class and expected pointer when
   both attaching and releasing. Keep foreign changes in place. */
/* The community retains definitions when the player leaves the streaming
   radius. Return identity only; Lua resolves the actual reflected class. */
/* The normal action enumerator uses this per-facility TArray of
   installed mod defaults. A prefab's ModInstallRecords can be empty
   even when an installed mod has usable actions. Read only, no caching. */
static int slot_has_mod(lua_State *L){
    unsigned char *m=object_argument(L,1),*mod=object_argument(L,3);
    unsigned slot=(unsigned)luaL_checkinteger(L,2);
    if(!m||!slot||!mod||!action_layout_supported(game_image())||!(uint_at(mod,8)&16))return 0;
    unsigned n=uint_at(m,HOME_RECORD_COUNT);
    if(n>HOME_RECORD_CAPACITY)return 0;
    for(unsigned i=0;i<n+extra_count(m);i++){
        unsigned char *rec=record_at(m,i),*res=pointer_at(rec,0);
        if(!res||res==unused_slot||uint_at(res,8)!=slot)continue;
        unsigned idx=uint_at(rec,RECORD_FACILITY);
        int ext=is_bank_owner(m);
        if(!idx||idx>=(ext?TABLE_ROWS:32))return 0;
        Array items;
        memcpy(&items,m+(ext?OFF_COL_1F120:0x1f120)+idx*16,sizeof items);
        if(items.count<0||items.max<items.count||items.max>256||(items.count&&!items.data))return 0;
        for(int j=0;j<items.count;j++){
            if(pointer_at(items.data,j*8)==mod){lua_pushboolean(L,1);return 1;}
        }
        lua_pushboolean(L,0);
        return 1;
    }
    return 0;
}
static int slot_class(lua_State *L){
    unsigned char *m=object_argument(L,1);
    unsigned slot=(unsigned)luaL_checkinteger(L,2);
    if(!m||!slot||!action_layout_supported(game_image()))return 0;
    unsigned n=uint_at(m,HOME_RECORD_COUNT);
    if(n>HOME_RECORD_CAPACITY)return 0;
    for(unsigned i=0;i<n+extra_count(m);i++){
        unsigned char *rec=record_at(m,i),*res=pointer_at(rec,0);
        if(!res||res==unused_slot||uint_at(res,8)!=slot)continue;
        unsigned idx=uint_at(rec,RECORD_FACILITY);
        unsigned _cap=is_bank_owner(m)?TABLE_ROWS:32;
        unsigned _defs=is_bank_owner(m)?OFF_FACILITY_DEFS:0x1e580;
        if(!idx||idx>=_cap)return 0;
        unsigned char *def=pointer_at(m,_defs+idx*8);
        unsigned char *cls=def?pointer_at(def,16):NULL;
        if(!cls)return 0;
        uint64_t id;
        memcpy(&id,res+8,sizeof(id));
        lua_pushinteger(L,uint_at(cls,24));
        lua_pushinteger(L,(lua_Integer)(uintptr_t)cls);
        lua_pushinteger(L,(lua_Integer)id);
        return 3;
    }
    return 0;
}
static int slot_instance(lua_State *L){
    unsigned char *m=object_argument(L,1), *from=object_argument(L,3), *to=object_argument(L,4);
    uint64_t id=(uint64_t)lua_tointeger(L,2);
    if(!action_layout_supported(game_image())||!m||!from||!to||from==to||pointer_at(from,16)!=pointer_at(to,16))
        return fail(L,"Invalid facility pair");
    int attaching=lua_gettop(L)==5;
    if(attaching && lua_isnil(L,5)){
        if(!id)return fail(L,"Missing remote slot");
    }else if(attaching){
        unsigned char *actor=object_argument(L,5);
        if(!actor||pointer_at(actor,ACTOR_FACILITY_MANAGER)!=m)return fail(L,"Wrong manager");
        memcpy(&id,actor+ACTOR_SLOT_ID,sizeof(id));
    }else if(lua_gettop(L)!=4)return fail(L,"Invalid facility arguments");
    if(!id)return fail(L,"Invalid slot ID");
    if(!attaching)restore_action_definitions(m,from,to);
    unsigned count=uint_at(m,HOME_RECORD_COUNT);
    if(count>HOME_RECORD_CAPACITY)return fail(L,"Invalid manager");
    for(unsigned i=0;i<count+extra_count(m);i++){
        unsigned char *rec=record_at(m,i);
        unsigned char *res=pointer_at(rec,0);
        if(!res||res==unused_slot||memcmp(res+8,&id,8))continue;
        unsigned index=uint_at(rec,RECORD_FACILITY);
        unsigned _cap=is_bank_owner(m)?TABLE_ROWS:32;
        unsigned _defs=is_bank_owner(m)?OFF_FACILITY_DEFS:0x1e580;
        if(!index||index>=_cap||
           pointer_at(m,_defs+index*8)!=from)return fail(L,"Facility changed");
        if(attaching)for(unsigned j=0;j<count+extra_count(m);j++)
            if(i!=j && uint_at(record_at(m,j),RECORD_FACILITY)==index)
                return fail(L,"Shared facility index");
        memcpy(m+_defs+index*8,&to,sizeof(to));
        lua_pushinteger(L,(lua_Integer)id);
        return 1;
    }
    return fail(L,"Unknown facility");
}
/* Parking is a permanent, actionless built-in. A newly registered empty
   record can refer to its local home's existing definition. Never allocate
   a facility index, replace a definition, or change a foreign slot. */
static unsigned char *parking_record(unsigned char *m, unsigned char *a){
    if(!a || pointer_at(a,ACTOR_FACILITY_MANAGER)!=m)return NULL;
    unsigned count=uint_at(m,HOME_RECORD_COUNT);
    if(count>HOME_RECORD_CAPACITY)return NULL;
    for(unsigned i=0;i<count+extra_count(m);i++){
        unsigned char *rec=record_at(m,i);
        unsigned char *res=pointer_at(rec,0);
        if(!res || res==unused_slot || memcmp(res+8,a+ACTOR_SLOT_ID,8))continue;
        GameString name;
        memcpy(&name,res+16,sizeof(name));
        if(!name.data || name.count<22 || name.count>48 || name.count>name.capacity ||
            _wcsnicmp(name.data,L"btn_facility_parking",20))return NULL;
        return rec;
    }
    return NULL;
}
static int parking_slot(lua_State *L){
    unsigned char *m=object_argument(L,1),*a=object_argument(L,2),*stock=object_argument(L,3),*def=object_argument(L,4);
    if(!action_layout_supported(game_image()) || !m || !def)return fail(L,"Unsupported manager");
    unsigned char *rec=parking_record(m,a),*orig=parking_record(m,stock);
    if(!rec || !orig)return fail(L,"Parking record unavailable");
    unsigned src=uint_at(orig,RECORD_FACILITY),idx=uint_at(rec,RECORD_FACILITY);
    unsigned _cap=is_bank_owner(m)?TABLE_ROWS:32;
    unsigned _defs=is_bank_owner(m)?OFF_FACILITY_DEFS:0x1e580;
    if(!src || src>=_cap || pointer_at(m,_defs+src*8)!=def ||
       idx>=_cap || (idx && pointer_at(m,_defs+idx*8)!=def))
        return fail(L,"Parking definition changed");
    unsigned next=idx?idx:src;
    if(rec!=orig){
        uint64_t id=name_argument(L,8);
        if(!id || memcmp(a+ACTOR_SLOT_ID,&id,8))return fail(L,"Unexpected parking ID");
        if(lua_toboolean(L,9))next=0;
    }
    float pos[3],old[3];
    memcpy(old,rec+RECORD_POSITION,sizeof(old));
    for(int i=0;i<3;i++){
        int ok;
        pos[i]=(float)lua_tonumberx(L,5+i,&ok);
        if(!ok || !isfinite(pos[i]))return fail(L,"Invalid parking position");
    }
    memcpy(rec+RECORD_POSITION,pos,sizeof(pos));
    memcpy(rec+RECORD_FACILITY,&next,sizeof(next));
    lua_pushboolean(L,1);
    for(int i=0;i<3;i++)lua_pushnumber(L,old[i]);
    lua_pushboolean(L,!idx);
    return 5;
}

static int storage_address(lua_State *L) {
    unsigned char *enc=object_argument(L,1), *storage=NULL;
    SIZE_T n=0;
    if (!enc || !action_layout_supported(game_image()) ||
        !ReadProcessMemory(GetCurrentProcess(),enc+0x288,&storage,sizeof storage,&n) ||
        n!=sizeof storage || !storage) return 0;
    lua_pushinteger(L,(lua_Integer)(uintptr_t)storage);
    return 1;
}
__declspec(dllexport) int luaopen_DIYBaseSlots(lua_State *L){
    open_existing_bindings(L);
    lua_pushcfunction(L,bind_home_area);lua_setfield(L,-2,"homeArea");
    lua_pushcfunction(L, phase_install); lua_setfield(L, -2, "phaseInstall");
    lua_pushcfunction(L, phase_ready); lua_setfield(L, -2, "phaseReady");
    lua_pushcfunction(L, phase_plan); lua_setfield(L, -2, "phasePlan");
    lua_pushcfunction(L, phase_clear_plans); lua_setfield(L, -2, "phaseClearPlans");
    lua_pushcfunction(L, phase_metrics); lua_setfield(L, -2, "phaseMetrics");
    lua_pushcfunction(L, phase_action); lua_setfield(L, -2, "phaseAction");
    lua_pushcfunction(L, outpost_metrics); lua_setfield(L, -2, "outpostMetrics");
    lua_pushcfunction(L, bank_status); lua_setfield(L, -2, "bankStatus");
    lua_pushcfunction(L, bank_diag); lua_setfield(L, -2, "bankDiag");
    lua_pushcfunction(L, pool_slot); lua_setfield(L, -2, "poolSlot");
    lua_pushcfunction(L, phase_bind); lua_setfield(L, -2, "phaseBind");
    lua_pushcfunction(L, phase_status); lua_setfield(L, -2, "phaseStatus");
    lua_pushcfunction(L, capacity_breakdown); lua_setfield(L, -2, "capacityBreakdown");
    lua_pushcfunction(L, phase_config); lua_setfield(L, -2, "phaseConfig");
    lua_pushcfunction(L,storage_address);lua_setfield(L,-2,"storageAddress");lua_pushcfunction(L,slot_has_mod);lua_setfield(L,-2,"slotHasMod");
    lua_pushcfunction(L,slot_class);lua_setfield(L,-2,"slotClass");
    lua_pushcfunction(L,work_clock);lua_setfield(L,-2,"workClock");
    lua_pushcfunction(L,production);lua_setfield(L,-2,"production");
    lua_pushcfunction(L,art_token);lua_setfield(L,-2,"artToken");
    lua_pushcfunction(L,auto_key);lua_setfield(L,-2,"autoKey");
    lua_pushcfunction(L,parking_slot);lua_setfield(L,-2,"parkingSlot");
    lua_pushcfunction(L,slot_instance);lua_setfield(L,-2,"slotInstanceWithActions");
    lua_pushcfunction(L,movie_digest);lua_setfield(L,-2,"movieDigest");
    lua_pushcfunction(L,page_source);
    lua_setfield(L,-2,"pageSource");
    lua_pushcfunction(L,climb_key);
    lua_setfield(L,-2,"climbKey");
    lua_pushcfunction(L,pick_boxes);
    lua_setfield(L,-2,"pickBoxes");
    lua_pushcfunction(L,jobs);
    lua_setfield(L,-2,"jobs");
    lua_pushcfunction(L,slot_labels);lua_setfield(L,-2,"slotLabels");
    lua_pushcfunction(L,preload);
    lua_setfield(L,-2,"preload");
    lua_pushcfunction(L,studio);
    lua_setfield(L,-2,"studio");
    lua_pushcfunction(L,viewport);
    lua_setfield(L,-2,"viewport");
    lua_pushcfunction(L,ask_legacy);
    lua_setfield(L,-2,"ask_legacy");
    return 1;
}
