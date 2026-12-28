/* Steam 38.2 (Build 16535856) single-player manager table bank (Phase7).
   The original in-object table remains owner until migration succeeds.
   Supports TABLE_ROWS = SHARED_CAPACITY + 1 inside the existing 0x30000
   FMalloc block without growing engine allocations. */
typedef struct { unsigned from, stride, to; } Field;
typedef struct { unsigned rva, before, after, width; } Change;
#include "Layout.h"
#define NCOLUMNS (sizeof columns / sizeof *columns)
#define NCHANGES (sizeof constants / sizeof *constants)
enum { OLD = 0x1e280, OLD_BYTES = 0x4320 };
_Static_assert(EXTRA_ROWS >= 1 && EXTRA_ROWS <= 32, "extra rows must fit in one native block");
_Static_assert(BANK_LAST <= 0x30000, "relocated tables must fit in FMalloc block");

static struct {
    unsigned char *owner;
    unsigned char *failed_manager;
    size_t capacity;
    int error;
    unsigned initial;
    unsigned migrations;
    unsigned releases;
    _Alignas(16) unsigned char frozen[OLD_BYTES];
    _Alignas(16) unsigned char extra[0x4330];
} bank;

static void (*destroy_columns)(unsigned char *);
static void reset_extension_for_manager(unsigned char *im, unsigned char *m);

static int is_bank_owner(unsigned char *m) {
    return m && bank.owner == m;
}

static int allocation_ok(unsigned char *m) {
    HMODULE ue = GetModuleHandleW(L"UE4SS.dll");
    if (!ue || !m || ((uintptr_t)m & 0xffff)) return 0;
    int (*size)(void *) = (void *)GetProcAddress(ue, "?GetStructureSize@UStruct@Unreal@RC@@QEBAHXZ");
    void ***gm = (void *)GetProcAddress(ue, "?GMalloc@Unreal@RC@@3PEAPEAVFMalloc@12@EA");
    unsigned char (*get)(void *, void *, size_t *) =
        (void *)GetProcAddress(ue, "?GetAllocationSize@FMalloc@Unreal@RC@@QEAA_NPEAXAEA_K@Z");
    if (!size || size(pointer_at(m, 16)) != 0x228e0 || !gm || !*gm || !**gm || !get ||
        !get(**gm, m, &bank.capacity) || bank.capacity != 0x30000) return 0;
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(m + 0x22ff0, &info, sizeof info) && info.State == MEM_COMMIT &&
           info.Protect == PAGE_READWRITE &&
           (uintptr_t)info.BaseAddress + info.RegionSize >= (uintptr_t)m + BANK_LAST;
}

static int constants_ok(unsigned char *im, int migrated) {
    if (!im) return 0;
    for (unsigned i = 0; i < NCHANGES; i++) {
        const Change *c = constants + i;
        if (memcmp(im + c->rva, migrated ? &c->after : &c->before, c->width)) return 0;
    }
    return 1;
}

/* Only the audited facility offset/count literals of this game's .text,
   on the game thread before the first extended enumeration. No disk patch. */
static int select_layout(unsigned char *im, int use_bank) {
    if (!constants_ok(im, !use_bank)) return 0;
    DWORD old, unused;
    unsigned char *a = im + 0x454000;
    const size_t len = 0x30000;
    if (!VirtualProtect(a, len, PAGE_EXECUTE_READWRITE, &old)) return 0;
    for (unsigned i = 0; i < NCHANGES; i++) {
        const Change *c = constants + i;
        memcpy(im + c->rva, use_bank ? &c->after : &c->before, c->width);
    }
    VirtualProtect(a, len, old, &unused);
    FlushInstructionCache(GetCurrentProcess(), a, len);
    return 1;
}

static int bank_ok(unsigned char *m) {
    if (!m || m != bank.owner || bank.error || memcmp(bank.frozen, m + OLD, OLD_BYTES)) return 0;
    for (unsigned i = 0; i < NCOLUMNS; i++) {
        const Field *f = columns + i;
        for (unsigned j = 0; j < 16; j++)
            if (m[f->to - 16 + j] != 0xa5 || m[f->to + TABLE_ROWS * f->stride + j] != 0xa5)
                return 0;
    }
    return constants_ok(game_image(), 1);
}

