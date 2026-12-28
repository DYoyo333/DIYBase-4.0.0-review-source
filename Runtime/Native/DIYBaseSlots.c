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
    FACILITY_DEFINITIONS = 0x1e580,
    FACILITY_DEFINITION_CAPACITY = 96,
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

static unsigned char *empty_record(unsigned char *manager, uint64_t id) {
    uint32_t count = uint_at(manager, HOME_RECORD_COUNT);
    if (count > HOME_RECORD_CAPACITY) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        unsigned char *record = manager + HOME_RECORDS + i * SLOT_RECORD_SIZE;
        const unsigned char *source = pointer_at(record, 0);
        if (!source || source == unused_slot) continue;
        uint64_t name;
        memcpy(&name, source + 8, sizeof(name));
        if (name != id) continue;
        uint32_t facility = uint_at(record, RECORD_FACILITY);
        if (!source[0] && !uint_at(source, 0x80) && !uint_at(source, 0x90) &&
                facility < FACILITY_DEFINITION_CAPACITY && !pointer_at(manager, FACILITY_DEFINITIONS + facility * 8))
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
    if (cell == HOME_RECORD_CAPACITY) return fail(lua, "The active base has no free facility record");
    unsigned char *record = manager + HOME_RECORDS + cell * SLOT_RECORD_SIZE;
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
    register_record(image, manager, record, resource->data, id, points + 3);
    if (cell == count) {
        ++count;
        memcpy(manager + HOME_RECORD_COUNT, &count, sizeof(count));
    }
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

    for (uint32_t index = 0; index < count; ++index) {
        const unsigned char *record = manager + HOME_RECORDS + index * SLOT_RECORD_SIZE;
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
