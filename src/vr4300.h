/*
 * NEC VR4300 CPU core (integer unit).
 *
 * Reference: NEC "VR4300, VR4305, VR4310 64-Bit Microprocessor User's Manual",
 * document U10504EJ7V0UM00. Page numbers in comments refer to that manual.
 */
#ifndef VR4300_H
#define VR4300_H

#include <stdint.h>

/* Cause.ExcCode values, Table 6-2 (p.172). */
enum {
    VR4300_EXC_INT  = 0,  /* Interrupt */
    VR4300_EXC_MOD  = 1,  /* TLB Modification */
    VR4300_EXC_TLBL = 2,  /* TLB Miss / Invalid (load or instruction fetch) */
    VR4300_EXC_TLBS = 3,  /* TLB Miss / Invalid (store) */
    VR4300_EXC_ADEL = 4,  /* Address Error (load or instruction fetch) */
    VR4300_EXC_ADES = 5,  /* Address Error (store) */
    VR4300_EXC_IBE  = 6,  /* Bus Error (instruction fetch) */
    VR4300_EXC_DBE  = 7,  /* Bus Error (data load or store) */
    VR4300_EXC_SYS  = 8,  /* Syscall */
    VR4300_EXC_BP   = 9,  /* Breakpoint */
    VR4300_EXC_RI   = 10, /* Reserved Instruction */
    VR4300_EXC_CPU  = 11, /* Coprocessor Unusable */
    VR4300_EXC_OV   = 12, /* Arithmetic (integer) Overflow */
    VR4300_EXC_TR   = 13, /* Trap */
    VR4300_EXC_FPE  = 15, /* Floating-Point */
    VR4300_EXC_WATCH = 23 /* Watch */
};

/* Cause register fields, Figure 6-7 (p.171). */
#define VR4300_CAUSE_EXC_SHIFT 2
#define VR4300_CAUSE_EXC_MASK  (0x1Fu << 2)
#define VR4300_CAUSE_IP_SW     (3u << 8) /* IP1..IP0: the only writable bits */
#define VR4300_CAUSE_IP_EXT_SHIFT 10       /* IP6..IP2: Int4..Int0 (Figure 14-3) */
#define VR4300_CAUSE_IP_EXT    (0x1Fu << 10)
#define VR4300_CAUSE_IP7       (1u << 15)  /* timer interrupt */
#define VR4300_CAUSE_CE_SHIFT  28
#define VR4300_CAUSE_CE_MASK   (3u << 28)
#define VR4300_CAUSE_BD        (1u << 31)

/* CP0 register numbers (sections 5.4 and 6.3). */
enum {
    VR4300_CP0_INDEX    = 0,
    VR4300_CP0_RANDOM   = 1,
    VR4300_CP0_ENTRYLO0 = 2,
    VR4300_CP0_ENTRYLO1 = 3,
    VR4300_CP0_CONTEXT  = 4,
    VR4300_CP0_PAGEMASK = 5,
    VR4300_CP0_WIRED    = 6,
    VR4300_CP0_BADVADDR = 8,
    VR4300_CP0_COUNT    = 9,
    VR4300_CP0_ENTRYHI  = 10,
    VR4300_CP0_COMPARE  = 11,
    VR4300_CP0_STATUS   = 12,
    VR4300_CP0_CAUSE    = 13,
    VR4300_CP0_EPC      = 14,
    VR4300_CP0_PRID     = 15,
    VR4300_CP0_CONFIG   = 16,
    VR4300_CP0_LLADDR   = 17,
    VR4300_CP0_WATCHLO  = 18,
    VR4300_CP0_WATCHHI  = 19,
    VR4300_CP0_XCONTEXT = 20,
    VR4300_CP0_ERROREPC = 30
};

#define VR4300_TLB_ENTRIES 32

/* Exception vectors (Table 6-3/6-4, p.181), held sign-extended. */
#define VR4300_VECTOR_GENERAL     0xFFFFFFFF80000180ull /* BEV = 0 */
#define VR4300_VECTOR_GENERAL_BEV 0xFFFFFFFFBFC00380ull /* BEV = 1: 0xBFC00200 + 0x180 */
#define VR4300_VECTOR_BASE        0xFFFFFFFF80000000ull /* BEV = 0 (Figure 6-15) */
#define VR4300_VECTOR_BASE_BEV    0xFFFFFFFFBFC00200ull /* BEV = 1 */
#define VR4300_VECTOR_RESET       0xFFFFFFFFBFC00000ull /* Cold/Soft Reset, NMI (6.4.4-6.4.6) */

