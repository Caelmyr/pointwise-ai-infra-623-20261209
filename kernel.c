#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

uint32_t scan_packed(const int32_t *values, size_t n, int32_t limit) {
    uint32_t out = 0;
    for (size_t i = 0; i < n; ++i) {
        int64_t v = values[i];
        out += v > limit || v < -(int64_t)limit;
    }
    return out;
}

uint32_t scan_rect(const int32_t *values, size_t stride, size_t row,
    size_t col, size_t height, size_t width, int32_t limit) {
    uint32_t out = 0;
    for (size_t i = 0; i < height; ++i)
        out += scan_packed(values + (row + i)*stride + col, width, limit);
    return out;
}

/*
 * Score every request rectangle of one submission in a single native
 * crossing. rects holds five int32 fields per request:
 * row, col, height, width, limit. Scores are written to out[i] in
 * request order. Padding columns (cols..stride) are never visited.
 */
void scan_batch(const int32_t *values, size_t stride,
                const int32_t *rects, size_t count, uint32_t *out) {
    for (size_t q = 0; q < count; ++q) {
        int32_t row = rects[q * 5];
        int32_t col = rects[q * 5 + 1];
        int32_t height = rects[q * 5 + 2];
        int32_t width = rects[q * 5 + 3];
        int32_t limit = rects[q * 5 + 4];
        uint32_t score = 0;
        for (int32_t i = 0; i < height; ++i) {
            const int32_t *line = values + ((size_t)row + (size_t)i) * stride
                                  + (size_t)col;
            for (int32_t j = 0; j < width; ++j) {
                int64_t v = line[j];
                score += (uint32_t)(v > (int64_t)limit
                                    || v < -(int64_t)limit);
            }
        }
        out[q] = score;
    }
}

/*
 * Deduplicating retention pool. A physical source cell (identified per
 * submission scope by its flat source index) is snapshotted once; each
 * ticket covering it adds one reference. Reused or rewritten source
 * buffers therefore never alter outstanding snapshots, while retained
 * capacity counts the union of the held cells.
 *
 * Live cells live in pool->cells; an open-addressing hash table maps
 * each cell key to its cells[] slot. Reference counts only drop to zero
 * when cells are truly gone, so keys are unique while a cell is live.
 */
#define EMPTY_SLOT UINT64_MAX
#define TOMB_SLOT (UINT64_MAX - 1)
#define EMPTY_ENTRY UINT32_MAX
#define TOMB_ENTRY (UINT32_MAX - 1)

struct cell {
    uint64_t key;
    int32_t value;
    uint32_t refs;
};

struct entry {
    uint32_t ticket;
    uint32_t length;
    uint32_t *index;   /* indices into pool->cells, row-major order */
};

struct pool {
    size_t capacity;
    size_t used;
    struct cell *cells;
    size_t n_cells;
    size_t cap_cells;
    uint64_t *table;   /* EMPTY_SLOT or a cells[] index + 1 */
    size_t table_mask;
    struct entry *entries;
    size_t live_entries;   /* currently acknowledged-outstanding tickets */
    size_t entry_high;     /* high-water mark of allocated entry slots */
    size_t cap_entries;
    uint32_t *etab;    /* EMPTY_ENTRY/TOMB_ENTRY or an entries[] index */
    size_t etab_mask;
    uint32_t next_ticket;
    uint64_t native_calls;
};

static uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

static void table_init(struct pool *p, size_t slots) {
    p->table_mask = slots - 1;
    p->table = (uint64_t *)malloc(slots * sizeof(uint64_t));
    for (size_t i = 0; i < slots; ++i)
        p->table[i] = EMPTY_SLOT;
}

/* Probe for key. Returns the slot holding it, or the first usable
 * (empty/tombstone) slot when absent. */
static size_t table_probe(const struct pool *p, uint64_t key) {
    size_t h = (size_t)mix64(key) & p->table_mask;
    size_t first_usable = (size_t)-1;
    for (;;) {
        uint64_t mark = p->table[h];
        if (mark == EMPTY_SLOT)
            return first_usable == (size_t)-1 ? h : first_usable;
        if (mark == TOMB_SLOT) {
            if (first_usable == (size_t)-1)
                first_usable = h;
        } else if (p->cells[(size_t)mark - 1].key == key) {
            return h;
        }
        h = (h + 1) & p->table_mask;
    }
}

