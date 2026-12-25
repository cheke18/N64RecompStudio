#include "n64_mmio.h"
#ifndef __RECOMP_H__
#define __RECOMP_H__

#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <fenv.h>
#include <assert.h>

// Compiler definition to disable inter-procedural optimization, allowing multiple functions to be in a single file without breaking interposition.
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__INTEL_COMPILER)
    // MSVC's __declspec(noinline) seems to disable inter-procedural optimization entirely, so it's all that's needed.
    #define RECOMP_FUNC __declspec(noinline)
    
    // Use MSVC's fenv_access pragma.
    #define SET_FENV_ACCESS() _Pragma("fenv_access(on)")
#elif defined(__clang__)
    // Clang has no dedicated IPO attribute, so we use a combination of other attributes to give the desired behavior.
    // The inline keyword allows multiple definitions during linking, and extern forces clang to emit an externally visible definition.
    // Weak forces Clang to not perform any IPO as the symbol can be interposed, which prevents actual inlining due to the inline keyword.
    // Add noinline on for good measure, which doesn't conflict with the inline keyword as they have different meanings.
    #define RECOMP_FUNC extern inline __attribute__((weak,noinline))

    // Use the standard STDC FENV_ACCESS pragma.
    #define SET_FENV_ACCESS() _Pragma("STDC FENV_ACCESS ON")
#elif defined(__GNUC__) && !defined(__INTEL_COMPILER)
    // Use GCC's attribute for disabling inter-procedural optimizations. Also enable the rounding-math compiler flag to disable
    // constant folding so that arithmetic respects the floating point environment. This is needed because gcc doesn't implement
    // any FENV_ACCESS pragma.
    #define RECOMP_FUNC __attribute__((noipa, optimize("rounding-math")))

    // There's no FENV_ACCESS pragma in gcc, so this can be empty.
    #define SET_FENV_ACCESS()
#else
    #error "No RECOMP_FUNC definition for this compiler"
#endif

// Implementation of 64-bit multiply and divide instructions
#if defined(__SIZEOF_INT128__)

static inline void DMULT(int64_t a, int64_t b, int64_t* lo64, int64_t* hi64) {
    __int128 full128 = ((__int128)a) * ((__int128)b);

    *hi64 = (int64_t)(full128 >> 64);
    *lo64 = (int64_t)(full128 >> 0);
}

static inline void DMULTU(uint64_t a, uint64_t b, uint64_t* lo64, uint64_t* hi64) {
    unsigned __int128 full128 = ((unsigned __int128)a) * ((unsigned __int128)b);

    *hi64 = (uint64_t)(full128 >> 64);
    *lo64 = (uint64_t)(full128 >> 0);
}

#elif defined(_MSC_VER)

#include <intrin.h>
#pragma intrinsic(_mul128)
#pragma intrinsic(_umul128)

static inline void DMULT(int64_t a, int64_t b, int64_t* lo64, int64_t* hi64) {
    *lo64 = _mul128(a, b, hi64);
}

static inline void DMULTU(uint64_t a, uint64_t b, uint64_t* lo64, uint64_t* hi64) {
    *lo64 = _umul128(a, b, hi64);
}

#else
#error "128-bit integer type not found"
#endif

// Dividir entre 0 no detiene la CPU de la consola (LO = -1 o 1, HI = dividendo); en el PC cerraba el hilo del juego
// (NBA Live 2000). Los `div` / `divu` de 32 bits ya los protege el exportador
static inline void DDIV(int64_t a, int64_t b, int64_t* quot, int64_t* rem) {
    if (b == 0) { *quot = a < 0 ? 1 : -1; *rem = a; return; }
    int overflow = ((uint64_t)a == 0x8000000000000000ull) && (b == -1ll);
    *quot = overflow ? a : (a / b);
    *rem = overflow ? 0 : (a % b);
}

static inline void DDIVU(uint64_t a, uint64_t b, uint64_t* quot, uint64_t* rem) {
    if (b == 0) { *quot = ~0ull; *rem = a; return; }
    *quot = a / b;
    *rem = a % b;
}

typedef uint64_t gpr;

#define SIGNED(val) \
    ((int64_t)(val))

#define ADD32(a, b) \
    ((gpr)(int32_t)((a) + (b)))

#define SUB32(a, b) \
    ((gpr)(int32_t)((a) - (b)))

