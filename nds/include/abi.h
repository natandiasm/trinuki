/* What a game's converted code and the program that runs it agree on. The names in the second half are the ones
   arm-recomp-core writes into the C it makes; what they do is ours.

   Both processors only change hands (a slice of time ends, an interrupt is taken) where a branch is taken, and so does the
   interpreter: a game runs the same, instruction for instruction, converted or not. */
#pragma once
#include <stdint.h>
#include "runtime_arm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DS_ABI 1
#define DS_DEEPEST 256 /* calls inside of calls, on the host's stack: past it they unwind and go on */

/* instructions one after another, made into one function. It is only run while memory still holds `code`. */
typedef struct {
  uint32_t start, end;
  uint8_t core; /* 0: the ARM9, 1: the ARM7 */
  uint8_t thumb;
  uint32_t entry_count;
  const uint32_t* entries; /* where it can be entered, `start` among them */
  const void* code;
  void (*run)(void);
} DsChunk;

typedef struct {
  uint32_t abi;
  char rom[65]; /* the SHA-256 of the file it was made from */
  uint32_t count;
  const DsChunk* chunks;
} DsModule;

typedef struct {
  ArmCpuState cpu;
  uint8_t** read;  /* by 4 KB of address: where it is, or null for what is not plain memory */
  uint8_t** write; /* the same, null also where converted code lies */
  int64_t left;    /* cycles of this slice */
  uint16_t unwind; /* every function returns */
  uint16_t fell;   /* the last one ended without a branch: no slice ends here */
  uint16_t calling;
  uint16_t depth;
  uint32_t returns[DS_DEEPEST + 2];
} DsCore;

extern DsCore ds_core[2];
const DsModule* ds_module(void); /* the one thing a game's library shows */

uint32_t ds_read8(int core, uint32_t address);
uint32_t ds_read16(int core, uint32_t address);
uint32_t ds_read32(int core, uint32_t address);
void ds_write8(int core, uint32_t address, uint32_t value);
void ds_write16(int core, uint32_t address, uint32_t value);
void ds_write32(int core, uint32_t address, uint32_t value);
uint32_t ds_cp15_read(int core, uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2);
void ds_cp15_write(int core, uint32_t cp, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2, uint32_t value);
void ds_call(int core);
void ds_software_interrupt(int core);
void ds_step(int core); /* what converted code leaves to the runtime, from where the processor is */
void ds_undefined(int core, uint32_t pc);
void ds_exception_return(int core, uint32_t target);
void ds_set_cpsr(int core, uint32_t value);
uint32_t* ds_spsr(int core);
uint32_t* ds_user_register(int core, uint32_t index);

#ifdef DS_CORE /* in converted code: 0 or 1 */

#define DS ds_core[DS_CORE]
#define g_cpu DS.cpu
#define DS_LIKELY(x) __builtin_expect(!!(x), 1)

typedef uint16_t __attribute__((may_alias)) ds_half;
typedef uint32_t __attribute__((may_alias)) ds_word;

static inline uint32_t bus_read_u8(uint32_t a) {
  const uint8_t* p = DS.read[a >> 12];
  return DS_LIKELY(p) ? p[a & 0xFFF] : ds_read8(DS_CORE, a);
}
static inline uint32_t bus_read_u16(uint32_t a) {
  const uint8_t* p = DS.read[a >> 12];
  return DS_LIKELY(p) ? *(const ds_half*)(p + (a & 0xFFE)) : ds_read16(DS_CORE, a);
}
static inline uint32_t bus_read_u32(uint32_t a) {
  const uint8_t* p = DS.read[a >> 12];
  return DS_LIKELY(p) ? *(const ds_word*)(p + (a & 0xFFC)) : ds_read32(DS_CORE, a);
}
static inline void bus_write_u8(uint32_t a, uint8_t v) {
  uint8_t* p = DS.write[a >> 12];
  /* video memory takes no single bytes */
  if (DS_LIKELY(p) && a - 0x05000000u >= 0x03000000u) p[a & 0xFFF] = v;
  else ds_write8(DS_CORE, a, v);
}
static inline void bus_write_u16(uint32_t a, uint16_t v) {
  uint8_t* p = DS.write[a >> 12];
  if (DS_LIKELY(p)) *(ds_half*)(p + (a & 0xFFE)) = v;
  else ds_write16(DS_CORE, a, v);
}
static inline void bus_write_u32(uint32_t a, uint32_t v) {
  uint8_t* p = DS.write[a >> 12];
  if (DS_LIKELY(p)) *(ds_word*)(p + (a & 0xFFC)) = v;
  else ds_write32(DS_CORE, a, v);
}

