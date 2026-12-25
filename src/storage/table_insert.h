/** Private reservations for a single dense table insertion. The caller holds
 * exclusive world access from the first lookup through publish or discard. */
#ifndef FLECS_TABLE_INSERT_H
#define FLECS_TABLE_INSERT_H

/* Check the translation unit's private ABI against the linked library before
 * exchanging a world pointer or setting the OS callback table. */
bool flecs_dense_abi_matches(const size_t *layout, size_t count);

#define FLECS_DENSE_LAYOUT \
    sizeof(ecs_os_api_t), offsetof(ecs_os_api_t, aligned_malloc_), \
    offsetof(ecs_os_api_t, aligned_realloc_), sizeof(ecs_type_info_t), \
    sizeof(ecs_type_hooks_t), offsetof(ecs_type_info_t, hooks), \
    sizeof(ecs_component_desc_t), sizeof(ecs_iter_t), sizeof(ecs_record_t), \
    sizeof(ecs_world_t), offsetof(ecs_world_t, store), sizeof(ecs_table_t), \
    sizeof(ecs_table__t), sizeof(ecs_component_record_t), \
    sizeof(ecs_table_record_t), sizeof(ecs_table_cache_t), sizeof(ecs_map_t), \
    FLECS_HI_ID_RECORD_ID, FLECS_HI_COMPONENT_ID

void flecs_table_bind_columns(ecs_table_t *table);

#ifdef FLECS_USE_OS_ALLOC
/* Entries are detached until publication. Existing chains are relinked only
 * when the insertion actually crosses the map's load threshold. */
typedef struct flecs_map_insert_t {
    ecs_bucket_entry_t *entries;
    ecs_bucket_t *buckets;
    int32_t bucket_count;
} flecs_map_insert_t;

flecs_dense_reserve_result_t flecs_map_prepare_insert(
    const ecs_map_t *map,
    flecs_map_insert_t *insert,
    int32_t count);

void flecs_map_publish_insert(
    ecs_map_t *map,
    flecs_map_insert_t *insert);

void flecs_map_discard_insert(
    flecs_map_insert_t *insert);

typedef struct flecs_vec_growth_t {
    void *array;
    int32_t size;
} flecs_vec_growth_t;

typedef struct flecs_cache_insert_t {
    ecs_component_record_t *component; /* Only if newly allocated */
    flecs_vec_growth_t records;
    flecs_map_insert_t index;
} flecs_cache_insert_t;

typedef struct flecs_table_insert_t {
    ecs_table_t table;
    flecs_map_insert_t high_id;
    flecs_vec_growth_t dense, pages;
    ecs_sparse_page_t page;
    ecs_hm_bucket_t *bucket;
    ecs_map_val_t *collision;
    flecs_map_insert_t hash;
    flecs_cache_insert_t *caches;
} flecs_table_insert_t;

flecs_dense_reserve_result_t flecs_table_prepare_insert(
    ecs_world_t *world,
    flecs_table_insert_t *insert,
    ecs_type_t key,
    const ecs_table_t *src,
    int32_t added);

ecs_table_t* flecs_table_publish_insert(
    ecs_world_t *world,
    flecs_table_insert_t *insert);

void flecs_table_discard_insert(
    flecs_table_insert_t *insert);

typedef struct flecs_entity_insert_t {
    flecs_vec_growth_t dense, pages;
    ecs_entity_index_page_t *page;
} flecs_entity_insert_t;

flecs_dense_reserve_result_t flecs_prepare_entity(
    const ecs_entity_index_t *index,
    flecs_entity_insert_t *insert);

ecs_entity_t flecs_publish_entity(
    ecs_entity_index_t *index,
    flecs_entity_insert_t *insert);
#endif
#endif
