/** Checked publication of ordinary dense tables without graph traversal.
 * Reserve only new entries and arrays that have to grow. No world pointer,
 * counter, cache entry or row changes until all reservations have succeeded. */
#include "../private_api.h"
#include "table_insert.h"

bool flecs_dense_abi_matches(const size_t *layout, size_t count)
{
    static const size_t actual[] = { FLECS_DENSE_LAYOUT };
    return count == sizeof(actual) / sizeof(actual[0]) &&
        !ecs_os_memcmp(actual, layout, sizeof(actual));
}

#ifdef FLECS_USE_OS_ALLOC
static flecs_dense_reserve_result_t flecs_prepare_index(
    const ecs_vec_t *vec,
    int32_t index,
    ecs_size_t stride,
    flecs_vec_growth_t *growth)
{
    int32_t limit = INT32_MAX / stride;
    if (index < 0 || index >= limit) {
        return EcsDenseReserveRange;
    }
    if (index < vec->size) {
        return EcsDenseReserveOk;
    }
    int32_t capacity = vec->size ? vec->size : 1;
    growth->size = capacity > limit / 2 ? limit :
        ECS_MAX(capacity * 2, index + 1);
    growth->array = ecs_os_malloc(growth->size * stride);
    if (!growth->array) {
        return EcsDenseReserveNoMemory;
    }
    if (vec->count) {
        ecs_os_memcpy(growth->array, vec->array, vec->count * stride);
    }
    return EcsDenseReserveOk;
}

static void flecs_publish_growth(
    ecs_vec_t *vec,
    const flecs_vec_growth_t *growth)
{
    if (growth->array) {
        ecs_os_free(vec->array);
        vec->array = growth->array;
        vec->size = growth->size;
    }
}

flecs_dense_reserve_result_t flecs_prepare_entity(
    const ecs_entity_index_t *index,
    flecs_entity_insert_t *insert)
{
#ifdef FLECS_ENTITY_RANGES
    if (index->active_range) {
        return EcsDenseReserveUnsupported;
    }
#endif
    if (index->alive_count < index->dense.count) {
        return EcsDenseReserveOk;
    }
    if (index->max_id == UINT32_MAX) {
        return EcsDenseReserveRange;
    }
    flecs_dense_reserve_result_t result = flecs_prepare_index(
        &index->dense, index->dense.count, ECS_SIZEOF(uint64_t), &insert->dense);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    int32_t p = (int32_t)((index->max_id + 1) >> FLECS_ENTITY_PAGE_BITS);
    if (p < index->pages.count &&
        ((ecs_entity_index_page_t**)index->pages.array)[p])
    {
        return EcsDenseReserveOk;
    }
    result = flecs_prepare_index(&index->pages, p,
        ECS_SIZEOF(ecs_entity_index_page_t*), &insert->pages);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    insert->page = ecs_os_calloc_t(ecs_entity_index_page_t);
    return insert->page ? EcsDenseReserveOk : EcsDenseReserveNoMemory;
}

ecs_entity_t flecs_publish_entity(
    ecs_entity_index_t *index,
    flecs_entity_insert_t *insert)
{
    flecs_publish_growth(&index->dense, &insert->dense);
    if (insert->page) {
        flecs_publish_growth(&index->pages, &insert->pages);
        int32_t p = (int32_t)((index->max_id + 1) >> FLECS_ENTITY_PAGE_BITS);
        ecs_entity_index_page_t **pages = index->pages.array;
        int32_t count = index->pages.count;
        if (p > count) {
            ecs_os_memset_n(&pages[count], 0, ecs_entity_index_page_t*, p - count);
        }
        pages[p] = insert->page;
        index->pages.count = ECS_MAX(count, p + 1);
    }
    return flecs_entity_index_new_id(index);
}