#define MEM_W(offset, reg) n64_mem_read32(rdram, (uint64_t)((reg) + (offset)))
#define MEM_WU(offset, reg) ((uint32_t)n64_mem_read32(rdram, (uint64_t)((reg) + (offset))))
#define MEM_H(offset, reg) n64_mem_read16(rdram, (uint64_t)((reg) + (offset)))
#define MEM_HU(offset, reg) ((uint16_t)n64_mem_read16(rdram, (uint64_t)((reg) + (offset))))
#define MEM_B(offset, reg) n64_mem_read8(rdram, (uint64_t)((reg) + (offset)))
#define MEM_BU(offset, reg) ((uint8_t)n64_mem_read8(rdram, (uint64_t)((reg) + (offset))))

// Traduce la direccion como el resto de escrituras: el arranque de Mario Tennis borra la RAM con sd por KSEG1 (0xA0000000)
#define SD(val, offset, reg) { \
    n64_mem_write32(rdram, (uint64_t)((reg) + (offset) + 4), (uint32_t)((gpr)(val) >> 0)); \
    n64_mem_write32(rdram, (uint64_t)((reg) + (offset) + 0), (uint32_t)((gpr)(val) >> 32)); \
}

static inline uint64_t load_doubleword(uint8_t* rdram, gpr reg, gpr offset) {
    uint64_t ret = 0;
    uint64_t lo = (uint64_t)(uint32_t)MEM_W(reg, offset + 4);
    uint64_t hi = (uint64_t)(uint32_t)MEM_W(reg, offset + 0);
    ret = (lo << 0) | (hi << 32);
    return ret;
}

#define LD(offset, reg) \
    load_doubleword(rdram, offset, reg)

static inline gpr do_lwl(uint8_t* rdram, gpr initial_value, gpr offset, gpr reg) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Load the aligned word
    gpr word_address = address & ~0x3;
    uint32_t loaded_value = MEM_W(0, word_address);

    // Mask the existing value and shift the loaded value appropriately
    gpr misalignment = address & 0x3;
    gpr masked_value = initial_value & (gpr)(uint32_t)~(0xFFFFFFFFu << (misalignment * 8));
    loaded_value <<= (misalignment * 8);

    // Cast to int32_t to sign extend first
    return (gpr)(int32_t)(masked_value | loaded_value);
}

static inline gpr do_lwr(uint8_t* rdram, gpr initial_value, gpr offset, gpr reg) {
    // Calculate the overall address
    gpr address = (offset + reg);
    
    // Load the aligned word
    gpr word_address = address & ~0x3;
    uint32_t loaded_value = MEM_W(0, word_address);

    // Mask the existing value and shift the loaded value appropriately
    gpr misalignment = address & 0x3;
    gpr masked_value = initial_value & (gpr)(uint32_t)~(0xFFFFFFFFu >> (24 - misalignment * 8));
    loaded_value >>= (24 - misalignment * 8);

    // Cast to int32_t to sign extend first
    return (gpr)(int32_t)(masked_value | loaded_value);
}

static inline void do_swl(uint8_t* rdram, gpr offset, gpr reg, gpr val) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Get the initial value of the aligned word
    gpr word_address = address & ~0x3;
    uint32_t initial_value = MEM_W(0, word_address);

    // Mask the initial value and shift the input value appropriately
    gpr misalignment = address & 0x3;
    uint32_t masked_initial_value = initial_value & ~(0xFFFFFFFFu >> (misalignment * 8));
    uint32_t shifted_input_value = ((uint32_t)val) >> (misalignment * 8);
    n64_mem_write32(rdram, (uint64_t)((word_address) + (0)), (masked_initial_value | shifted_input_value));
}

static inline void do_swr(uint8_t* rdram, gpr offset, gpr reg, gpr val) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Get the initial value of the aligned word
    gpr word_address = address & ~0x3;
    uint32_t initial_value = MEM_W(0, word_address);

    // Mask the initial value and shift the input value appropriately
    gpr misalignment = address & 0x3;
    uint32_t masked_initial_value = initial_value & ~(0xFFFFFFFFu << (24 - misalignment * 8));
    uint32_t shifted_input_value = ((uint32_t)val) << (24 - misalignment * 8);
    n64_mem_write32(rdram, (uint64_t)((word_address) + (0)), (masked_initial_value | shifted_input_value));
}

