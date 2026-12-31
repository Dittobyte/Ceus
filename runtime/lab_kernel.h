// Included at the end of runtime/kernel.c: what a frozen world (runtime/lab_freeze.c) needs of the kernel's own state.
// The lab thread can't use the kernel's locks while the other threads are stopped, so the saving part allocates nothing.
#pragma once

typedef struct {
    uint32_t handle, type, object, signaled;  // object: equal for two handles of one object
    uint64_t a, b, c;                         // a thread: id, TLS, stack; shared / transfer memory: address, size
    int32_t prio, core, is_main;
} FrozenHandle;

typedef struct {
    uint64_t heap_size, tls_next, next_thread_id, phys_mapped, nregions, nhandles;
    Region regions[1024];
    FrozenHandle handles[MAX_HANDLES];
} FrozenKernel;

uint64_t kernel_frozen_size(void) { return sizeof(FrozenKernel); }

// Holds the kernel still: the caller stops the other threads after this, so none of them has the locks
void kernel_frozen_lock(void) { pthread_mutex_lock(&g_klock); pthread_mutex_lock(&g_mlock); }
void kernel_frozen_unlock(void) { pthread_mutex_unlock(&g_mlock); pthread_mutex_unlock(&g_klock); }

// (locked) game threads other than this one that don't wait in the kernel; the first one's entry and place
int kernel_frozen_busy(uint64_t *entry, uint64_t *lr) {
    int n = 0;
    for (KThread *t = g_threads; t; t = t->anext) {
        if (t == t_cur || !t->started || t->finished || t->wait_kind != WAIT_NONE || t->in_sync_wait) continue;
        if (!n++) *entry = t->entry, *lr = t->cpu.x[30];
    }
    return n;
}

void kernel_frozen_save(void *out) {  // (locked)
    FrozenKernel *f = out;
    f->heap_size = heap_size, f->tls_next = tls_next, f->next_thread_id = next_thread_id, f->phys_mapped = phys_mapped;
    f->nregions = nregions;
    memcpy(f->regions, regions, sizeof regions);
    f->nhandles = 0;
    for (int i = 1; i < MAX_HANDLES; i++) {
        KObject *o = handles[i];
        if (!o) continue;
        FrozenHandle *h = &f->handles[f->nhandles++];
        *h = (FrozenHandle){.handle = i, .type = o->type, .object = i, .signaled = o->signaled};
        for (int k = 1; k < i; k++) if (handles[k] == o) { h->object = k; break; }
        if (o->type == KOBJ_THREAD) {
            KThread *t = (KThread *)o;
            h->a = t->id, h->b = t->tlr, h->c = t->cpu.sp;
            h->prio = t->prio, h->core = t->core, h->is_main = t == t_cur;
        } else if (o->type == KOBJ_SHMEM) h->a = ((KSharedMem *)o)->guest_addr, h->b = ((KSharedMem *)o)->size;
        else if (o->type == KOBJ_TMEM) h->a = ((KTransferMem *)o)->addr, h->b = ((KTransferMem *)o)->size;
    }
}

int kernel_frozen_spans(const void *in, uint64_t *addr, uint64_t *size, int max) {
    const FrozenKernel *f = in;
    int n = 0;
    for (uint64_t i = 0; i < f->nregions && n < max; i++, n++) addr[n] = f->regions[i].addr, size[n] = f->regions[i].size;
    return n;
}

// In a new process, before any game thread. Returns the main thread, to be started with kernel_frozen_start. The other
// threads exist (their handles and ids are in guest memory) and never run; sessions are left out: a request on one
// fails with "invalid handle".
KThread *kernel_frozen_load(const void *in) {
    const FrozenKernel *f = in;
    if (f->nregions > 1024 || f->nhandles >= MAX_HANDLES) return NULL;
    KThread *main_thread = NULL;
    heap_size = f->heap_size, tls_next = f->tls_next, next_thread_id = f->next_thread_id, phys_mapped = f->phys_mapped;
    nregions = (int)f->nregions;
    memcpy(regions, f->regions, sizeof regions);
    memset(handles, 0, sizeof handles);
    for (uint64_t i = 0; i < f->nhandles; i++) {
        const FrozenHandle *h = &f->handles[i];
        if (h->handle >= MAX_HANDLES || h->object > h->handle) return NULL;
        KObject *o = h->object != h->handle ? handles[h->object] : NULL;
        if (!o && h->type == KOBJ_THREAD) {
            KThread *t = calloc(1, sizeof *t);
            pthread_cond_init(&t->cond, NULL);
            t->id = h->a, t->tlr = h->b, t->prio = h->prio, t->core = h->core, t->handle = 0x100 + h->handle;
            t->cpu.sp = h->c, t->cpu.excl_addr = ~0ull, t->cpu.thread = t;
            t->cpu.tpidrro = t->tlr, t->cpu.tpidr = t->tlr + 0x200;
            t->is_main = h->is_main;
            t->anext = g_threads, g_threads = t;
            if (h->is_main) main_thread = t;
            o = &t->obj;
        } else if (!o && h->type == KOBJ_SHMEM) {
            KSharedMem *s = calloc(1, sizeof *s);
            s->guest_addr = h->a, s->size = h->b;
            o = &s->obj;
        } else if (!o && h->type == KOBJ_TMEM) {
            KTransferMem *t = calloc(1, sizeof *t);
            t->addr = h->a, t->size = h->b;
            o = &t->obj;
        } else if (!o && h->type == KOBJ_EVENT) o = calloc(1, sizeof *o);
        if (!o) continue;
        o->type = h->type, o->signaled = h->signaled;
        o->refs++;
        handles[h->handle] = o;
    }
    return main_thread;
}

void kernel_frozen_start(KThread *t, uint64_t entry) {
    t->entry = entry;
    thread_start(t);
}
