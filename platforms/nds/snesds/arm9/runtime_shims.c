// DS-side pieces the desktop host or toolchain normally provides.
//  - RtlApuLock/Unlock: desktop guards the APU against its audio thread; the DS has one thread.
//  - __atomic_*: ARMv5 has no LDREX/STREX, so GCC calls out. With one CPU and no
//    preemptive threads, briefly masking IRQs makes these atomic.
//  - audio_trace_*: desktop debug tracer (support/audio_trace.c is not built).
#include <nds.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

#define ATOMIC_BEGIN int ards_old_ime = enterCriticalSection()
#define ATOMIC_END leaveCriticalSection(ards_old_ime)

uint64_t __atomic_load_8(const volatile void *p, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    uint64_t v = *(const volatile uint64_t *)p;
    ATOMIC_END;
    return v;
}

void __atomic_store_8(volatile void *p, uint64_t v, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    *(volatile uint64_t *)p = v;
    ATOMIC_END;
}

uint64_t __atomic_fetch_add_8(volatile void *p, uint64_t v, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    uint64_t old = *(volatile uint64_t *)p;
    *(volatile uint64_t *)p = old + v;
    ATOMIC_END;
    return old;
}

uint32_t __atomic_fetch_add_4(volatile void *p, uint32_t v, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    uint32_t old = *(volatile uint32_t *)p;
    *(volatile uint32_t *)p = old + v;
    ATOMIC_END;
    return old;
}

uint32_t __atomic_fetch_sub_4(volatile void *p, uint32_t v, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    uint32_t old = *(volatile uint32_t *)p;
    *(volatile uint32_t *)p = old - v;
    ATOMIC_END;
    return old;
}

bool __atomic_compare_exchange_4(volatile void *p, void *expected, uint32_t desired,
                                 bool weak, int success, int failure)
{
    (void)weak; (void)success; (void)failure;
    ATOMIC_BEGIN;
    uint32_t cur = *(volatile uint32_t *)p;
    bool ok = cur == *(uint32_t *)expected;
    if (ok) *(volatile uint32_t *)p = desired;
    else *(uint32_t *)expected = cur;
    ATOMIC_END;
    return ok;
}

bool __atomic_compare_exchange_8(volatile void *p, void *expected, uint64_t desired,
                                 bool weak, int success, int failure)
{
    (void)weak; (void)success; (void)failure;
    ATOMIC_BEGIN;
    uint64_t cur = *(volatile uint64_t *)p;
    bool ok = cur == *(uint64_t *)expected;
    if (ok) *(volatile uint64_t *)p = desired;
    else *(uint64_t *)expected = cur;
    ATOMIC_END;
    return ok;
}

bool __atomic_test_and_set(volatile void *p, int order)
{
    (void)order;
    ATOMIC_BEGIN;
    bool old = *(volatile uint8_t *)p != 0;
    *(volatile uint8_t *)p = 1;
    ATOMIC_END;
    return old;
}

int audio_trace_enabled(void) { return 0; }
void audio_trace_reset(void) {}
void audio_trace_set_producer(int producer) { (void)producer; }
void audio_trace_on_reg_write(uint8_t address, uint8_t value) { (void)address; (void)value; }
void audio_trace_on_cpu_port_apply(uint8_t port, uint8_t value) { (void)port; (void)value; }
void audio_trace_on_spc_port_read(uint8_t port, uint8_t value) { (void)port; (void)value; }
uint64_t audio_trace_wall_ns(void) { return 0; }
int audio_trace_dump_jsonl(const char *path) { (void)path; return 0; }
void audio_trace_on_sample(int16_t left, int16_t right, int dropped, uint32_t ring_fill)
{ (void)left; (void)right; (void)dropped; (void)ring_fill; }
void audio_trace_on_pace(int consumer_active, uint32_t baseline_cycles) { (void)consumer_active; (void)baseline_cycles; }
void audio_trace_on_cpu_port_write_at(uint8_t port, uint8_t value, uint32_t source_block, const char *function_name)
{ (void)port; (void)value; (void)source_block; (void)function_name; }
