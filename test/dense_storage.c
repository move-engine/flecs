/* From the Flecs root, with a default Debug static library in build/:
 * cc -std=c11 -Iinclude -Isrc -Dflecs_STATIC test/dense_storage.c \
 *     build/libflecs_static.a -pthread -lm -ldl -o build/dense_storage
 * ./build/dense_storage
 */
#include "private_api.h"
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum { WideAlignment = 32 };

typedef struct {
    _Alignas(WideAlignment) uint64_t words[4];
} Wide;

_Static_assert(sizeof(Wide) == WideAlignment, "expected a 32-byte column");

/* Keep the size for realloc. Both callback families use heap_free. */
typedef struct {
    _Alignas(WideAlignment) size_t size;
} HeapHeader;

static size_t allocations;
static int aligned_calls;
static bool refuse_aligned;

static void *heap_malloc(ecs_size_t size)
{
    allocations++;
    size_t bytes = (size_t)size;
    size_t rounded = (bytes + WideAlignment - 1) & ~(size_t)(WideAlignment - 1);
    HeapHeader *header = aligned_alloc(WideAlignment, sizeof(*header) + rounded);
    if (!header) {
        return NULL;
    }
    header->size = bytes;
    return header + 1;
}

static void heap_free(void *ptr)
{
    if (ptr) {
        free((HeapHeader *)ptr - 1);
    }
}

static void *heap_calloc(ecs_size_t size)
{
    void *ptr = heap_malloc(size);
    return ptr ? memset(ptr, 0, (size_t)size) : NULL;
}

static void *replace_block(void *ptr, void *next, ecs_size_t size)
{
    if (ptr && next) {
        size_t old_size = ((HeapHeader *)ptr - 1)->size;
        memcpy(next, ptr, old_size < (size_t)size ? old_size : (size_t)size);
        heap_free(ptr);
    }
    return next;
}

static void *heap_realloc(void *ptr, ecs_size_t size)
{
    return replace_block(ptr, heap_malloc(size), size);
}

static void *aligned_malloc(ecs_size_t size, ecs_size_t alignment)
{
    CHECK(alignment == WideAlignment);
    aligned_calls++;
    return refuse_aligned ? NULL : heap_malloc(size);
}

static void *aligned_realloc(void *ptr, ecs_size_t size, ecs_size_t alignment)
{
    return replace_block(ptr, aligned_malloc(size, alignment), size);
}

static Wide payload(ecs_entity_t entity)
{
    return (Wide){{entity, ~entity, entity ^ UINT64_C(0x123456789abcdef0),
        entity + 7}};
}

static void check_row(ecs_world_t *world, ecs_table_t *table, ecs_entity_t entity,
    int32_t row, ecs_entity_t plain, ecs_entity_t wide)
{
    const ecs_record_t *record = flecs_entities_try(world, entity);
    CHECK(record && record->table == table && ECS_RECORD_TO_ROW(record->row) == row);
    CHECK(row < ecs_table_count(table) && ecs_table_entities(table)[row] == entity);
    const uint32_t *value = ecs_get_id(world, entity, plain);
    CHECK(value && *value == (uint32_t)entity);
    const Wide *actual = ecs_get_id(world, entity, wide);
    if (table->column_count == 1) {
        CHECK(!actual && !ecs_has_id(world, entity, wide));
    } else {
        Wide expected = payload(entity);
        CHECK(actual && (uintptr_t)actual % WideAlignment == 0);
        CHECK(memcmp(actual, &expected, sizeof(expected)) == 0);
    }
}

#ifdef FLECS_CONSTRAINT_TRAITS
static bool rejects_pair_only(ecs_entity_t trait)
{
    ecs_world_t *world = ecs_mini();
    CHECK(world);
    ecs_component_desc_t desc = {
        .type = {.size = sizeof(uint32_t), .alignment = _Alignof(uint32_t)}
    };
    ecs_entity_t a = ecs_component_init(world, &desc);
    ecs_entity_t b = ecs_component_init(world, &desc);
    ecs_entity_t entity = ecs_new(world);
    uint32_t value = 42;
    ecs_set_id(world, entity, a, sizeof(value), &value);
    ecs_table_t *src = ecs_get_table(world, entity);
    ecs_table_t *dst = ecs_table_add_id(world, src, b);
    CHECK(dst && dst != src && !ecs_table_count(dst));
    ecs_add_id(world, b, trait);
    CHECK(ecs_has_id(world, b, trait));

    uint32_t src_version = src->version, dst_version = dst->version;
    ecs_flags32_t src_flags = src->flags, dst_flags = dst->flags;
    const uint32_t *original = ecs_get_id(world, entity, a);
    size_t before = allocations;
    flecs_dense_reserve_result_t result =
        flecs_try_dense_add(world, entity, b, sizeof(value), &value);
    bool refused = result == EcsDenseReserveUnsupported;
    if (refused) {
        CHECK(allocations == before);
        CHECK(src->version == src_version && dst->version == dst_version);
        CHECK(src->flags == src_flags && dst->flags == dst_flags);
        CHECK(ecs_table_count(src) == 1 && ecs_table_count(dst) == 0);
        CHECK(ecs_get_table(world, entity) == src);
        CHECK(ecs_get_id(world, entity, a) == original && *original == value);
    } else {
        fprintf(stderr, "%s: unexpected dense add result %d\n",
            trait == EcsRelationship ? "Relationship" : "Target", (int)result);
    }
    CHECK(ecs_fini(world) == 0);
    return refused;
}
#endif

