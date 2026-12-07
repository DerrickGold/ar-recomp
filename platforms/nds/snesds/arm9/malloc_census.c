// Test builds (-DARDS_MALLOC_CENSUS, linked with ARDS_LDFLAGS="-Wl,--wrap=malloc,--wrap=calloc,
// --wrap=realloc,--wrap=free"): records every heap request of 4 KB or more (size, caller,
// still live) and the live/peak totals, for the 4 MB memory census (snesds/tools/coverage_report.py's
// companion). Read g_ards_malloc_census with the runner's --dump.
#ifdef ARDS_MALLOC_CENSUS
#include <stddef.h>
#include <stdint.h>
#include <malloc.h>
#include <string.h>

void *__real_malloc(size_t), *__real_calloc(size_t, size_t), *__real_realloc(void *, size_t);
void __real_free(void *);

typedef struct { uint32_t size, caller, ptr, live; } Big;
struct {
    uint32_t magic, live, peak, nbig;
    Big big[1024];
} g_ards_malloc_census = {0xA4DA4A11u};

static void Note(void *p, size_t n, uint32_t caller)
{
    if (!p) return;
    const size_t u = malloc_usable_size(p);
    g_ards_malloc_census.live += u;
    if (g_ards_malloc_census.live > g_ards_malloc_census.peak) g_ards_malloc_census.peak = g_ards_malloc_census.live;
    if (n >= 4096 && g_ards_malloc_census.nbig < 1024)
        g_ards_malloc_census.big[g_ards_malloc_census.nbig++] = (Big){(uint32_t)n, caller, (uint32_t)p, 1};
}
static void Forget(void *p)
{
    if (!p) return;
    g_ards_malloc_census.live -= malloc_usable_size(p);
    for (uint32_t i = 0; i < g_ards_malloc_census.nbig; ++i)
        if (g_ards_malloc_census.big[i].ptr == (uint32_t)p && g_ards_malloc_census.big[i].live) { g_ards_malloc_census.big[i].live = 0; break; }
}
void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p && n >= (1u << 20)) memset(p, 0xA5, n);  // so stack depth can be read back
    Note(p, n, (uint32_t)__builtin_return_address(0)); return p; }
void *__wrap_calloc(size_t a, size_t b) { void *p = __real_calloc(a, b); Note(p, a * b, (uint32_t)__builtin_return_address(0)); return p; }
void *__wrap_realloc(void *o, size_t n) { Forget(o); void *p = __real_realloc(o, n); Note(p, n, (uint32_t)__builtin_return_address(0)); return p; }
void __wrap_free(void *p) { Forget(p); __real_free(p); }
#endif