static inline gpr do_ldl(uint8_t* rdram, gpr initial_value, gpr offset, gpr reg) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Load the aligned dword
    gpr dword_address = address & ~0x7;
    uint64_t loaded_value = load_doubleword(rdram, 0, dword_address);

    // Mask the existing value and shift the loaded value appropriately
    gpr misalignment = address & 0x7;
    gpr masked_value = initial_value & ~(0xFFFFFFFFFFFFFFFFu << (misalignment * 8));
    loaded_value <<= (misalignment * 8);

    return masked_value | loaded_value;
}

static inline gpr do_ldr(uint8_t* rdram, gpr initial_value, gpr offset, gpr reg) {
    // Calculate the overall address
    gpr address = (offset + reg);
    
    // Load the aligned dword
    gpr dword_address = address & ~0x7;
    uint64_t loaded_value = load_doubleword(rdram, 0, dword_address);

    // Mask the existing value and shift the loaded value appropriately
    gpr misalignment = address & 0x7;
    gpr masked_value = initial_value & ~(0xFFFFFFFFFFFFFFFFu >> (56 - misalignment * 8));
    loaded_value >>= (56 - misalignment * 8);

    return masked_value | loaded_value;
}

static inline void do_sdl(uint8_t* rdram, gpr offset, gpr reg, gpr val) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Get the initial value of the aligned dword
    gpr dword_address = address & ~0x7;
    uint64_t initial_value = load_doubleword(rdram, 0, dword_address);

    // Mask the initial value and shift the input value appropriately
    gpr misalignment = address & 0x7;
    uint64_t masked_initial_value = initial_value & ~(0xFFFFFFFFFFFFFFFFu >> (misalignment * 8));
    uint64_t shifted_input_value = val >> (misalignment * 8);

    uint64_t ret = masked_initial_value | shifted_input_value;
    uint32_t lo = (uint32_t)ret;
    uint32_t hi = (uint32_t)(ret >> 32);

    n64_mem_write32(rdram, (uint64_t)((dword_address + 4) + (0)), (lo));
    n64_mem_write32(rdram, (uint64_t)((dword_address + 0) + (0)), (hi));
}

static inline void do_sdr(uint8_t* rdram, gpr offset, gpr reg, gpr val) {
    // Calculate the overall address
    gpr address = (offset + reg);

    // Get the initial value of the aligned dword
    gpr dword_address = address & ~0x7;
    uint64_t initial_value = load_doubleword(rdram, 0, dword_address);

    // Mask the initial value and shift the input value appropriately
    gpr misalignment = address & 0x7;
    uint64_t masked_initial_value = initial_value & ~(0xFFFFFFFFFFFFFFFFu << (56 - misalignment * 8));
    uint64_t shifted_input_value = val << (56 - misalignment * 8);
    
    uint64_t ret = masked_initial_value | shifted_input_value;
    uint32_t lo = (uint32_t)ret;
    uint32_t hi = (uint32_t)(ret >> 32);

    n64_mem_write32(rdram, (uint64_t)((dword_address + 4) + (0)), (lo));
    n64_mem_write32(rdram, (uint64_t)((dword_address + 0) + (0)), (hi));
}

static inline uint32_t get_cop1_cs() {
    uint32_t rounding_mode = 0;
    switch (fegetround()) {
        // round to nearest value
        case FE_TONEAREST:
        default:
            rounding_mode = 0;
            break;
        // round to zero (truncate)
        case FE_TOWARDZERO:
            rounding_mode = 1;
            break;
        // round to positive infinity (ceil)
        case FE_UPWARD:
            rounding_mode = 2;
            break;
        // round to negative infinity (floor)
        case FE_DOWNWARD:
            rounding_mode = 3;
            break;
    }
    return rounding_mode;
}

static inline void set_cop1_cs(uint32_t val) {
    uint32_t rounding_mode = val & 0x3;
    int round = FE_TONEAREST;
    switch (rounding_mode) {
        case 0: // round to nearest value
            round = FE_TONEAREST;
            break;
        case 1: // round to zero (truncate)
            round = FE_TOWARDZERO;
            break;
        case 2: // round to positive infinity (ceil)
            round = FE_UPWARD;
            break;
        case 3: // round to negative infinity (floor)
            round = FE_DOWNWARD;
            break;
    }
    fesetround(round);
}

#define S32(val) \
    ((int32_t)(val))
    
#define U32(val) \
    ((uint32_t)(val))

#define S64(val) \
    ((int64_t)(val))

#define U64(val) \
    ((uint64_t)(val))

#define MUL_S(val1, val2) \
    ((val1) * (val2))

#define MUL_D(val1, val2) \
    ((val1) * (val2))

#define DIV_S(val1, val2) \
    ((val1) / (val2))