int main(void)
{
    ecs_os_set_api_defaults();
    ecs_os_api_t api = ecs_os_get_api();
    api.malloc_ = heap_malloc;
    api.calloc_ = heap_calloc;
    api.realloc_ = heap_realloc;
    api.free_ = heap_free;
    api.aligned_malloc_ = aligned_malloc;
    api.aligned_realloc_ = aligned_realloc;
    ecs_os_set_api(&api);

#ifdef FLECS_CONSTRAINT_TRAITS
    bool relationship = rejects_pair_only(EcsRelationship);
    bool target = rejects_pair_only(EcsTarget);
    CHECK(relationship && target);
#endif

    ecs_world_t *world = ecs_mini();
    CHECK(world);
    ecs_entity_t plain = ecs_component_init(world, &(ecs_component_desc_t){
        .type = {.size = sizeof(uint32_t), .alignment = _Alignof(uint32_t)}
    });
    ecs_entity_t wide = ecs_component_init(world, &(ecs_component_desc_t){
        .type = {.size = sizeof(Wide), .alignment = _Alignof(Wide)}
    });
    CHECK(plain && wide);

    ecs_entity_t moving = ecs_new(world);
    ecs_entity_t tail = ecs_new(world);
    ecs_set_id(world, moving, plain, sizeof(uint32_t), &(uint32_t){(uint32_t)moving});
    ecs_set_id(world, tail, plain, sizeof(uint32_t), &(uint32_t){(uint32_t)tail});
    ecs_table_t *src = ecs_get_table(world, moving);
    ecs_table_t *dst = ecs_table_add_id(world, src, wide);

    /* Reserve before adding rows. The unchecked growth path is not under test. */
    dst->version = UINT16_MAX;
    CHECK(flecs_dense_try_reserve(world, dst, 2, NULL) == EcsDenseReserveOk);
    CHECK(dst->version == UINT32_C(65536) && aligned_calls == 1);

    int32_t count = dst->data.size;
    CHECK(count >= 2);
    ecs_entity_t *prior = malloc((size_t)count * sizeof(*prior));
    CHECK(prior);
    for (int32_t i = 0; i < count; i++) {
        ecs_entity_t entity = prior[i] = ecs_new_w_table(world, dst);
        CHECK(entity);
        Wide value = payload(entity);
        ecs_set_id(world, entity, plain, sizeof(uint32_t), &(uint32_t){(uint32_t)entity});
        ecs_set_id(world, entity, wide, sizeof(value), &value);
    }

    Wide value = payload(moving);
    int64_t grow_to = (int64_t)count + 1;
    uintptr_t old_entities = (uintptr_t)ecs_table_entities(dst);
    uintptr_t old_column = (uintptr_t)ecs_table_get_id(world, dst, wide, 0);
    src->version = UINT16_MAX;
    dst->version = UINT32_MAX;
    CHECK(flecs_dense_try_reserve(world, dst, grow_to, NULL) == EcsDenseReserveRange);
    CHECK(dst->version == UINT32_MAX);
    CHECK(flecs_try_dense_add(world, moving, wide, sizeof(value), &value) == EcsDenseReserveRange);
    CHECK(dst->version == UINT32_MAX && aligned_calls == 1);

    dst->version = UINT16_MAX;
    refuse_aligned = true;
    CHECK(flecs_dense_try_reserve(world, dst, grow_to, NULL) == EcsDenseReserveNoMemory);
    CHECK(aligned_calls == 2);
    CHECK(flecs_try_dense_add(world, moving, wide, sizeof(value), &value) == EcsDenseReserveNoMemory);
    refuse_aligned = false;
    CHECK(aligned_calls == 3);
    CHECK(src->version == UINT16_MAX && dst->version == UINT16_MAX);
    CHECK(ecs_table_count(src) == 2 && ecs_table_count(dst) == count && dst->data.size == count);
    CHECK((uintptr_t)ecs_table_entities(dst) == old_entities);
    CHECK((uintptr_t)ecs_table_get_id(world, dst, wide, 0) == old_column);
    check_row(world, src, moving, 0, plain, wide);
    check_row(world, src, tail, 1, plain, wide);
    for (int32_t i = 0; i < count; i++) {
        check_row(world, dst, prior[i], i, plain, wide);
    }

    CHECK(flecs_try_dense_add(world, moving, wide, sizeof(value), &value) == EcsDenseReserveOk);
    CHECK(src->version == UINT32_C(65536) && dst->version == UINT32_C(65536));
    CHECK(aligned_calls == 4);
    CHECK(ecs_table_count(src) == 1 && ecs_table_count(dst) == count + 1);
    check_row(world, src, tail, 0, plain, wide);
    for (int32_t i = 0; i < count; i++) {
        check_row(world, dst, prior[i], i, plain, wide);
    }
    check_row(world, dst, moving, count, plain, wide);

    free(prior);
    CHECK(ecs_fini(world) == 0);
    return EXIT_SUCCESS;
}