static flecs_dense_reserve_result_t flecs_prepare_table_slot(
    const ecs_sparse_t *tables,
    flecs_table_insert_t *insert)
{
    if (tables->count < tables->dense.count) {
        insert->table.id = ((uint64_t*)tables->dense.array)[tables->count];
        return EcsDenseReserveOk;
    }
    if (tables->max_id >= UINT32_MAX) {
        return EcsDenseReserveRange;
    }
    insert->table.id = tables->max_id + 1;
    flecs_dense_reserve_result_t result = flecs_prepare_index(
        &tables->dense, tables->dense.count, ECS_SIZEOF(uint64_t), &insert->dense);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    /* Shrink drops trailing pages and recycled ids but keeps max_id. The
     * next table can skip multiple pages, even beyond twice the capacity. */
    int32_t index = FLECS_SPARSE_PAGE(insert->table.id);
    result = flecs_prepare_index(&tables->pages, index,
        ECS_SIZEOF(ecs_sparse_page_t), &insert->pages);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    if (index < tables->pages.count &&
        ((ecs_sparse_page_t*)tables->pages.array)[index].sparse)
    {
        return EcsDenseReserveOk;
    }
    if (FLECS_SPARSE_PAGE_SIZE > INT32_MAX / ECS_SIZEOF(ecs_table_t)) {
        return EcsDenseReserveRange;
    }
    insert->page.sparse = ecs_os_calloc_n(int32_t, FLECS_SPARSE_PAGE_SIZE);
    if (!insert->page.sparse) {
        return EcsDenseReserveNoMemory;
    }
    insert->page.data = ecs_os_calloc_n(ecs_table_t, FLECS_SPARSE_PAGE_SIZE);
    return insert->page.data ? EcsDenseReserveOk : EcsDenseReserveNoMemory;
}

static flecs_dense_reserve_result_t flecs_prepare_components(
    ecs_world_t *world,
    flecs_table_insert_t *insert,
    const ecs_table_t *src,
    int32_t added)
{
    const ecs_type_t *key = &insert->table.type;
    int32_t components = 0, tags = 0, high = 0;
    for (int32_t i = 0; i < key->count; i ++) {
        ecs_id_t id = key->array[i];
        ecs_component_record_t *cr = src && i != added
            ? src->_->records[i - (i > added)].hdr.cr
            : flecs_components_get(world, id);
        if (!cr) {
            cr = insert->caches[i].component = ecs_os_calloc_t(ecs_component_record_t);
            if (!cr) {
                return EcsDenseReserveNoMemory;
            }
            cr->id = id;
            cr->type_info = flecs_determine_type_info_for_component(world, id);
            cr->flags = flecs_component_get_flags(world, id);
            cr->refcount = 1;
            ecs_table_cache_init(world, &cr->cache);
            components += cr->type_info != NULL;
            tags += cr->type_info == NULL;
            high += ecs_strip_generation(id) >= FLECS_HI_ID_RECORD_ID;
        }
        insert->table._->records[i].hdr.cr = cr;
    }
    if (world->info.id_create_total > INT64_MAX - (components + tags) ||
        world->info.component_id_count > INT32_MAX - components ||
        world->info.tag_id_count > INT32_MAX - tags)
    {
        return EcsDenseReserveRange;
    }
    if (high) {
        flecs_dense_reserve_result_t result = flecs_map_prepare_insert(
            &world->id_index_hi, &insert->high_id, high);
        if (result != EcsDenseReserveOk) {
            return result;
        }
        ecs_bucket_entry_t *entry = insert->high_id.entries;
        for (int32_t i = 0; i < key->count; i ++) {
            ecs_component_record_t *cr = insert->caches[i].component;
            if (cr && ecs_strip_generation(cr->id) >= FLECS_HI_ID_RECORD_ID) {
                entry->key = ecs_strip_generation(cr->id);
                entry->value = (uintptr_t)cr;
                entry = entry->next;
            }
        }
    }
    return EcsDenseReserveOk;
}

static flecs_dense_reserve_result_t flecs_prepare_cache(
    const ecs_table_cache_t *cache,
    uint64_t id,
    flecs_cache_insert_t *insert)
{
    int32_t index = cache->records.count;
    flecs_dense_reserve_result_t result = flecs_prepare_index(
        &cache->records, index, ECS_SIZEOF(ecs_table_cache_elem_t), &insert->records);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    bool indexed = ecs_map_is_init(&cache->index);
    if (!indexed && index < FLECS_TABLE_CACHE_INDEX_THRESHOLD) {
        return EcsDenseReserveOk;
    }
    result = flecs_map_prepare_insert(&cache->index, &insert->index,
        indexed ? 1 : index + 1);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    ecs_bucket_entry_t *entry = insert->index.entries;
    entry->key = id;
    entry->value = (uint64_t)index;
    if (!indexed) {
        const ecs_table_cache_elem_t *old = cache->records.array;
        for (int32_t i = 0; i < index; i ++) {
            entry = entry->next;
            entry->key = old[i].table->id;
            entry->value = (uint64_t)i;
        }
    }
    return EcsDenseReserveOk;
}