static int start_bank(unsigned char *im, unsigned char *m) {
    if (bank.owner) return m == bank.owner;
    if (bank.error) return 0;
    if (!im || !allocation_ok(m)) { bank.error = 1; bank.failed_manager = m; return 0; }
    if (!constants_ok(im, 0)) { bank.error = 2; bank.failed_manager = m; return 0; }
    /* Use the native 32-row empty-array constructor for all non-trivial fields.
       Ownership of rows 0..(EXTRA_ROWS-1) transfers to rows 32..(TABLE_ROWS-1). */
    memset(bank.extra, 0, sizeof bank.extra);
    ((ResetRecord)(im + 0x9de380))(bank.extra);
    memcpy(bank.frozen, m + OLD, OLD_BYTES);
    bank.initial = occupied_count(m);
    for (unsigned i = 0; i < NCOLUMNS; i++) {
        const Field *f = columns + i;
        unsigned orig_bytes = 32 * f->stride;
        unsigned extra_bytes = EXTRA_ROWS * f->stride;
        memset(m + f->to - 16, 0xa5, 16);
        memcpy(m + f->to, m + f->from, orig_bytes);
        memcpy(m + f->to + orig_bytes, bank.extra + (f->from - OLD), extra_bytes);
        memset(m + f->to + orig_bytes + extra_bytes, 0xa5, 16);
    }
    if (!select_layout(im, 1)) {
        /* Clean rollback: clear written tail region and destroy temporary block. */
        memset(m + 0x22ff0, 0, BANK_LAST - 0x22ff0);
        destroy_columns(bank.extra);
        memset(bank.extra, 0, sizeof bank.extra);
        bank.error = 3;
        bank.failed_manager = m;
        return 0;
    }
    bank.owner = m;
    ++bank.migrations;
    return 1;
}

static void release_bank(unsigned char *old) {
    unsigned char *m = bank.owner;
    if (m && m + OLD == old) {
        unsigned char *im = game_image();
        int restored = im && select_layout(im, 0);
        for (unsigned i = 0; i < NCOLUMNS; i++) {
            const Field *f = columns + i;
            unsigned orig_bytes = 32 * f->stride;
            unsigned extra_bytes = EXTRA_ROWS * f->stride;
            memcpy(m + f->from, m + f->to, orig_bytes);
            memcpy(bank.extra + (f->from - OLD), m + f->to + orig_bytes, extra_bytes);
        }
        if (im) reset_extension_for_manager(im, m);
        bank.owner = NULL;
        bank.failed_manager = NULL;
        bank.error = restored ? 0 : 5;
        ++bank.releases;
        destroy_columns(bank.extra);
        memset(bank.extra, 0, sizeof bank.extra);
    }
    if (bank.failed_manager && bank.failed_manager + OLD == old && !bank.owner) {
        bank.failed_manager = NULL;
        if (bank.error != 5) bank.error = 0;
    }
    destroy_columns(old);
}

static int bank_status(lua_State *L) {
    unsigned char *m = object_argument(L, 1);
    if (!game_image() || !m || !bank_ok(m))
        return fail(L, "Incomplete migration or changed table guards");
    lua_pushinteger(L, bank.capacity);
    lua_pushinteger(L, NCOLUMNS);
    lua_pushinteger(L, NCHANGES);
    lua_pushinteger(L, bank.initial);
    lua_pushinteger(L, uint_at(m, 0x225a0));
    lua_pushinteger(L, bank.migrations);
    lua_pushinteger(L, bank.releases);
    return 7;
}

static int pool_slot(lua_State *L) {
    unsigned char *m = object_argument(L, 1);
    uint64_t id = name_argument(L, 2);
    if (!id || !m) return fail(L, "Invalid manager or slot ID");
    int migrated = is_bank_owner(m);
    if (migrated && !bank_ok(m)) return fail(L, "Unhandled bank");
    unsigned limit = migrated ? SHARED_CAPACITY : 31;
    unsigned slot_ids = migrated ? OFF_SLOT_IDS : 0x1e480;
    unsigned defs = migrated ? OFF_FACILITY_DEFS : 0x1e580;
    unsigned states = migrated ? OFF_FACILITY_STATES : 0x1e680;
    unsigned actions = migrated ? OFF_CURRENT_ACTIONS : 0x1e280;
    for (unsigned i = 1; i <= limit; i++) {
        if (!memcmp(m + slot_ids + i * 8, &id, 8) &&
            pointer_at(m, defs + i * 8)) {
            lua_pushinteger(L, i);
            lua_pushinteger(L, m[states + i]);
            lua_pushboolean(L, pointer_at(m, actions + 8 * i) != NULL);
            return 3;
        }
    }
    lua_pushinteger(L, 0);
    return 1;
}

static int phase_config(lua_State *L) {
    lua_pushinteger(L, INLINE_HOME);
    lua_pushinteger(L, EXTRA_HOME);
    lua_pushinteger(L, HOME_CAPACITY);
    lua_pushinteger(L, SHARED_CAPACITY);
    lua_pushinteger(L, SHARED_RESERVE);
    lua_pushinteger(L, TABLE_ROWS);
    lua_pushinteger(L, NCOLUMNS);
    lua_pushinteger(L, NCHANGES);
    return 8;
}