/* Membership probe: returns cells slot, or n_cells when absent. */
static size_t table_find(const struct pool *p, uint64_t key) {
    size_t h = (size_t)mix64(key) & p->table_mask;
    for (;;) {
        uint64_t mark = p->table[h];
        if (mark == EMPTY_SLOT)
            return p->n_cells;
        if (mark != TOMB_SLOT && p->cells[(size_t)mark - 1].key == key)
            return (size_t)mark - 1;
        h = (h + 1) & p->table_mask;
    }
}

static int table_grow(struct pool *p) {
    size_t old_slots = p->table_mask + 1;
    uint64_t *old = p->table;
    size_t slots = old_slots * 2;
    uint64_t *table = (uint64_t *)malloc(slots * sizeof(uint64_t));
    if (!table) return -1;
    for (size_t i = 0; i < slots; ++i)
        table[i] = EMPTY_SLOT;
    p->table = table;
    p->table_mask = slots - 1;
    for (size_t i = 0; i < old_slots; ++i) {
        if (old[i] == EMPTY_SLOT || old[i] == TOMB_SLOT)
            continue;
        size_t cell_slot_idx = (size_t)old[i] - 1;
        size_t h = table_probe(p, p->cells[cell_slot_idx].key);
        p->table[h] = old[i];
    }
    free(old);
    return 0;
}