flecs_dense_reserve_result_t flecs_table_prepare_insert(
    ecs_world_t *world,
    flecs_table_insert_t *insert,
    ecs_type_t key,
    const ecs_table_t *src,
    int32_t added)
{
    if (world->info.table_count == INT32_MAX ||
        world->info.table_create_total == INT64_MAX || key.count > INT16_MAX - 2)
    {
        return EcsDenseReserveRange;
    }
    flecs_dense_reserve_result_t result = flecs_prepare_table_slot(
        &world->store.tables, insert);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    ecs_table_t *table = &insert->table;
    table->type = key;
    table->version = 1;
    table->flags = EcsTableEmpty;
    table->childof_index = -1;
    table->_ = ecs_os_calloc_t(ecs_table__t);
    if (!table->_) {
        return EcsDenseReserveNoMemory;
    }
#ifdef FLECS_DEBUG_INFO
    table->_->name_column = table->_->doc_name_column = -1;
    table->_->parent.world = world;
#endif
    int32_t n = key.count;
    int32_t records = n + 2; /* wildcard and (ChildOf, 0) */
    table->_->record_count = table->_->inherited_start = (int16_t)records;
    ecs_table_record_t *tr = table->_->records =
        ecs_os_calloc_n(ecs_table_record_t, records);
    if (!tr) {
        return EcsDenseReserveNoMemory;
    }
    insert->caches = ecs_os_calloc_n(flecs_cache_insert_t, records);
    if (!insert->caches) {
        return EcsDenseReserveNoMemory;
    }
    result = flecs_prepare_components(world, insert, src, added);
    if (result != EcsDenseReserveOk) {
        return result;
    }
    int32_t columns = 0;
    for (int32_t i = 0; i < n; i ++) {
        ecs_component_record_t *current = tr[i].hdr.cr;
        tr[i].hdr.table = table;
        tr[i].index = (int16_t)i;
        tr[i].count = 1;
        tr[i].column = current->type_info ? (int16_t)columns ++ : -1;
        table->bloom_filter = flecs_table_bloom_filter_add(
            table->bloom_filter, key.array[i]);
    }
    tr[n].hdr.cr = world->cr_wildcard;
    tr[n].count = (int16_t)n;
    tr[n].column = tr[0].column;
    tr[n + 1].hdr.cr = world->cr_childof_0;
    tr[n + 1].index = tr[n + 1].column = -1;
    table->bloom_filter = flecs_table_bloom_filter_add(
        table->bloom_filter, ecs_pair(EcsChildOf, 0));
    if (key.array[0] < FLECS_HI_COMPONENT_ID) {
        table->component_map = ecs_os_calloc_n(int16_t, FLECS_HI_COMPONENT_ID);
        if (!table->component_map) {
            return EcsDenseReserveNoMemory;
        }
    } else {
        table->component_map = ECS_CONST_CAST(int16_t*, flecs_table_empty_component_map);
    }
    if (columns) {
        table->column_count = (int16_t)columns;
        table->column_map = ecs_os_malloc_n(int16_t, n + columns);
        if (!table->column_map) {
            return EcsDenseReserveNoMemory;
        }
        table->data.columns = ecs_os_calloc_n(ecs_column_t, columns);
        if (!table->data.columns) {
            return EcsDenseReserveNoMemory;
        }
    }
    flecs_table_bind_columns(table);
    table->flags |= world->cr_any->flags & EcsIdEventMask;
    for (int32_t i = 0; i < records; i ++) {
        ecs_component_record_t *current = tr[i].hdr.cr;
        table->flags |= current->flags & EcsIdEventMask;
#ifdef FLECS_PREFAB
        if (ECS_ID_ON_INSTANTIATE(current->flags) == EcsCopy) {
            table->flags |= EcsTableHasOverrides;
        }
#endif
        if (current->refcount == INT32_MAX) {
            return EcsDenseReserveRange;
        }
        result = flecs_prepare_cache(&current->cache, table->id, &insert->caches[i]);
        if (result != EcsDenseReserveOk) {
            return result;
        }
    }
    ecs_hashmap_t *map = &world->store.table_map;
    table->_->hash = map->hash(&key);
    insert->bucket = ecs_os_calloc(map->bucket_size);
    if (!insert->bucket) {
        return EcsDenseReserveNoMemory;
    }
    *(ecs_type_t*)flecs_hm_bucket_key(insert->bucket) = key;
    insert->collision = ecs_map_get(&map->impl, table->_->hash);
    if (insert->collision) {
        insert->bucket->next = (ecs_hm_bucket_t*)(uintptr_t)*insert->collision;
        return EcsDenseReserveOk;
    }
    result = flecs_map_prepare_insert(&map->impl, &insert->hash, 1);
    if (result == EcsDenseReserveOk) {
        insert->hash.entries->key = table->_->hash;
        insert->hash.entries->value = (uintptr_t)insert->bucket;
    }
    return result;
}