#define DIV_D(val1, val2) \
    ((val1) / (val2))

#define CVT_S_W(val) \
    ((float)((int32_t)(val)))

#define CVT_D_W(val) \
    ((double)((int32_t)(val)))

#define CVT_D_L(val) \
    ((double)((int64_t)(val)))

#define CVT_S_L(val) \
    ((float)((int64_t)(val)))

#define CVT_D_S(val) \
    ((double)(val))

#define CVT_S_D(val) \
    ((float)(val))

#define TRUNC_W_S(val) \
    ((int32_t)(val))

#define TRUNC_W_D(val) \
    ((int32_t)(val))

#define TRUNC_L_S(val) \
    ((int64_t)(val))

#define TRUNC_L_D(val) \
    ((int64_t)(val))

#define DEFAULT_ROUNDING_MODE 0

// FPU operation macros backed by standard <math.h> functions.
#define ADD_S(a, b)   ((a) + (b))
#define SUB_S(a, b)   ((a) - (b))
#define MUL_S(a, b)   ((a) * (b))
#define DIV_S(a, b)   ((a) / (b))
#define SQRT_S(a)     (sqrtf(a))
#define ABS_S(a)      (fabsf(a))
#define NEG_S(a)      (-(a))

#define ADD_D(a, b)   ((a) + (b))
#define SUB_D(a, b)   ((a) - (b))
#define MUL_D(a, b)   ((a) * (b))
#define DIV_D(a, b)   ((a) / (b))
#define SQRT_D(a)     (sqrt(a))
#define ABS_D(a)      (fabs(a))
#define NEG_D(a)      (-(a))

#define CVT_D_S(a)    ((double)(a))
#define CVT_S_D(a)    ((float)(a))
#define CVT_W_S(a)    ((int32_t)(a))
#define CVT_W_D(a)    ((int32_t)(a))
#define CVT_S_W(a)    ((float)((int32_t)(a)))
#define CVT_D_W(a)    ((double)((int32_t)(a)))

#define TRUNC_W_S(a)  ((int32_t)truncf(a))
#define TRUNC_W_D(a)  ((int32_t)trunc(a))
#define ROUND_W_S(a)  ((int32_t)roundf(a))
#define ROUND_W_D(a)  ((int32_t)round(a))
#define FLOOR_W_S(a)  ((int32_t)floorf(a))
#define FLOOR_W_D(a)  ((int32_t)floor(a))
#define CEIL_W_S(a)   ((int32_t)ceilf(a))
#define CEIL_W_D(a)   ((int32_t)ceil(a))

static inline int32_t do_cvt_w_s(float val) {
    return (int32_t)lrintf(val);
}
#undef CVT_W_S
#define CVT_W_S(val) do_cvt_w_s(val)

static inline int64_t do_cvt_l_s(float val) {
    return (int64_t)llrintf(val);
}
#undef CVT_L_S
#define CVT_L_S(val) do_cvt_l_s(val)

static inline int32_t do_cvt_w_d(double val) {
    return (int32_t)lrint(val);
}
#undef CVT_W_D
#define CVT_W_D(val) do_cvt_w_d(val)

static inline int64_t do_cvt_l_d(double val) {
    return (int64_t)llrint(val);
}
#undef CVT_L_D
#define CVT_L_D(val) do_cvt_l_d(val)

#define NAN_CHECK(val) assert((val) == (val))
//#define NAN_CHECK(val)

typedef union {
    double d;
    struct {
        float fl;
        float fh;
    };
    struct {
        uint32_t u32l;
        uint32_t u32h;
    };
    uint64_t u64;
} fpr;

typedef struct {
    gpr r0,  r1,  r2,  r3,  r4,  r5,  r6,  r7,
        r8,  r9,  r10, r11, r12, r13, r14, r15,
        r16, r17, r18, r19, r20, r21, r22, r23,
        r24, r25, r26, r27, r28, r29, r30, r31;
    fpr f0,  f1,  f2,  f3,  f4,  f5,  f6,  f7,
        f8,  f9,  f10, f11, f12, f13, f14, f15,
        f16, f17, f18, f19, f20, f21, f22, f23,
        f24, f25, f26, f27, f28, f29, f30, f31;
    uint64_t hi, lo;
    uint32_t* f_odd;
    uint32_t status_reg;
    uint8_t mips3_float_mode;
} recomp_context;