/* Status register bits, Figure 6-5 (p.166) and 6-6 (p.167). */
#define VR4300_STATUS_IE        (1u << 0)
#define VR4300_STATUS_EXL       (1u << 1)
#define VR4300_STATUS_ERL       (1u << 2)
#define VR4300_STATUS_KSU_SHIFT 3 /* 2 bits: 00 Kernel, 01 Supervisor, 10 User */
#define VR4300_STATUS_KSU_MASK  (3u << 3)
#define VR4300_STATUS_UX        (1u << 5)
#define VR4300_STATUS_SX        (1u << 6)
#define VR4300_STATUS_KX        (1u << 7)
#define VR4300_STATUS_IM_SHIFT  8 /* IM7..IM0: bits 15..8 */
#define VR4300_STATUS_IM_MASK   (0xFFu << 8)
#define VR4300_STATUS_SR        (1u << 20) /* soft reset / NMI occurred */
#define VR4300_STATUS_TS        (1u << 21) /* read-only */
#define VR4300_STATUS_BEV       (1u << 22)
#define VR4300_STATUS_RE        (1u << 25)
#define VR4300_STATUS_FR        (1u << 26) /* 32 x 64-bit FGRs when set (7.2.1) */
#define VR4300_STATUS_RP        (1u << 27)
#define VR4300_STATUS_CU0       (1u << 28)
#define VR4300_STATUS_CU1       (1u << 29)
#define VR4300_STATUS_CU2       (1u << 30)
#define VR4300_STATUS_RFU       ((1u << 23) | (1u << 19)) /* "must be written as zeroes" */

typedef enum {
    VR4300_OK = 0,
    VR4300_EXCEPTION,    /* exc_code holds the Cause.ExcCode; no state was modified */
    VR4300_UNIMPLEMENTED /* opcode belongs to a group not implemented yet */
} Vr4300Result;

/*
 * Memory interface. Addresses are physical when cpu->mmu = 1 and untranslated
 * virtual addresses when cpu->mmu = 0 (see Vr4300.mmu). `read` returns 0 on success and stores the
 * `size`-byte (1, 2, 4 or 8) value at addr, assembled big-endian; non-zero
 * means a bus error.
 */
#define VR4300_GUARD_SHIFT 8u /* Vr4300Bus guard pages: 256 bytes */

typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint64_t addr, unsigned size, uint64_t *out);
    /* Write the low `size` bytes (1..8) of val at addr, big-endian. 0 = ok.
       For SB/SH/SW/SD, bits above the low `size` bytes hold the rest of the
       source register (not masked), because the RCP bus writes a whole word
       built from the register (nemu64-test sp_memory/pif_memory/cart_memory;
       NOT FROM THE MANUAL). Memory-like devices use only the low bytes. */
    int (*write)(void *ctx, uint64_t addr, unsigned size, uint64_t val);
    /* Optional fast path (speed only, same results): physical addresses
       0..fast_ram_size-1 are plain big-endian memory at fast_ram, read
       without calling `read`, and written without calling `write` while
       fast_ram_writes is nonzero. NULL: always use read/write. */
    uint8_t *fast_ram;
    uint32_t fast_ram_size;
    int fast_ram_writes;
    /* Optional guard on the fast path (speed: an asynchronous RDP, see
       rdp_set_async): per page of fast_ram (1 << VR4300_GUARD_SHIFT bytes), a number that must be <=
       *guard_done (read with acquire) for a fast read (guard_w) or write
       (guard_rw); otherwise the access goes through read/write. NULL: none. */
    const uint64_t *guard_w, *guard_rw, *guard_done;
} Vr4300Bus;

/* One TLB entry (Figure 5-9). hi holds R || VPN2 || ASID with the PageMask
   bits cleared; lo0/lo1 hold PFN, C, D, V (G is kept separately). */
typedef struct {
    uint64_t hi;
    uint32_t mask; /* PageMask bits 24:13 */
    uint32_t lo0, lo1;
    int g;
} Vr4300TlbEntry;

/* Config register (Figure 5-16): fixed bits, and the software-writable ones. */
#define VR4300_CONFIG_FIXED    0x00066460u /* bits 23:16 = 00000110, 14:4 = 11001000110 */
#define VR4300_CONFIG_WRITABLE 0x0F00800Fu /* EP 27:24, BE 15, CU 3, K0 2:0 */
#define VR4300_CONFIG_BE       (1u << 15)