void *pool_open(uint64_t capacity) {
    struct pool *p = (struct pool *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->capacity = (size_t)capacity;
    p->cap_cells = 16;
    p->cap_entries = 16;
    p->cells = (struct cell *)malloc(p->cap_cells * sizeof(struct cell));
    p->entries = (struct entry *)malloc(p->cap_entries * sizeof(struct entry));
    table_init(p, 32);
    p->etab_mask = 31;
    p->etab = (uint32_t *)malloc(32 * sizeof(uint32_t));
    for (size_t i = 0; i < 32; ++i)
        p->etab[i] = EMPTY_ENTRY;
    p->next_ticket = 1;
    if (!p->cells || !p->entries || !p->table || !p->etab) {
        free(p->cells);
        free(p->entries);
        free(p->table);
        free(p->etab);
        free(p);
        return NULL;
    }
    return p;
}

void pool_close(void *handle) {
    struct pool *p = (struct pool *)handle;
    if (!p) return;
    for (size_t i = 0; i < p->entry_high; ++i)
        free(p->entries[i].index);
    free(p->entries);
    free(p->cells);
    free(p->table);
    free(p->etab);
    free(p);
}

/* Slot of the live cell for key, or n_cells when the key is absent. */
static size_t cell_slot(struct pool *p, uint64_t key) {
    return table_find(p, key);
}

static int reserve_cells(struct pool *p, size_t needed) {
    size_t cap = p->cap_cells;
    while (cap < needed)
        cap *= 2;
    if (cap != p->cap_cells) {
        struct cell *cells = (struct cell *)realloc(p->cells,
                                                    cap * sizeof(struct cell));
        if (!cells) return -1;
        p->cells = cells;
        p->cap_cells = cap;
    }
    /* Keep the hash table at most ~70% full. */
    while ((p->table_mask + 1) < needed * 2) {
        if (table_grow(p))
            return -1;
    }
    return 0;
}

/* Membership probe for a live ticket; returns hash slot, or SIZE_MAX when
 * absent. */
static size_t etab_find(const struct pool *p, uint32_t ticket) {
    size_t h = (size_t)mix64((uint64_t)ticket) & p->etab_mask;
    for (;;) {
        uint32_t mark = p->etab[h];
        if (mark == EMPTY_ENTRY)
            return (size_t)-1;
        if (mark != TOMB_ENTRY && p->entries[mark].ticket == ticket)
            return h;
        h = (h + 1) & p->etab_mask;
    }
}

/* Insertion probe: first empty/tombstone slot for the ticket. */
static size_t etab_insert_slot(const struct pool *p, uint32_t ticket) {
    size_t h = (size_t)mix64((uint64_t)ticket) & p->etab_mask;
    size_t first_usable = (size_t)-1;
    for (;;) {
        uint32_t mark = p->etab[h];
        if (mark == EMPTY_ENTRY)
            return first_usable == (size_t)-1 ? h : first_usable;
        if (mark == TOMB_ENTRY) {
            if (first_usable == (size_t)-1)
                first_usable = h;
        } else if (p->entries[mark].ticket == ticket) {
            return h;
        }
        h = (h + 1) & p->etab_mask;
    }
}

static int etab_grow(struct pool *p) {
    size_t old_slots = p->etab_mask + 1;
    uint32_t *old = p->etab;
    size_t slots = old_slots * 2;
    uint32_t *etab = (uint32_t *)malloc(slots * sizeof(uint32_t));
    if (!etab) return -1;
    for (size_t i = 0; i < slots; ++i)
        etab[i] = EMPTY_ENTRY;
    p->etab = etab;
    p->etab_mask = slots - 1;
    for (size_t i = 0; i < old_slots; ++i) {
        if (old[i] == EMPTY_ENTRY || old[i] == TOMB_ENTRY)
            continue;
        size_t entry_slot = old[i];
        size_t h = etab_insert_slot(p, p->entries[entry_slot].ticket);
        p->etab[h] = (uint32_t)entry_slot;
    }
    free(old);
    return 0;
}

static int etab_grow(struct pool *p);

static int reserve_entries(struct pool *p) {
    /* entry_high is the append slot; grow the array when it is exhausted. */
    if (p->entry_high >= p->cap_entries) {
        size_t cap = p->cap_entries * 2;
        struct entry *entries = (struct entry *)realloc(p->entries,
                                                        cap * sizeof(struct entry));
        if (!entries) return -1;
        p->entries = entries;
        p->cap_entries = cap;
    }
    /* Keep the hash table roomy relative to live entries plus the new one. */
    if ((p->etab_mask + 1) < (p->live_entries + 1) * 2)
        return etab_grow(p);
    return 0;
}

static struct entry *find_entry(struct pool *p, uint32_t ticket) {
    size_t h = etab_find(p, ticket);
    return h == (size_t)-1 ? NULL : &p->entries[p->etab[h]];
}

/*
 * Hold one rectangle. scope namespaces flat source indices across
 * independent submissions. Returns the new ticket, or -2 when the union
 * of cells would exceed capacity. On failure nothing is retained.
 */
int64_t pool_hold(void *handle, const int32_t *source, size_t stride,
                  int32_t row, int32_t col, int32_t height, int32_t width,
                  uint64_t scope) {
    struct pool *p = (struct pool *)handle;
    size_t total = (size_t)height * (size_t)width;
    uint32_t *index = (uint32_t *)malloc(total * sizeof(uint32_t));
    if (!index) return -2;

    /* First pass: count cells not yet retained and enforce the quota. */
    size_t fresh = 0;
    for (int32_t i = 0; i < height; ++i) {
        size_t base = ((size_t)row + (size_t)i) * stride + (size_t)col;
        for (int32_t j = 0; j < width; ++j) {
            uint64_t key = (scope << 32) | (uint64_t)(base + (size_t)j);
            if (cell_slot(p, key) == p->n_cells)
                ++fresh;
        }
    }
    if (p->used + fresh > p->capacity) {
        free(index);
        return -2;
    }
    if (reserve_cells(p, p->n_cells + fresh) || reserve_entries(p)) {
        free(index);
        return -2;
    }

    /* Second pass: snapshot fresh cells, take one reference per cell. */
    size_t pos = 0;
    for (int32_t i = 0; i < height; ++i) {
        size_t base = ((size_t)row + (size_t)i) * stride + (size_t)col;
        for (int32_t j = 0; j < width; ++j) {
            size_t flat = base + (size_t)j;
            uint64_t key = (scope << 32) | (uint64_t)flat;
            size_t slot = cell_slot(p, key);
            if (slot == p->n_cells) {
                slot = p->n_cells++;
                struct cell *c = &p->cells[slot];
                c->key = key;
                c->value = source[flat];
                c->refs = 0;
                ++p->used;
                size_t h = table_probe(p, key);
                p->table[h] = (uint64_t)slot + 1;  /* never a tombstone */
            }
            p->cells[slot].refs += 1;
            index[pos++] = (uint32_t)slot;
        }
    }
    uint32_t ticket = p->next_ticket++;
    size_t entry_slot = p->entry_high++;
    struct entry *e = &p->entries[entry_slot];
    e->ticket = ticket;
    e->length = (uint32_t)total;
    e->index = index;
    size_t eh = etab_insert_slot(p, ticket);
    p->etab[eh] = (uint32_t)entry_slot;
    ++p->live_entries;
    return (int64_t)ticket;
}

/* Copy the snapshot of one ticket, row by row, into out. */
int pool_read(void *handle, uint32_t ticket, int32_t *out) {
    struct pool *p = (struct pool *)handle;
    struct entry *e = find_entry(p, ticket);
    if (!e) return -1;
    for (uint32_t i = 0; i < e->length; ++i)
        out[i] = p->cells[e->index[i]].value;
    return (int)e->length;
}

/* Acknowledge one ticket, dropping exactly its references. */
int pool_release(void *handle, uint32_t ticket) {
    struct pool *p = (struct pool *)handle;
    size_t eh = etab_find(p, ticket);
    if (eh == (size_t)-1)
        return -1;
    size_t entry_slot = p->etab[eh];
    struct entry *e = &p->entries[entry_slot];
    for (uint32_t k = 0; k < e->length; ++k) {
        uint32_t cell_slot_idx = e->index[k];
        struct cell *c = &p->cells[cell_slot_idx];
        if (--c->refs != 0)
            continue;
        /* O(1) tombstone: the cell slot stays allocated so every other
         * ticket's stored index stays valid; the hash probe skips it. */
        size_t h = table_probe(p, c->key);
        p->table[h] = TOMB_SLOT;
        --p->used;
    }
    free(e->index);
    e->index = NULL;
    e->length = 0;
    --p->live_entries;
    /* O(1) tombstone in the ticket table; the entry slot stays allocated. */
    p->etab[eh] = TOMB_ENTRY;
    return 0;
}

uint64_t pool_used(void *handle) {
    return ((struct pool *)handle)->used;
}

uint64_t pool_native_calls(void *handle) {
    return ((struct pool *)handle)->native_calls;
}

int pool_ticket_length(void *handle, uint32_t ticket) {
    struct entry *e = find_entry((struct pool *)handle, ticket);
    return e ? (int)e->length : -1;
}

int pool_release_one(void *handle, uint32_t ticket) {
    return pool_release(handle, ticket);
}

/*
 * One crossing per submission: score every rectangle and immediately
 * retain each positive-score snapshot through the deduplicating pool.
 * Geometry arrives as five parallel int32 arrays to avoid any Python
 * flattening. scores[i] and tickets[i] are written in request order;
 * ticket is 0 for clear and for busy requests. The crossing counter on
 * the pool advances exactly once per non-empty submission.
 */
void pool_submit(void *handle, const int32_t *source, size_t stride,
                 const int32_t *rows, const int32_t *cols,
                 const int32_t *heights, const int32_t *widths,
                 const int32_t *limits, size_t count, uint64_t scope,
                 uint32_t *scores, uint32_t *tickets) {
    struct pool *p = (struct pool *)handle;
    p->native_calls += 1;
    for (size_t q = 0; q < count; ++q) {
        int32_t row = rows[q];
        int32_t col = cols[q];
        int32_t height = heights[q];
        int32_t width = widths[q];
        int32_t limit = limits[q];
        uint32_t score = 0;
        for (int32_t i = 0; i < height; ++i) {
            const int32_t *line = source + ((size_t)row + (size_t)i) * stride
                                  + (size_t)col;
            for (int32_t j = 0; j < width; ++j) {
                int64_t v = line[j];
                if (v > (int64_t)limit || v < -(int64_t)limit)
                    ++score;
            }
        }
        scores[q] = score;
        tickets[q] = 0;
        if (score) {
            int64_t ticket = pool_hold(p, source, stride, row, col,
                                      height, width, scope);
            if (ticket > 0)
                tickets[q] = (uint32_t)ticket;
        }
    }
}