// Checks if the target is an even float register or that mips3 float mode is enabled
#define CHECK_FR(ctx, idx) \
    assert(((idx) & 1) == 0 || (ctx)->mips3_float_mode)

#ifdef __cplusplus
extern "C" {
#endif

void cop0_status_write(recomp_context* ctx, gpr value);
gpr cop0_status_read(recomp_context* ctx);
void switch_error(const char* func, uint32_t vram, uint32_t jtbl);
void do_break(uint32_t vram);

// The function signature for all recompiler output functions.
typedef void (recomp_func_t)(uint8_t* rdram, recomp_context* ctx);
// The function signature for special functions that need a third argument.
// These get called via generated shims to allow providing some information about the caller, such as mod id.
typedef void (recomp_func_ext_t)(uint8_t* rdram, recomp_context* ctx, uintptr_t arg);

recomp_func_t* get_function(int32_t vram);

void n64_missing_func_stub(uint8_t* rdram, recomp_context* ctx);
// TLB de libultra (el exportador conecta aqui las funciones que usan tlbwi / tlbp)
void n64_os_map_tlb(uint8_t* rdram, recomp_context* ctx);
void n64_os_unmap_tlb(uint8_t* rdram, recomp_context* ctx);
void n64_os_unmap_tlb_all(uint8_t* rdram, recomp_context* ctx);
void n64_os_unmap_tlb_range(uint8_t* rdram, recomp_context* ctx);
void n64_os_probe_tlb(uint8_t* rdram, recomp_context* ctx);
void n64_os_ai_set_frequency(uint8_t* rdram, recomp_context* ctx);
void n64_os_ai_set_next_buffer(uint8_t* rdram, recomp_context* ctx);
void n64_os_ai_device_busy(uint8_t* rdram, recomp_context* ctx);
void n64_os_set_timer(uint8_t* rdram, recomp_context* ctx);
void n64_os_stop_thread(uint8_t* rdram, recomp_context* ctx);
void n64_os_destroy_thread(uint8_t* rdram, recomp_context* ctx);
void n64_os_jam_mesg(uint8_t* rdram, recomp_context* ctx);
void n64_on_os_disable_int(uint8_t* rdram, recomp_context* ctx);
void n64_on_os_restore_int(uint8_t* rdram, recomp_context* ctx);
void n64_on_os_set_int_mask(uint8_t* rdram, recomp_context* ctx);
void n64_log_jalr(uint32_t vram, int found);
// Interprete de respaldo (mips_interp.cpp): codigo cargado en ejecucion sin funcion recompilada
recomp_func_t* n64_resolve_lookup(uint32_t vram, recomp_func_t* fn);
void n64_interp_call(uint8_t* rdram, recomp_context* ctx, uint32_t vram);
void n64_interp_call_if_changed(uint8_t* rdram, recomp_context* ctx, uint32_t vram, uint32_t romWord);
void n64_spin_yield_slow(void);  // bucles de espera con escrituras: cede el turno una de cada 256 vueltas
extern uint32_t n64_creator_gp;  // $gp de quien llama a osCreateThread (lo copia el hilo nuevo)
// Paginas de 4 KB de RDRAM sobre las que el juego ha copiado datos desde el cartucho (DMA): si ahi hay una funcion recompilada,
// puede que ya no sea el codigo que hay en memoria (un modulo cargado encima, como el de Paperboy). Las llamadas directas
// comprueban la firma de la funcion solo en esas paginas y, si cambio, ejecutan lo que haya con el interprete
extern uint8_t n64_code_dirty[2048];
int n64_code_stale(uint32_t vram);
#define N64_STALE(v) (n64_code_dirty[((v) >> 12) & 0x7FFu] && n64_code_stale(v))
static inline recomp_func_t* n64_lookup_safe(int32_t vram) {
    return n64_resolve_lookup((uint32_t)vram, get_function(vram));
}
#define LOOKUP_FUNC(val) n64_lookup_safe((int32_t)(val))

extern int32_t* section_addresses;

#define LO16(x) \
    ((x) & 0xFFFF)

#define HI16(x) \
    (((x) >> 16) + (((x) >> 15) & 1))

#define RELOC_HI16(section_index, offset) \
    HI16(section_addresses[section_index] + (offset))

#define RELOC_LO16(section_index, offset) \
    LO16(section_addresses[section_index] + (offset))

void recomp_syscall_handler(uint8_t* rdram, recomp_context* ctx, int32_t instruction_vram);

void pause_self(uint8_t *rdram);

#ifdef __cplusplus
}
#endif

#endif