/* FCR31 (Figure 7-2, 7-3). Cause 17:12, Enables 11:7, Flags 6:2; within
   each field the bit order is (E) V Z O U I from high to low. */
#define VR4300_FCR31_RM_MASK      3u
#define VR4300_FCR31_FLAG_SHIFT   2
#define VR4300_FCR31_ENABLE_SHIFT 7
#define VR4300_FCR31_CAUSE_SHIFT  12
#define VR4300_FCR31_C            (1u << 23)
#define VR4300_FCR31_FS           (1u << 24)
#define VR4300_FCR31_WRITABLE     0x0183FFFFu
enum { VR4300_FPX_I = 1, VR4300_FPX_U = 2, VR4300_FPX_O = 4, VR4300_FPX_Z = 8,
       VR4300_FPX_V = 16, VR4300_FPX_E = 32 };
/* FCR0: Imp 0x0A, Rev 0. CONTRADICTS THE MANUAL (user-approved: follow
   hardware). Figure 7-4 gives Imp 0x0B; hardware reads 0x00000A00 (nemu64-test
   "CFC1 / CTC1 (index 0)"). History: was 0x00000B00. */
#define VR4300_FCR0 0x00000A00u

typedef struct {
    uint64_t gpr[32]; /* gpr[0] always reads as zero */
    uint64_t hi, lo;
    uint32_t cp0_status; /* only the mode bits are consulted so far */

    uint64_t pc;      /* address of the next instruction to execute */
    uint64_t next_pc; /* address of the one after it (branch target if a branch is pending) */
    uint64_t cur_pc;  /* address of the instruction being executed */
    int in_delay_slot;      /* current instruction is in a branch delay slot */
    int next_in_delay_slot; /* next instruction will be in a branch delay slot */

    int exc_code;       /* valid when the last execute/step returned VR4300_EXCEPTION */
    int exc_ce;         /* Cause.CE for the exception being raised (0 unless set) */
    uint64_t cop2_latch; /* NOT FROM THE MANUAL: COP2 transfer latch (CU2 = 1), see vr4300.c */
    uint64_t bad_vaddr; /* CP0 BadVAddr: faulting address for address errors */

    /* CP0 registers used by exception processing (others in cp0_other). */
    uint32_t cp0_cause;
    uint64_t cp0_epc, cp0_errorepc;
    uint64_t cp0_other[32]; /* storage for registers 26-29 (PErr, CacheErr, TagLo, TagHi) */
    /* NOT FROM THE MANUAL: the unused registers 7, 21-25 and 31 read back
       the last value written to any CP0 register (nemu64-test cop0). */
    uint64_t cp0_latch;

    /* Memory management (Chapter 5). */
    Vr4300TlbEntry tlb[VR4300_TLB_ENTRIES];
    uint32_t cp0_index, cp0_random, cp0_wired, cp0_pagemask;
    uint32_t cp0_entrylo0, cp0_entrylo1;
    uint64_t cp0_entryhi, cp0_context, cp0_xcontext;
    uint32_t cp0_prid, cp0_config, cp0_lladdr, cp0_watchlo, cp0_watchhi;
    int random_hold;    /* Wired was written by the current instruction */
    int exc_tlb_refill; /* the last exception was a TLB miss (special vector) */

    /*
     * mmu = 0: the bus receives untranslated virtual addresses and no segment
     * protection is applied (the model used by the integer-instruction tests).
     * mmu = 1: virtual-to-physical translation per Chapter 5; the bus receives
     * 32-bit physical addresses. Set by vr4300_cold_reset().
     */
    int mmu;

    /* FPU (CP1, Chapter 7). With FR = 0 the FGRs are 32 bits wide and use the
       low half of each fgr[] entry. */
    uint64_t fgr[32];
    uint32_t fcr31; /* Control/Status (Figure 7-2) */

    /* Timer and interrupts (6.3.3, 6.3.4, Chapter 14). */
    uint32_t cp0_count, cp0_compare;
    unsigned count_phase; /* Count increments every second PClock */
    unsigned int_pins;    /* Int4..Int0 asserted (1 = requested) */
    unsigned int_reg;     /* internal Interrupt register bits 4..0 (Figure 14-2) */

    int ll_bit;
    uint64_t ll_addr; /* untranslated address of the last LL/LLD */

    const Vr4300Bus *bus; /* used by loads/stores; set by vr4300_step */
} Vr4300;

