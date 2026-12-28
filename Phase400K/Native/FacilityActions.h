#pragma once
#include <stdint.h>
#include <string.h>

/* Steam 38.2 build 16535856. The manager ticks 32 action contexts, including
   facilities outside the 24 editable home records. The completion handler
   reads the saved definition, not the manager's current slot definition. */
enum { ACTION_CONTEXTS_NATIVE=0x1ff20, ACTION_CONTEXTS_EXT=0x25a00, ACTION_STRIDE=0xb0, ACTION_COUNT_NATIVE=32, ACTION_COUNT_EXT=41, ACTION_CONTEXTS=0x25a00, ACTION_COUNT=41 };
_Static_assert(sizeof(void *)==8, "Steam Win64 required");

static int action_layout_supported(const unsigned char *image) {
    /* Check the tick loop's stride, offset and bound, and the definition load. */
    int ext = !memcmp(image+0x474278,"\x48\x69\xd0\xb0\x00\x00\x00\x48\x81\xc2\x00\x5a\x02\x00",14) &&
              !memcmp(image+0x4742ab,"\x41\x83\xfe\x29",4);
    int nat = !memcmp(image+0x474278,"\x48\x69\xd0\xb0\x00\x00\x00\x48\x81\xc2\x20\xff\x01\x00",14) &&
              !memcmp(image+0x4742ab,"\x41\x83\xfe\x20",4);
    return image && (ext || nat) && !memcmp(image+0x43f6df,"\x48\x8b\x56\x08",4);
}

/* Called on the game thread before dropping the host's strong reference.
   Only this panel can have handed out 'instance'. Repair exact matches even
   after a slot was removed/replaced. Never overwrite another mod's definition,
   the selected action, progress, costs or escrow. */
static unsigned restore_action_definitions(unsigned char *manager,
        unsigned char *instance, unsigned char *original) {
    unsigned restored=0;
    unsigned _ac = is_bank_owner(manager) ? ACTION_COUNT_EXT : ACTION_COUNT_NATIVE;
    unsigned _ctx = is_bank_owner(manager) ? ACTION_CONTEXTS_EXT : ACTION_CONTEXTS_NATIVE;
    for (unsigned i=0; i<_ac; ++i) {
        unsigned char *ctx=manager+_ctx+i*ACTION_STRIDE;
        unsigned char *owner, *definition;
        memcpy(&definition,ctx+8,sizeof(definition));
        if (definition!=instance) continue;
        memcpy(&owner,ctx,sizeof(owner));
        if (owner!=manager) continue;
        memcpy(ctx+8,&original,sizeof(original));
        ++restored;
    }
    return restored;
}