/* flags and shifts */
static inline uint32_t cpsr_c(void) { return (g_cpu.cpsr >> 29) & 1u; }
static inline void ds_nzcv(uint32_t r, uint32_t c, uint32_t v) {
  g_cpu.cpsr = (g_cpu.cpsr & 0x0FFFFFFFu) | (r & CPSR_N_BIT) | (r == 0 ? CPSR_Z_BIT : 0) | (c ? CPSR_C_BIT : 0) | (v ? CPSR_V_BIT : 0);
}
static inline void arm_set_nz(uint32_t r) {
  g_cpu.cpsr = (g_cpu.cpsr & 0x3FFFFFFFu) | (r & CPSR_N_BIT) | (r == 0 ? CPSR_Z_BIT : 0);
}
static inline void arm_set_nzc_logic(uint32_t r, uint32_t c) {
  g_cpu.cpsr = (g_cpu.cpsr & 0x1FFFFFFFu) | (r & CPSR_N_BIT) | (r == 0 ? CPSR_Z_BIT : 0) | (c ? CPSR_C_BIT : 0);
}
static inline void arm_set_nzcv_add(uint32_t a, uint32_t b, uint32_t r) { ds_nzcv(r, r < a, (~(a ^ b) & (a ^ r)) >> 31); }
static inline void arm_set_nzcv_adc(uint32_t a, uint32_t b, uint32_t c, uint32_t r) {
  ds_nzcv(r, (uint32_t)(((uint64_t)a + b + c) >> 32), (~(a ^ b) & (a ^ r)) >> 31);
}
static inline void arm_set_nzcv_sub(uint32_t a, uint32_t b, uint32_t r) { ds_nzcv(r, a >= b, ((a ^ b) & (a ^ r)) >> 31); }
static inline void arm_set_nzcv_sbc(uint32_t a, uint32_t b, uint32_t c, uint32_t r) {
  ds_nzcv(r, (uint64_t)a >= (uint64_t)b + (1u - c), ((a ^ b) & (a ^ r)) >> 31);
}
/* conditions, by their number */
#define DS_N (g_cpu.cpsr >> 31)
#define DS_Z (g_cpu.cpsr & CPSR_Z_BIT)
#define DS_C (g_cpu.cpsr & CPSR_C_BIT)
#define DS_V (g_cpu.cpsr & CPSR_V_BIT)
#define DS_GE (!((g_cpu.cpsr ^ (g_cpu.cpsr << 3)) >> 31))
#define DS_COND_0 DS_Z
#define DS_COND_1 !DS_Z
#define DS_COND_2 DS_C
#define DS_COND_3 !DS_C
#define DS_COND_4 DS_N
#define DS_COND_5 !DS_N
#define DS_COND_6 DS_V
#define DS_COND_7 !DS_V
#define DS_COND_8 (DS_C && !DS_Z)
#define DS_COND_9 (!DS_C || DS_Z)
#define DS_COND_a DS_GE
#define DS_COND_b !DS_GE
#define DS_COND_c (!DS_Z && DS_GE)
#define DS_COND_d (DS_Z || !DS_GE)
static inline uint32_t runtime_clz(uint32_t v) { return v ? (uint32_t)__builtin_clz(v) : 32u; }

/* from one function to another */
typedef struct { const void* unused; uint32_t unused2, target; const void* unused3; } NdsLinkSlot;

/* no slice ends in the middle: only where a branch is taken */
#define runtime_should_yield() 0
static inline void runtime_tick(uint32_t cycles) { DS.left -= cycles; }
static inline int runtime_unwinding(void) { return DS.unwind; }
static inline int runtime_slice_yield(void) { return DS.left <= 0; }
static inline void runtime_call_push_return(uint32_t pc) {
  DS.calling = 1;
  DS.returns[DS.depth + 1] = pc | ((g_cpu.cpsr >> 5) & 1u);
}
static inline void runtime_call_cancel_return(uint32_t pc) { (void)pc; }
/* a return to who called: the host's own. Its slice may end here as well */
static inline int runtime_call_should_return(uint32_t pc) {
  if (DS.depth == 0 || DS.returns[DS.depth] != ((pc & ~1u) | ((g_cpu.cpsr >> 5) & 1u))) return 0;
  if (DS.left <= 0) DS.unwind = 1;
  else --DS.depth;
  return 1;
}
/* a jump only leaves its function (where to is in the PC already): the loop that ran it goes on from there, so jumps from
   one to the next take nothing of the host's stack */
static inline void runtime_dispatch(uint32_t target) {
  (void)target;
  if (DS.calling) DS.calling = 0, ds_call(DS_CORE);
}
#define runtime_dispatch_with_exchange(target) runtime_dispatch(target)
#define runtime_link_call(slot) runtime_dispatch((slot)->target)
#define runtime_link_branch(slot) runtime_dispatch((slot)->target)

#define runtime_swi(number) ds_software_interrupt(DS_CORE)
#define runtime_unimplemented_op(name, pc) ds_undefined(DS_CORE, pc)
#define runtime_exception_return(target) ds_exception_return(DS_CORE, target)
#define runtime_restore_cpsr_from_spsr() ds_set_cpsr(DS_CORE, *ds_spsr(DS_CORE))
#define runtime_read_user_reg(r) (*ds_user_register(DS_CORE, r))
#define runtime_write_user_reg(r, v) (*ds_user_register(DS_CORE, r) = (v))
#define runtime_mrs_spsr() (*ds_spsr(DS_CORE))
#define runtime_coproc_read(cp, op1, crn, crm, op2) ds_cp15_read(DS_CORE, cp, op1, crn, crm, op2)
#define runtime_coproc_write(cp, op1, crn, crm, op2, v) ds_cp15_write(DS_CORE, cp, op1, crn, crm, op2, v)
#define runtime_coproc_cdp(cp, op1, crn, crm, op2) ((void)0)

static inline uint32_t ds_psr_bytes(uint32_t mask) {
  return (mask & 1u ? 0xFFu : 0u) | (mask & 2u ? 0xFF00u : 0u) | (mask & 4u ? 0xFF0000u : 0u) | (mask & 8u ? 0xFF000000u : 0u);
}
static inline void runtime_msr_cpsr(uint32_t v, uint32_t mask) {
  uint32_t bytes = ds_psr_bytes(mask);
  if ((g_cpu.cpsr & 0x1Fu) == 0x10u) bytes &= 0xFF000000u;
  ds_set_cpsr(DS_CORE, (g_cpu.cpsr & ~bytes) | (v & bytes));
}
static inline void runtime_msr_spsr(uint32_t v, uint32_t mask) {
  uint32_t* spsr = ds_spsr(DS_CORE);
  const uint32_t bytes = ds_psr_bytes(mask);
  *spsr = (*spsr & ~bytes) | (v & bytes);
}

#endif

#ifdef __cplusplus
}
#endif