/* Zero all state (registers undefined after reset are zeroed); mmu = 0. */
void vr4300_reset(Vr4300 *cpu);

/* Cold Reset (6.4.4, Figure 6-16): Status ERL = BEV = 1, TS = SR = RP = 0;
   Random = 31; Wired = 0; Config EP = 0, BE = 1, EC = ec; PRId Imp = 0x0B;
   PC = reset vector; mmu = 1. Other registers are zeroed. */
void vr4300_cold_reset(Vr4300 *cpu, unsigned ec);

/* Soft Reset (6.4.5): ErrorEPC <- PC if ERL was 0; TS = RP = 0;
   ERL = SR = BEV = 1; PC = reset vector. Other state preserved. */
void vr4300_soft_reset(Vr4300 *cpu);

/* NMI (6.4.6), taken at the current instruction boundary: ErrorEPC <- PC;
   TS = 0; ERL = SR = BEV = 1; PC = reset vector. */
void vr4300_nmi(Vr4300 *cpu);

/* Int4..Int0 pin levels (bit i = Int i asserted); IP6..IP2 follow
   pins OR the internal Interrupt register (Figure 14-3). */
void vr4300_set_int_pins(Vr4300 *cpu, unsigned pins);

/* External write to the Interrupt register (Figure 14-2): SysAD4..0 values
   with write enables SysAD20..16; SysAD6 = NMI request, enable SysAD22. */
void vr4300_external_interrupt_write(Vr4300 *cpu, uint32_t sysad);

/* Advance the timer by n PClock cycles (Count += n/2, Compare match sets IP7).
   vr4300_step advances it by one PClock per call. */
void vr4300_add_pclocks(Vr4300 *cpu, uint64_t n);

enum { VR4300_ACCESS_FETCH, VR4300_ACCESS_LOAD, VR4300_ACCESS_STORE };

/* Virtual-to-physical translation (Figure 5-19) in the current mode. On
   failure returns VR4300_EXCEPTION with exc_code and BadVAddr (and, for TLB
   exceptions, Context/XContext/EntryHi) set. With mmu = 0, pa = va. */
Vr4300Result vr4300_translate(Vr4300 *cpu, uint64_t va, int access, uint64_t *pa);

/* True if MIPS III (64-bit) operations are allowed in the current mode (p.169). */
int vr4300_64bit_ops_enabled(const Vr4300 *cpu);

/* Execute one instruction word. Exception *processing* (EPC, Cause, BD,
 * vectoring) is not done here yet; the exception is only reported. */
Vr4300Result vr4300_execute(Vr4300 *cpu, uint32_t instr);

/* True if 64-bit addressing is enabled in the current mode (KX/SX/UX, p.169). */
int vr4300_64bit_addressing(const Vr4300 *cpu);

/* Set the PC (e.g. reset vector); no branch pending. */
void vr4300_set_pc(Vr4300 *cpu, uint64_t pc);

/*
 * Fetch and execute the instruction at cpu->pc, handling branch delay slots.
 * A pending, enabled interrupt is taken first (VR4300_EXCEPTION with
 * VR4300_EXC_INT; the instruction is not executed). The fetch is translated
 * when mmu = 1. Afterwards Random steps (if the instruction completed) and
 * the timer advances by one PClock.
 * On VR4300_EXCEPTION, pc / next_pc / delay-slot state are left as they were
 * before the faulting instruction, with cpu->pc = its address and
 * cpu->in_delay_slot telling whether it was in a delay slot.
 */
Vr4300Result vr4300_step(Vr4300 *cpu, const Vr4300Bus *bus);

/*
 * Exception processing (Figures 6-14, 6-15) for the exception last reported:
 * sets Cause.ExcCode/CE, and unless EXL was already 1, EPC and Cause.BD;
 * sets EXL; jumps to the vector: TLB miss with EXL = 0 uses offset 0x000
 * (32-bit) or 0x080 (XTLB, 64-bit), everything else 0x180; BEV selects base.
 */
void vr4300_take_exception(Vr4300 *cpu);

/* vr4300_step followed by vr4300_take_exception if it raised one. Returns the
   step's result (VR4300_EXCEPTION means the handler is now the next PC). */
Vr4300Result vr4300_step_and_handle(Vr4300 *cpu, const Vr4300Bus *bus);

/* An interrupt is taken at the next step (sampled at instruction boundaries). */
int vr4300_interrupt_pending(const Vr4300 *cpu);

#endif