void flecs_table_discard_insert(flecs_table_insert_t *insert)
{
    ecs_table_t *table = &insert->table;
    flecs_map_discard_insert(&insert->hash);
    ecs_os_free(insert->bucket);
    if (insert->caches) {
        for (int32_t i = 0; i < table->_->record_count; i ++) {
            flecs_map_discard_insert(&insert->caches[i].index);
            ecs_os_free(insert->caches[i].records.array);
            ecs_os_free(insert->caches[i].component);
        }
        ecs_os_free(insert->caches);
    }
    ecs_os_free(table->data.columns);
    ecs_os_free(table->column_map);
    if (table->component_map != flecs_table_empty_component_map) {
        ecs_os_free(table->component_map);
    }
    if (table->_) {
        ecs_os_free(table->_->records);
        ecs_os_free(table->_);
    }
    flecs_map_discard_insert(&insert->high_id);
    ecs_os_free(insert->page.sparse);
    ecs_os_free(insert->page.data);
    ecs_os_free(insert->dense.array);
    ecs_os_free(insert->pages.array);
}

ecs_table_t* flecs_table_publish_insert(
    ecs_world_t *world,
    flecs_table_insert_t *insert)
{
    ecs_sparse_t *tables = &world->store.tables;
    flecs_publish_growth(&tables->dense, &insert->dense);
    if (insert->page.sparse) {
        flecs_publish_growth(&tables->pages, &insert->pages);
        int32_t index = FLECS_SPARSE_PAGE(insert->table.id);
        ecs_sparse_page_t *pages = tables->pages.array;
        int32_t count = tables->pages.count;
        if (index > count) {
            ecs_os_memset_n(&pages[count], 0, ecs_sparse_page_t, index - count);
        }
        pages[index] = insert->page;
        tables->pages.count = ECS_MAX(count, index + 1);
    }
    ecs_table_t *table = flecs_sparse_add_t(tables, ecs_table_t);
    *table = insert->table;
    flecs_map_publish_insert(&world->id_index_hi, &insert->high_id);
    for (int32_t i = 0; i < table->type.count; i ++) {
        ecs_component_record_t *cr = insert->caches[i].component;
        if (!cr) {
            continue;
        }
        ecs_id_t key = ecs_strip_generation(cr->id);
        if (key < FLECS_HI_ID_RECORD_ID) {
            world->id_index_lo[key] = cr;
        }
        flecs_add_flag(world, cr->id, EcsEntityIsId);
        world->info.id_create_total ++;
        world->info.component_id_count += cr->type_info != NULL;
        world->info.tag_id_count += cr->type_info == NULL;
    }
    ecs_hashmap_t *map = &world->store.table_map;
    *(ecs_table_t**)flecs_hm_bucket_value(map, insert->bucket) = table;
    if (insert->collision) {
        *insert->collision = (uintptr_t)insert->bucket;
    } else {
        flecs_map_publish_insert(&map->impl, &insert->hash);
    }
    for (int32_t i = 0; i < table->_->record_count; i ++) {
        ecs_table_record_t *tr = &table->_->records[i];
        ecs_table_cache_t *cache = &tr->hdr.cr->cache;
        flecs_cache_insert_t *entry = &insert->caches[i];
        flecs_publish_growth(&cache->records, &entry->records);
        flecs_map_publish_insert(&cache->index, &entry->index);
        flecs_table_cache_append(cache, table, &tr->hdr, true);
        flecs_component_claim(world, tr->hdr.cr);
    }
    ecs_os_free(insert->caches);
    world->info.table_count ++;
    world->info.table_create_total ++;
    return table;
}
#endif
