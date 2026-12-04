# Overnight log: VR4300 integer instructions

Reference: NEC *VR4300, VR4305, VR4310 64-Bit Microprocessor User's Manual*,
U10504EJ7V0UM00 (bitsavers: `components/nec/mips/Vr4300-um_200008.pdf`).
Page numbers below refer to that manual. Chapter 16 is treated as
authoritative; the Chapter 3 summary has errors (e.g. SUB described as
`rt - rs`, DSRLV "sign-extends").

Rules for this run: one group at a time, local commit after each, never push,
never delete or weaken a test, work only inside this project.

Build/test: `make test` (-Werror, -Wpedantic, -Wconversion, ASan + UBSan).

---

## Group 1: computational instructions: DONE (commit f2eb137)

51 instructions (Tables 3-4..3-11). 138,688 checks, 0 failures.
Mutation check: planted 3 bugs (SUB operand order, SRA as logical shift,
DMULT sign correction): all caught.

Note: this commit was pushed to github.com/champgod/n64_emulator at the user's
explicit request, before the "never push" instruction arrived. Nothing pushed
since.

Uncertainties:
1. Divide by zero: [UPDATED later: DIV now uses Appendix B.1.6, see the
   "Group 1 correction" section] manual says result undefined, no exception. Chosen values
   (quotient -1 / +1 for negative signed dividend, remainder = dividend) are
   NOT from the manual and not hardware-verified. Isolated in
   `divide_by_zero()`; tests in `test_div_by_zero_not_from_manual`.
2. Signed division rounding direction not stated by the manual; truncation
   toward zero used.
3. SRA/SRAV with non-sign-extended input: manual's formula (low 32 bits only)
   followed; some emulators may differ (unverified).
4. HI/LO hazards (MFHI/MFLO within two instructions before mul/div) not
   modelled; non-zero "0" encoding fields not checked.
5. KSU=11 not described by manual; treated as User mode.

---

## Group 2: jumps and branches: DONE

Instructions: J, JAL, JR, JALR, BEQ, BNE, BLEZ, BGTZ, BEQL, BNEL, BLEZL,
BGTZL, BLTZ, BGEZ, BLTZL, BGEZL, BLTZAL, BGEZAL, BLTZALL, BGEZALL
(pp.385-400, 435-438). Added `vr4300_step()` (fetch + delay slots), a
`Vr4300Bus` read interface, and PC / delay-slot state.

Full run (groups 1 + 2): 139,573 checks, 0 failures (group 1: 138,688, unchanged).
Mutation check: 5 planted bugs (J region from the jump instead of the delay
slot, likely-branch not nullifying, link = PC+4, BLEZ with "and", delay-slot
state lost on exception): all caught.

Test change in group 1: `test_unimplemented_groups` asserted J was
unimplemented (a placeholder for "not yet built"). J is now built, so the
check was moved to LW (still unimplemented). Not weakened, same assertion
on a different opcode.

Manual errata found (followed text/32-bit line, not the typo):
- BLEZ/BLEZL 64-bit condition printed `(rs63 = 1) and (rs = 0)` which can
  never be true; 32-bit line and description say "or".
- BLTZL description claims it links r31; its Operation section does not.
  Implemented without link (Operation).

Uncertainties / choices:
1. Branch or jump in a delay slot: manual says undefined (16.3). Not tested;
   implementation lets the second one overwrite the pending target.
2. JALR with rs == rd: manual says undefined. Implementation reads rs before
   writing rd (the Operation's T: order). Not tested.
3. 32-bit addressing mode (KX/SX/UX = 0): PC, branch targets, link values and
   JR/JALR targets are taken as 32-bit and held sign-extended (from the "32"
   Operation lines). Branch conditions always use the 64-bit register (same
   policy as group 1).
4. Instruction fetch: misaligned PC -> AdEL (code 4) with bad_vaddr; bus read
   failure -> IBE (code 6). Exceptions are reported only; EPC/Cause/BD and
   vectoring are group 3. Address-space protection (user access to kernel
   space) and TLB translation are NOT implemented; the bus sees virtual
   addresses.
5. BCzF/BCzT/BCzFL/BCzTL (coprocessor branches) not implemented: BC1x depend
   on the FPU condition bit (not part of the integer instruction set).
   Left for FPU work.
6. Non-zero fields that the encodings show as 0 (e.g. BLEZ rt, JR rd/sa) are
   not checked; the manual doesn't say what happens.

---

## Plan update (user instructions received during group 3)

1. Finish integer groups 1-3 (this file's first three sections).
2. Then **system control (COP0)**: exceptions, interrupts, the Count/Compare
   timer and the TLB, with the same testing standard.
3. Then **floating point (COP1)**.
Each phase is committed locally; nothing is pushed.

---

## Group 3: loads, stores and system: DONE

Loads: LB LBU LH LHU LW LWU LD LWL LWR LDL LDR LL LLD.
Stores: SB SH SW SD SWL SWR SDL SDR SC SCD.
System: SYSCALL, BREAK, SYNC, TGE/TGEU/TLT/TLTU/TEQ/TNE and immediate forms,
MFC0/MTC0/DMFC0/DMTC0, ERET, CACHE (usability check only), reserved-
instruction exceptions for every opcode Figure 16-1 marks reserved.
Exception processing: `vr4300_take_exception()` / `vr4300_step_and_handle()`
per Figure 6-14 (ExcCode/CE, EPC and BD unless EXL already set, EXL <- 1,
vector by BEV). `vr4300_step()` keeps its group 2 "report only" behaviour, so
group 2's tests stand unchanged.

Full run: 140,926 checks, 0 failures (groups 1 + 2 unchanged, all re-run).
Mutation check: 12 planted bugs (LWR sign-extension, SWL shift, SWR address,
SC ignoring LLbit, delay-slot EPC, EXL-already-set EPC update, MFC0 sign
extension, CP0 always usable, TGEIU signed, LH alignment, ERET not clearing
LLbit, Cause fully writable): all caught. (One extra mutation was a no-op and
was replaced.)

Test edits to earlier groups (none weakened):
- `test_unimplemented_groups` (group 1): LW/SYSCALL are now built, so the
  "not yet implemented" check moved to COP1 (0x44000000) and TLBWI
  (0x42000002). Same assertion, different opcode; history kept in comment.
- `test_branch.c`: the bus initializer gained `NULL` for the new `write`
  field (needed for -Wmissing-field-initializers). No assertion changed.

Manual errata / inconsistencies:
- p.181 text says the BEV=1 general vector in 32-bit mode is 0x80000180;
  Table 6-4 (and the 64-bit text) give 0xBFC00200 + 0x180. Table used:
  0xFFFFFFFFBFC00380.
- DMTC0 description swaps rd/rt ("source register rd ... destination rt");
  Operation (CPR[0,rd] <- GPR[rt]) followed.

Uncertainties / choices:
1. Endianness: big-endian only (BigEndianMem = 1, as on N64). Status.RE
   (reverse endian in User mode) is NOT implemented.
2. No address translation yet: the bus receives virtual addresses; no
   kernel/supervisor-space protection (AdEL/AdES for user access to kseg),
   no TLB exceptions. Planned for the COP0 phase.
3. LWR in 64-bit form always sign-extends bit 31 (64-bit Operation line).
   The p.466 table marks some upper bytes "X: not affected (32-bit mode)";
   our registers are always 64-bit, so the 64-bit line was used.
4. SC/SCD: the Operation does not clear LLbit after a store, so two SCs after
   one LL both succeed (tested, manual-literal). Only ERET clears LLbit.
   LLAddr (CP0 17) is not linked to LL; ll_addr holds the untranslated address.
5. MTC0 to a 64-bit CP0 register (EPC, ErrorEPC) writes the whole GPR
   (Operation: CPR[0,rd] <- GPR[rt]). Not verified against hardware.
6. CP0 registers other than Status/Cause/EPC/BadVAddr/ErrorEPC are plain
   storage for now (TLB, Count/Compare, Config, ... come in the COP0 phase).
   CP0 hazards (Chapter 19) not modelled.
7. CACHE: caches are not emulated; only the CP0-usable check is done.
8. COP1/COP2, LWC1/SWC1/LDC1/SDC1 etc. return UNIMPLEMENTED (FPU phase).
   TLB instructions and the "phi" CP0 function codes too (COP0 phase).
9. Exceptions on the same instruction follow Table 6-5 where they can
   collide here: CpU before RI (DMFC0), RI before address error (LD),
   address error before bus error.

---

## COP0 phase: system control: DONE

Built (Chapters 5, 6, 14; pp.532-535 for the TLB instructions):
- **TLB**: 32 entries; TLBR, TLBWI, TLBWR, TLBP per their Operation sections
  (G = AND of the EntryLo G bits; EntryHi stored "and not PageMask"; Index /
  Random bits 4:0 select the entry). All seven page sizes (Table 5-7).
- **Address translation** (Figure 5-19, Tables 5-1..5-5) for User, Supervisor
  and Kernel in 32- and 64-bit addressing: kseg0/kseg1/ckseg0/ckseg1, xkphys
  (bits 58:32 must be 0), kuseg unmapped when ERL = 1, all mapped segments
  through the TLB, address errors for every out-of-segment reference.
  Applies to instruction fetch and every load/store (LWL/LWR etc. translate
  the instruction's effective address). The bus then gets 32-bit physical
  addresses.
- **TLB exceptions**: TLBL/TLBS miss (refill vector 0x000, XTLB 0x080, only
  when EXL = 0), invalid, Mod; BadVAddr, Context.BadVPN2, XContext.R/BadVPN2,
  EntryHi.VPN2 (ASID kept) updated. Priority: AdE > miss > invalid > Mod >
  Watch > bus error (Table 6-5).
- **CP0 registers** with manual formats: Index, Random (decrements per
  instruction in [Wired, 31]; reset to 31 by a Wired write), EntryLo0/1,
  Context, PageMask, Wired, Count, EntryHi, Compare, PRId (Imp 0x0B),
  Config (EC read-only, fixed bits, EP/BE/CU/K0 writable), LLAddr (LL writes
  PA 31:4), WatchLo/WatchHi, XContext.
- **Watch exception** (code 23): physical address 31:3 vs WatchLo, R/W bits,
  not taken while EXL = 1.
- **Interrupts**: IP1:0 (software), IP6:2 = Int pins OR internal Interrupt
  register (external write with SysAD20:16 enables), IP7 timer; taken at the
  instruction boundary when IE = 1, EXL = ERL = 0 and IP & IM != 0.
- **Count/Compare**: Count +1 every 2 PClocks, wraps; Count == Compare sets
  IP7; writing Compare clears IP7.
- **Cold Reset, Soft Reset, NMI** (Figure 6-16): Status bits, Random/Wired,
  Config, ErrorEPC (branch address when PC is a delay slot, 6.3.12), reset
  vector 0xBFC00000; NMI also via an external write (SysAD6 + enable SysAD22).
- CP0 function codes: 0x10 (xi) raises RI; phi codes are no-ops
  (Figure 16-1 key: "invalid but do not cause reserved instruction
  exceptions"; checked against a render of p.545).

`cpu->mmu`: 0 (set by `vr4300_reset`) keeps the integer tests' model, where
the bus sees untranslated virtual addresses; 1 (`vr4300_cold_reset`) turns on
full translation. All earlier tests run unchanged in mode 0.

Full run: 141,932 checks, 0 failures (groups 1-3 re-run: 140,926; COP0 suite:
1,006). Mutation check: 24 planted bugs, all caught (TLBWI G as OR, page-size
odd bit, XTLB offset, refill vector with EXL = 1, Compare not clearing IP7,
Count every PClock, IE ignored, Watch ignoring EXL, kseg1 offset, TLBP
comparing R, Random bound, Wired not resetting Random, Context shift, ASID
ignored, Soft Reset ErrorEPC, SC translating only with LLbit, NMI ErrorEPC in
delay slot, xkphys 58:32, D checked before V, external-write enables, sseg in
User mode, EntryHi R on miss, LLAddr shift, Config EC writable). The first
ASID mutation did not compile (unused variable) and was redone.

Test edits (none weakened):
- `test_unimplemented_groups` (group 1): TLBWI is built now; its
  "unimplemented" check moved to LWC1 (0xC4000000). Same assertion.
- My own new test had a wrong expectation (odd-page last word written as
  `2*size - 4` past the frame instead of `size - 4`); arithmetic slip, fixed
  before commit.
- New test boot code initializes the TLB to distinct kseg0 VPN2s (as boot
  software must: contents are undefined after reset). With an all-zero TLB,
  VA 0..0x1FFF hits entry 0 (V = 0) and gives TLB Invalid. That is correct
  behaviour, but it was not what those tests meant to exercise.

Manual inconsistencies:
- Cause IP7: 6.3.6 says all Cause bits except IP1:0 are read-only, but 6.4.18
  and 14.4 say to "clear the IP7 bit of the Cause register, or change
  Compare". Followed 6.3.6 (MTC0 cannot clear IP7; writing Compare does).
- Random: 5.4.2 calls it read-only, then says "Bit 5 is readable and
  writable by software". Treated as read-only.
- TLBP: the 32-bit Operation line omits the PageMask and the 64-bit line
  omits R; translation (5.4.9) compares A63, A62. Followed the 64-bit TLBP
  line (no R, with mask) for TLBP and 5.4.9 (with R) for translation.
- Soft Reset ErrorEPC: Figure 6-16 shows it unconditional, the 6.4.5 text
  says "when the ERL bit ... is 0". Followed the text.

Uncertainties / choices:
1. Timing: one PClock per `vr4300_step`, so Count advances every second
   instruction. The manual only says "half the PClock"; real CPI (stalls,
   cache misses) is not modelled.
2. Interrupt vs. the instruction's own exceptions: the interrupt is sampled
   before fetching, so it pre-empts that instruction's exceptions (which
   happen after the handler returns). Table 6-5 ranks Interrupt lowest; the
   pipeline-stage timing that decides this is not modelled.
3. Random decrements only when an instruction completes without exception.
   A Wired write's "Random = 31" is visible to the next instruction (the
   decrement is skipped for the writing instruction).
4. Count == Compare is checked only when Count increments, not on writes to
   Count or Compare.
5. More than one matching entry: TS is set and the lowest-index entry is used
   (manual: TLB operation "not correctly executed").
6. PFN low bits on large pages: PA = (PFN<<12 with page-offset bits cleared)
   | offset ("Offset ... concatenated to the PFN").
7. 64-bit kernel with ERL = 1: only 0..0x7FFFFFFF of xkuseg is unmapped
   ("a 2 GB area"); the rest stays mapped. Not tested beyond the 2 GB.
8. XTLB vs TLB refill vector: chosen by the addressing mode (KX/SX/UX) in
   force when the exception is taken.
9. NMI and Soft Reset are applied at once by `vr4300_nmi` /
   `vr4300_soft_reset` (the caller is at an instruction boundary). Cold
   Reset zeroes registers the manual leaves undefined. PRId.Rev is 0 (not
   given by the manual). Config.EC is the caller's DivMode value.
10. Cache attributes (C bits, Config.K0, xkphys 61:59) do not change
    behaviour: caches are not emulated. CACHE does no translation.
11. BC0F/BC0T/BC0FL/BC0TL still raise RI (COP0 rs = 8); CP0 has no condition
    signal described for them. CP0 hazards (Chapter 19) not modelled.
12. Watch: only WatchLo.PAddr0 (PA 31:3) is compared; WatchHi.PAddr1 is
    stored but "invalid" on the VR4300 (32-bit PA).

---

## Group 1 correction: DIV by zero now from the manual (Appendix B.1.6)

While reading for the FPU phase I found Appendix B.1.6 "Integer Zero
Division" (p.631). It gives the VR4300's results:

| Dividend | Lo         | Hi       |
|----------|------------|----------|
| >= 0     | 0x7FFFFFFF | Dividend |
| < 0      | 0x80000001 | Dividend |

(The same table's VR4400 row is 0xFFFFFFFF / 0x00000001, which is what my
group 1 guess had produced.) DIV now follows the VR4300 row (values held
sign-extended: Lo = 0x000000007FFFFFFF or 0xFFFFFFFF80000001).

Test change, recorded in full because it changes committed assertions:
the three DIV lines in `test_div_by_zero_not_from_manual` asserted the old
guessed Lo values (-1, +1, -1). They moved to a new
`test_div_by_zero_appendix_b` with the manual's values, plus four more
boundary cases (dividend 0, 0x7FFFFFFF, 0x80000000, -1). Nothing was removed
or loosened: every case still checks HI, LO and all GPRs exactly. Mutation
check: putting back the old -1/+1 values fails 7 checks.

Still NOT from the manual: DIVU, DDIV, DDIVU by zero. The table is
labelled by signed dividend with 32-bit values, and it is not clear it
applies to them. They keep the old choices (`divide_by_zero()`).

Note: I can't verify hardware. If you have hardware test results that
disagree with Appendix B.1.6, the change is one `if` in the DIV case.

## COP1 phase: floating point: DONE

Built (Chapters 7, 8, 17; Figure 16-1 / 17-3 opcode maps, Appendix B.1.5):
- **Registers**: 32 FGRs, FR = 0 (32 x 32-bit, doubles in even/odd pairs,
  high word in the odd FGR) and FR = 1 (32 x 64-bit, odd numbers valid).
  FCR0 read-only (Imp 0x0B); FCR31 with FS, C, Cause, Enables, Flags, RM
  (writable mask 0x0183FFFF).
- **Instructions**: MFC1, MTC1, DMFC1, DMTC1, CFC1, CTC1; LWC1, LDC1, SWC1,
  SDC1; BC1F, BC1T, BC1FL, BC1TL; ADD, SUB, MUL, DIV, SQRT, ABS, MOV, NEG;
  ROUND/TRUNC/CEIL/FLOOR .W and .L; CVT.S, CVT.D, CVT.W, CVT.L; C.cond (all
  16 predicates) in S and D.
- **Usability**: every COP1 instruction including the loads/stores needs
  CU1 = 1 (Kernel mode does not override it); otherwise Coprocessor Unusable
  with CE = 1.
- **Exceptions** (Floating-Point, ExcCode 15): E (unimplemented: denormal or
  Q-NaN source operand, NaN/infinity/out-of-range float->fixed, L source
  outside bits 63:55 all equal, invalid format combinations of Table 17-1,
  gamma codes, tiny results unless FS = 1 and U, I disabled), V, Z, O (with
  I), U, I. Enabled exception -> trap with Cause set, fd and Flags unchanged;
  disabled -> default result (Table 8-1) and Flags OR'ed in. E is reported on
  its own (B.1.5). Underflow flushing per Table 7-2 for all four modes.
  CTC1 raises the exception when a Cause bit is enabled or Cause E is set.
- IEEE754 rounding itself (the four modes) is done by the host FPU via
  `<fenv.h>`; all VR4300-specific handling is in vr4300.c.
- MIPS III (eta) forms -- DMFC1/DMTC1, the .L conversions, fmt = L -- raise
  RI in 32-bit User/Supervisor mode.

Full run: 144,001 checks, 0 failures (earlier suites re-run unchanged:
142,068; FPU suite: 1,933). `-Werror` and ASan/UBSan as before.

Mutation check: 48 distinct planted bugs. 43 caught by test failures, 2 by
UBSan aborting the test run (float->int cast out of range), 3 survivors
judged equivalent (below). Of the 43, one ("CVT.W range off by one, high
side") survived at first: the tests had no value at the
2^31 - 1 boundary. Added boundary tests (2^31 - 1 exact; 2^31 - 0.5 is E in
RN because it rounds to 2^31, 0x7FFFFFFF in RZ/TRUNC), after which it is
caught. The 3 equivalent survivors, not test gaps:
- dropping I from the overflow mapping: the host FPU always raises inexact
  together with overflow, so the result is identical;
- passing all causes instead of E alone in fp_commit's E path: every caller
  already passes E alone there (a separate mutation in fp_arith, where the
  combination can occur, is caught);
- letting infinity through to float->fixed: the range check then rejects
  it with E anyway.
Four first-attempt mutations did not compile under -Werror (unused
variables) and one pattern was not unique; those five were rewritten and
rerun, all caught (counted in the 43).

Test changes:
- `test_unimplemented_groups` (test_alu.c) now checks COP2 0x48000000 and
  LWC2 0xC8000000 instead of COP1/LWC1 (which are now implemented); the
  history is in a comment. No check removed or weakened.
- First test_fpu.c run had 20 failures, all from a test-helper bug:
  `trap_s` loaded fmt L operands with the 32-bit setter, truncating
  0x0080000000000000 to 0. Fixed the helper to load L like D; the
  emulator was not changed.

Uncertainties / not from the manual (COP1):
1. **Default Q-NaN bit pattern** not given (Table 8-1 says only "Q-NaN").
   Chose 0x7FBFFFFF / 0x7FF7FFFFFFFFFFFF (fraction MSB clear = quiet on the
   VR4300, 7.3; rest ones). Tests check the class only, except one test
   explicitly named `test_default_qnan_not_from_manual`.
2. **eta in 32-bit User/Supervisor**: the opcode key on p.613 says the
   unimplemented-operation exception, the instruction pages say Reserved
   Instruction. Followed the instruction pages (RI).
3. **BC1x condition timing**: the manual says the condition is sampled
   from the C line of the instruction before (T - 1). This is not a pipeline
   model; BC1x uses the current C bit, which matches a compare at least one
   instruction earlier (tested). Back-to-back C.cond; BC1x is not modelled
   cycle-accurately.
4. **"Undefined" FPR halves** (upper 32 bits after a 32-bit write with
   FR = 1; odd register with FR = 0 for D/L operands) are left as-is /
   treated as the even register of the pair. Tests don't depend on them.
5. **CFC1 / CTC1 for FCRs other than 0 and 31**: undefined; read as 0, write
   ignored.
6. **Tininess**: detected after rounding (result denormal, or zero produced
   by an inexact operation). The manual doesn't say before/after rounding.
   **CORRECTION (2026-12-03):** wrong. 8.2.6 says "The MIPS architecture
   detects an underflow after rounding" with the unbounded-exponent
   definition, and the check above missed results that round to exactly
   +-2^Emin. Fixed: see "Silent cases" below.
7. **FCR0 Rev field**: not given; 0.
8. **Overflow on CVT.S.D** follows Table 8-1 like arithmetic (O and I,
   result by rounding mode). Underflow there follows the same E / flush rule.

## Community test ROMs: Dillon's n64-tests (2026-12-03)

Harness: `tools/romtest.c`, run with `make romtest ROMS="dir/*.z64"`. Minimal
bus (8 MiB RDRAM, cart, instant PI DMA, PIF RAM, other MMIO ignored); boot
skipped as the suite's README describes for young emulators (copy cart
0x1000..+1 MiB to RDRAM 0x1000, start at the header entry). Pass = r30
becomes -1. ROMs from github.com/Dillonb/n64-tests releases ("latest"),
kept outside the repo.

Result: 24 of 26 pass (addiu, addu, and, andi, basic, daddiu, dsll, dsll32,
dsllv, dsra32, nor, or, ori, sll, sllv, slt, slti, sltiu, sltu, srl, srlv,
subu, xor, xori). **sra and srav fail.**

Cause (checked against all case data of the suite: 96,000 SRA and 160,000
SRAV cases): the expected values match `sext32(low32((int64)rt >> s))` in
every case, i.e. the 64-bit register is shifted, so bits 63:32 of rt reach
the result. The manual (pp.509-510) says `temp <- (GPR[rt]31)^s ||
GPR[rt]31...s`, which is what the core does. The two agree whenever rt is a
sign-extended 32-bit value and differ otherwise (Group 1 uncertainty #3).
Existing test `test_alu.c:310` (SRAV by 31 of 0x0000000080000000 -> all
ones) encodes the manual's result; hardware per the suite gives 1.
Not changed: waiting for a decision (manual vs hardware).

**Decision (user, 2026-12-03): follow hardware.** SRA/SRAV now compute
`sext32(low32((int64)rt >> s))`; `sra32` removed. `test_alu.c:310` expected
value changed from 0xFFFFFFFFFFFFFFFF (manual) to 1 (hardware), with a
comment giving the history; 8 new SRA/SRAV checks added, each failing under
the manual's formula (restoring the manual formula: SRA 4 failures, SRAV 3).
Re-run: unit tests 144,025 checks, 0 failures; ROMs 26 of 26 pass.
Group 1 uncertainty #3 is resolved by this.

## System layer and nemu64-test bring-up (2026-12-03)

User approved running nemu64-test (successor of n64-systemtest, MIT,
github.com/thelemmy/nemu64-test). ROM: CI artifact "n64-systemtest-base-z64"
of commit b50495d (2026-11-16), kept outside the repo.

Built:
- `src/n64sys.c/.h`: memory map (8 MiB RDRAM; >8 MiB reads 0, no mirroring;
  SP DMEM/IMEM mirrored every 8 KiB), MI (mode, version 0x02020102,
  interrupt/mask -> CPU Int0), SP registers and DMA (length rounding,
  count/skip, wrap within the 4 KiB bank, length reads back 0xFF8),
  semaphore, SP_STATUS bit pairs, PI DMA (instant, PI interrupt), PI open
  bus past the ROM, RI/AI/DP stubs, SI DMA and PIF RAM, VI line counter
  with V_INTR interrupt, ISViewer port, HLE of the PIF boot (IPL2 end state
  from libdragon's boot sources; Status 0x34000000, Config 0x7006E463).
- `tools/systemtest.c` (`make systemtest ROM=...`): boots the ROM, lets its
  own exception handlers run, prints the ISViewer output.
- `tests/test_n64sys.c`: 416 checks. Mutation check: 17 planted bugs; 15
  caught at first, 2 survived because of weak test data (RDRAM >8 MiB read
  of an all-zero area; MI_MASK set+clear on an already-set bit). Test data
  strengthened; both caught now, plus 2 more variants.
Sources: n64brew wiki register descriptions, libdragon IPL3 sources,
nemu64-test README. NOT the NEC manual (it does not cover the RCP).

Simplifications / uncertainties (system layer):
1. All DMAs complete instantly; no busy/full states.
2. RSP not emulated: starting it (clearing halt) acts as an immediate
   BREAK (halted + broke, SP interrupt if interrupt-on-break). RSP tests
   therefore fail instead of hanging.
3. RDP not emulated: writing DPC_END sets CURRENT = END and raises the DP
   interrupt.
4. No joybus processing in PIF RAM (no controllers).
5. A CPU write to PIF RAM raises the SI interrupt (libdragon's si_wait
   comment implies it); CPU reads do not.
6. Sub-word writes to RCP registers put the value in its byte lane of a
   32-bit write (hardware bus behaviour not modelled exactly).
7. VI timing is approximate (1490 PClocks per line, progressive count).
8. MI_MASK / SP_STATUS with both set and clear bits of a pair: no change.

CPU changes needed to get through the suite:
- COP2 / LWC2 / LDC2 / SWC2 / SDC2 with CU2 = 0 now raise Coprocessor
  Unusable with CE = 2 (manual 6.4.12). Before, the core returned
  "unimplemented". `test_unimplemented_groups` placeholder moved to LDC2
  with CU2 = 1 (history in a comment); new `test_cop2_unusable`.
- NOT FROM THE MANUAL (manual silent): COP2 with CU2 = 1 uses a 64-bit
  latch (MTC2/DMTC2/CTC2 write, MFC2/CFC2 read sign-extended, DMFC2 read
  64 bits); other COP2 encodings raise RI with CE = 2. From nemu64-test's
  hardware expectations and the ares emulator. LWC2-family with CU2 = 1
  still unimplemented (poorly understood on hardware).
- NOT FROM THE MANUAL (manual: CE "undefined" except for CpU): Cause.CE is
  now written on every exception, 0 unless a coprocessor is involved
  (nemu64-test expects CE = 0; ares does the same). Before, it kept its
  old value.

First complete run: "Base: Failed 592 of 4637 tests (87% success rate)".
Triage in the next section.

## nemu64-test triage (2026-12-03)

Run: `make systemtest ROM=...`, 200M instructions, 15 s.
Result: "Base: Failed 592 of 4637 tests (87% success rate)". 576 failures
parse as "Test '...' failed" lines; 16 are in other formats (not yet
classified).

A. Not modelled, expected (352): RSP 297, RDP 7, CPU caches 48 (cache
   module 37, cache-related COP0 tests 9, unaligned CACHE 2).
B. System layer, mine to fix, no manual involved (108): cart writes/PI
   latch and PI DMA edge cases 91, PIF RAM sub-word writes 6, SP memory
   sub-word writes 3, MI repeat mode 5, RDRAM registers 3.
C. CPU, manual directly contradicted by hardware (57), need a decision:
   - DIV by zero: hardware quotient -1 (dividend >= 0) / 1 (< 0);
     Appendix B.1.6 (used since 12ce225) says 0x7FFFFFFF / 0x80000001. (3)
   - MULT with operands that are not sign-extended 32-bit values: hardware
     uses more than bits 31..0 (Operation uses GPR[rs]31..0). (18)
   - LWL/LWR in 64-bit mode: hardware leaves the upper 32 bits alone for
     partial loads (matches the Description); Operation sign-extends. (6)
   - FCR0 Imp: hardware 0x0A, manual 0x0B (p.7697 of the text copy). (1)
   - Reserved COP1 encodings ("*" in Figure 17-3, e.g. BC with rt > 3):
     hardware raises FPE/unimplemented, manual key says RI. (28)
   - TLBP: hardware compares the R bits; Operation compares VPN2 only. (1)
D. CPU, manual silent or "undefined", hardware defined (48): Context and
   EntryHi on address errors (manual: "undefined") 21; FR = 0 odd-register
   and upper-half behaviour 11; tininess detected before rounding (DIV.S)
   2; jumps in delay slots 4; Wired > 31 / invalid PageMask / EntryLo
   readback 3; unused COP0 register latch 1; PRId Rev 1; CFC0/CTC0/BC0 3;
   32-bit-mode address not sign-extended 2 (EntryLo and the last item to
   be re-checked against the manual).
E. CPU gaps against the manual, mine to fix (11): reverse-endian (RE) user
   mode not implemented 7; TagLo/TagHi/PErr/CacheErr registers 4.

## System-layer fixes from the nemu64-test triage (2026-12-03)

All 108 bucket-B failures fixed. nemu64-test: **Failed 484 of 4637**
(was 592), 223M steps. Dillon's ROMs: 26 of 26 still pass. Unit tests: 471,331
checks, 0 failures (-Werror, ASan/UBSan). Every behavior below is taken from
nemu64-test's expectations (hardware-verified); none of it is in the VR4300
manual, which does not cover the RCP.

- **Cart write latch** (cart_memory/write.rs):
  - The first CPU write to the cart is latched, and further writes are ignored while it is held.
  - The next cart read returns the latch (its upper bits for 8/16-bit reads), then drops it.
  - PI_STATUS IO-busy (bit 1) is set while the latch is held.
  - The latch decays after `N64_CART_LATCH_PCLOCKS` = 150 PClocks. UNCERTAIN: hardware shows only a window, roughly between the test's 10- and 110-iteration loops.
- **8/16-bit cart reads** see the halfword at `((a & ~1) + 2) & ~3`.
- **RCP sub-word writes** (sp_memory, pif_memory):
  - SB/SH write the whole 32-bit word, with the register shifted into its byte lane.
  - SD writes only the upper word.
  - Applies to SP memory, PIF RAM, RCP registers and the cart latch.
- **CPU change for the above:** `bus_write` no longer masks the store value. The `Vr4300Bus` contract now says bits above the low `size` bytes hold the rest of the source register (NOT FROM THE MANUAL). Memory-like devices still use only the low bytes. test_cpu_store_to_rcp fails with the old masking (checked).
- **PI DMA cart→RDRAM:** ported the ares algorithm (pi/dma.cpp):
  - 128-byte blocks that never cross a 2 KiB RDRAM page.
  - Misalignment holes; a short first block is written bytewise.
  - The DRAM address is rounded up to 8 after each block.
  - Checked against nemu64-test's own expected-value formulas (small, misaligned, cross-page, end-of-page), re-implemented in test_pi_dma_edges.
- **MI repeat mode** (MI_MODE bit 7): the next RDRAM write fills length + 1 bytes, wraps within its 2 KiB page, then the mode clears. Port of ares mi/bus.hpp; checked with mi/repeat.rs's formulas for SB/SH/SW/SD and Wrap2KiB.
- **RDRAM registers** (0x03F00000–0x03FFFFFF): read-only fixed pattern `b4190010 0 2b3b1a0b 0 0 0 101c0a04 0 ...`, repeating every 0x40 bytes (rdram_regs.rs).

**Changed expectations** (history comments are in tests/test_n64sys.c):
- RDRAM register read: was 0 ("not modelled").
- Read after a ROM write: now returns the latch first.
- 5-byte PI DMA: was 6 bytes, DRAM +6. Now 5 bytes, DRAM +8.

**Mutation check:** 24 mutations of the new code, all caught (3 needed rewriting to compile under -Werror).

**What's left** (bucket names from the triage section):
- RSP, RDP and caches (not modelled).
- C (6 contradictions, approved: hardware).
- D (48 silent cases, approved: hardware, marked NOT FROM THE MANUAL).
- E (RE user mode; TagLo/TagHi/PErr/CacheErr).

## The six approved contradictions: switched to hardware (2026-12-03)

The user approved following hardware for all six. Each change is marked
"CONTRADICTS THE MANUAL (user-approved: follow hardware)" in code and tests,
and keeps a history comment.

| Change | Manual | Hardware (now) | Source |
|---|---|---|---|
| DIV by zero, Lo | 0x7FFFFFFF / 0x80000001 (App. B.1.6 VR4300 row) | -1 for dividend >= 0, +1 for < 0; Hi = dividend | arithmetic/div.rs |
| MULT operands | rs[31:0] × rt[31:0] | rs as 64-bit, rt as 35-bit signed, low 64 bits of product, HI/LO sext32 | arithmetic/mul.rs (comment states the model) |
| LWR | always (temp31)^32 ‖ temp | sign-extend only when the whole word is loaded (vAddr&3 == 3); otherwise keep rt[63:32]. LWL unchanged (always sign-extends), as ares | tlb64/mod.rs, rdram/mod.rs, ares |
| FCR0 | Imp 0x0B | 0x00000A00 | CFC1 / CTC1 (index 0) |
| BC1 with rt 4..31 | "*" = RI | FPE, Cause E (other reserved COP1 encodings already did this) | exception_instructions/reserved.rs |
| TLBP | compares VPN2, ASID | also compares R (EntryHi 63:62) | "TLB: Use and match via TLBP" |

**Tests:**
- Changed expectations: test_div_by_zero_appendix_b (all 7 lines, old Lo in a comment), the last test_mult line, the LWR line in test_lwl_lwr_sign_extension, the FCR0 checks in test_cfc1_ctc1, the BC1 loop in test_unimplemented_operation, and the R case in test_tlbp (also given R = 3 in the bit-39 case so that case still isolates bit 39).
- New: test_mult_hardware_operands (16 nemu64 vectors) and test_lwr_keeps_upper_hardware. Both also add nemu64 DIV vectors.
- Revert check: putting back each old behavior fails its tests (DIV0 9, MULT 16, LWR 4, FCR0 2, BC1 56, TLBP 2 failures).

**Results:**
- nemu64-test: **Failed 427 of 4637** (was 484; the 57 bucket-C failures are fixed).
- Dillon's ROMs: 26 of 26.
- Unit tests: 472,019 checks, 0 failures.

**Unresolved: a new contradiction, not changed, to ask the user.**
- CVT.S.D and CVT.D.S of infinity or a quiet NaN (12 nemu64-test cases, "COP1: CVT.S.fmt"/"CVT.D.fmt").
- Manual 8.2.7 "Restrictions": a NaN, infinity or denormal operand raises an unimplemented operation (FPE, E). That is what the code does now.
- Hardware: infinity converts to infinity with no flags; a quiet NaN gives the default NaN with V set (no trap while V is disabled).
- This is outside the six approved, so per the standing rule it waits for the user.


## Silent cases and manual gaps from the nemu64-test triage (2026-12-03)

The standing rule is "follow hardware where the manual is silent or says undefined". Each case is marked
NOT FROM THE MANUAL in code and tests. Source: nemu64-test, plus ares where
the test only shows the effect.

**Results:**
- nemu64-test: **Failed 372 of 4637** (was 427).
- Dillon's ROMs: 26 of 26.
- Unit tests: 472,652 checks, 0 failures (-Werror, ASan/UBSan).

| Case | Hardware behavior now implemented |
|---|---|
| Address Error (AdEL/AdES), all sources: load/store alignment, segment errors, fetch | Context, XContext and EntryHi are loaded from the bad address as for a TLB exception (BadVPN2, R; ASID kept). 6.4.7 names only BadVAddr. |
| CACHE with an address not word-aligned | AdEL (the manual lists Address Error for CACHE without a rule) |
| JAL/JALR/BGEZAL in another jump's delay slot | links to the first jump's target + 4 (the manual does not define a jump in a delay slot) |
| Unused CP0 registers 7, 21–25, 31 | read the last value written to any CP0 register (MFC0 sign-extends, DMFC0 all 64 bits) |
| CFC0, CTC0, BC0 (COP0 rs 2, 6, 8) | inert, no exception. My earlier code treated them as gamma (RI), which was a misreading of Figure 16-1: they are COPz encodings with no CP0 operation. test_reserved_instructions dropped them from its RI list, with history; a new test pins them as inert. |
| PRId Rev | 0x22 (PRId 0x0B22); the manual gives no Rev |
| Random with Wired > 31 | counts down modulo 64 and reloads 31 on reaching Wired. Identical to the manual for Wired <= 31. |
| TLB PageMask | the upper bit of each bit pair is kept (0x2000 → 0, 0x4000 → 0x6000) |
| TLB EntryLo | bits 25:1 + G are stored (0x3FFFFFFF → 0x03FFFFFE) |
| FPU registers | see below |

**FPU register model.** `fgr[]` is now the 32 physical 64-bit registers:
- FR=0 32-bit FGRs: even = low half of `fgr[n]`, odd = high half of `fgr[n-1]`.
- Where the manual says undefined, ares's hardware model applies:
  - fs operands use `fgr[fs & ~1]` when FR=0; ft uses `fgr[ft]`.
  - Results go to `fgr[fd]`; a 32-bit result zeroes the upper half.
  - MOV copies all 64 bits.
  - A change of FR keeps the physical registers.
- Test helpers set_s/set_d/get_s/get_d now implement the Figure 7-1 view on the physical registers (history comment).
- test_fr_register_modes uses them instead of raw `fgr[]`; the values are unchanged.

**Manual gaps fixed (from the manual):**
- **PErr:** bits 7:0.
- **CacheErr:** read-only 0.
- **TagHi:** 0.
- **TagLo:** PTagLo 27:8 and PState 7:6; the rest reads 0.
- PErr, CacheErr and TagHi agree with hardware.

**Tininess (manual-conformance bug):** 8.2.6 defines it as "after rounding, exponent unbounded". A MUL, DIV or CVT result that rounds to exactly ±2^Emin is now rechecked with the exact value doubled (exact scaling). The new vectors were verified with exact rational arithmetic. The nemu64 DIV.S min-normal/1.0000001 cases now pass.

**Revert check:** putting back each old behavior fails its tests. The first pass found that three FPU-model reverts went unnoticed; test_fpu_register_model_not_from_manual was added, and all are caught now.

### New direct contradictions: not changed, waiting for the user

They are outside the six approved, so per the standing rule they are batched here:

1. **CVT.S.D / CVT.D.S of infinity or a quiet NaN** (12 nemu64 cases).
   - Manual 8.2.7: unimplemented operation (E). This is what the code does now.
   - Hardware: infinity → infinity, no flags; QNaN → default NaN with V.
2. **Address not sign-extended in 32-bit mode** (LW/SW, 2 cases).
   - Manual, every load/store page: "In the 32-bit Kernel mode, the high-order 32 bits are ignored during virtual address creation". This is what the code does now; test_address_calculation pins it.
   - Hardware: AdEL/AdES with the full 64-bit BadVAddr.
   - The earlier triage put this under "silent"; that was wrong.
3. **TagLo write mask** (1 case, plus a knock-on failure in nemu64's TagHi test, which reads TagLo).
   - Figure 5-18: bits 31:28 and 5:0 are RFU and read 0. This is what the code does now.
   - Hardware: all 32 bits read back (0x89ABCDEF).

**Reverse endian (RE): done (2026-12-03).** It was a manual feature that hadn't been implemented.
- ReverseEndian = Status.RE in User mode with EXL = ERL = 0 (16.1).
- Loads and stores use the manual's Operation transforms: pAddr xor 7 for bytes and the LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR group, xor 6 for halfwords, xor 4 for words (also LL/SC, LWC1/SWC1). Doublewords are unchanged.
- Instruction fetch is reversed too (a word access, xor 4). The manual says only "the endian in the User mode is reversed" (9.3.4); nemu64 confirms it for fetch.
- Tests: test_reverse_endian and test_reverse_endian_fetch. Every expected value was checked two ways: the manual's xor formula and a little-endian reading of the bytes.
- Revert check: all 8 removals are caught.
- nemu64-test: **Failed 365 of 4637** (all 7 RE tests pass). Dillon's: 26 of 26. Unit tests: 472,765 checks, 0 failures.

### The three new contradictions: switched to hardware (user-approved, 2026-12-03)

Every changed expectation keeps its old value in a history comment. New tests fail under the old behavior; the revert check confirms all four reverts are caught.

1. **CVT.S.D / CVT.D.S.**
   - Infinity converts with no flags.
   - An S-NaN (fraction MSB set) gives the default Q-NaN (0x7FBFFFFF / 0x7FF7FFFFFFFFFFFF) with V, or a trap if V is enabled.
   - A Q-NaN or a denormal is still E, as in the manual.
   - **Correction to what I told the user:** I first said "quiet NaN converts". nemu64 uses IEEE-2008 names, where its "qNAN" values (fraction MSB set) are the VR4300's *signaling* NaNs. Its "signalling" NaNs (MSB clear, the VR4300's quiet ones) still raise E on hardware. The change is that narrower one.
   - Tests: test_cvt_inf_snan_hardware. test_convert_float_formats keeps the Q-NaN/denormal E checks and has its three changed lines in a history comment.
2. **Addresses not sign-extended with 32-bit addressing.**
   - data_translate raises AdEL/AdES (full 64-bit BadVAddr, Context/XContext loaded) when base + offset is not a sign-extended 32-bit value.
   - This covers every load/store (all go through data_translate), including LWC1/SWC1 and LL/SC.
   - CACHE is unchanged: no evidence for it, and it doesn't translate here.
   - The overflow case (sign-extended base + offset leaving the 32-bit range, e.g. 0x7FFFFFF8 + 8) follows from the same 64-bit sum. nemu64 only tests the base case.
   - Test changes:
     - test_address_calculation's p.441 check now expects AdEL (history comment).
     - test_load_bus_error / test_store_bus_error used KSEG0 - 1 (0xFFFFFFFF7FFFFFFF, not sign-extended). Their DBE check moved to 0x7FFFFFFF, and the old address is now an extra AdEL/AdES check.
     - New: test_address_not_sign_extended.
3. **TagLo.**
   - Keeps all 32 bits.
   - test_tag_perr_cacheerr has a history comment.
   - Side effect: nemu64 "cache: Cache write unused bits" now fails. It stores TagLo into a cache line and loads it back, expecting the cache tag to drop the unused bits (0x0FFFFFC0). It passed before only because the register mask stood in for the missing cache. It belongs to cache emulation.

**Results:**
- nemu64-test: **Failed 350 of 4637** (365 before: 16 fixed, 1 new as above).
- Dillon's: 26 of 26.
- Unit tests: 472,885 checks, 0 failures (-Werror, ASan/UBSan).

**Open:** the remaining nemu64 failures are caches, RSP/RDP and other system features (from the earlier triage; this run's full list hasn't been re-sorted).

## RSP step 1: scalar unit and system wiring (2026-12-03)

**Sources:**
- Documented: n64brew wiki "Reality Signal Processor/CPU Core" and "/Interface". Where the wiki defers to "standard MIPS documentation", the VR4300 manual's 32-bit instruction pages.
- Hardware: nemu64-test's RSP tests.
- Raw wiki pages are saved in the scratchpad (dl/n64brew).

**Implemented** (`src/rsp.c`, `src/rsp.h`):
- Every scalar-unit instruction. ADD/SUB never trap, and LWU behaves like LW (hardware).
- 12-bit PC that wraps at 0xFFC; branch and jump targets and links are 12-bit.
- Delay slots, including BREAK in a delay slot.
- DMEM accesses use bits 11:0, may be misaligned, and wrap 0xFFF → 0x000.
- MFC0/MTC0: c0–c7 are the SP registers and c8–c15 the DP registers, shared with the CPU.

**System** (`src/n64sys.c`):
- SP_PC is the RSP's PC. Writing it discards a pending branch; a halt keeps it.
- Clearing HALT runs the RSP. BREAK sets HALTED and BROKE, plus the SP interrupt if INTBREAK is set.
- The RSP can halt itself through SP_STATUS, which sets HALTED without BROKE.
- SSTEP halts after one instruction.
- The RSP can start SP DMAs and use the semaphore.
- History: starting the RSP used to fake an immediate BREAK. `test_sp_status` now runs a real BREAK at IMEM 0 (history comment) and also checks SP_PC.

**Tests:**
- `tests/test_rsp.c`: 8 suites; nemu64 vectors are reproduced for LW/LWU/SW, J/JAL/JR/JALR, BREAK and wrap-around.
- `test_n64sys.c`: 5 new system suites — CPU↔RSP signalling in parallel, RSP self-halt, single-step, RSP-driven DMA/semaphore/DP registers, clock ratio.
- Mutation check: 25 planted bugs. One survived: running a missing opcode as ADDU went unnoticed because the test's encodings had rd = 0. I strengthened the test; all 25 are caught now.

**Results:**
- Unit tests: 473,485 checks, 0 failures (-Werror, ASan/UBSan).
- Dillon's: 26 of 26.
- nemu64-test: **Failed 209 of 4637**, down from 350: 142 fixed, 1 new.
  - The new one, "RSP VRNDN (accumulator itself overflowed)", is a vector test that passed before only because the fake BREAK left its expected values untouched. It belongs to step 2.
- Every non-vector RSP scalar test passes. The remaining RSP failures are:
  - the vector unit (step 2);
  - "RSP hidden flag register" and the RCP/RSQ tables (step 2);
  - "RSP STATUS: start-valid", which checks that the RDP freezes (RDP step).

**Uncertainties (no source either way, marked NOT FROM THE WIKI):**
- Opcodes the wiki lists as missing (MULT/DIV family, traps, SYSCALL, likely branches, 64-bit, LWL/LWR...) run as no-ops. No hardware test covers them.
- MFC0/MTC0 with rd 16–31 use rd & 15.
- Clock ratio: 2 RSP instructions per 3 CPU steps (62.5 vs 93.75 MHz); RSP stalls are not modelled.

**For the user: wiki vs hardware.**
- SP_SEMAPHORE: the wiki says the bit "behaves normally on reads and writes" (so writing 1 would leave it set).
- nemu64-test (rsp/registers.rs): "If Semaphore is written to (value doesn't matter), the next read will return 0".
- The code has followed hardware since the system-layer work; `test_rsp_cop0_registers` pins it.
- **Decision (user, 2026-12-03): keep hardware.**

## RSP step 2a: vector registers, moves, loads and stores (2026-12-03)

**Sources:**
- The n64brew wiki is specific about the scalar loads/stores (LBV..LDV, SBV..SDV), LQV/LRV and the moves. For everything else it only gives the name.
- Undocumented behavior follows hardware (user rule): nemu64-test's vector tests, whose models state hardware behavior as formulas.
- The general algorithm comes from ares (n64/rsp/interpreter-vpu.cpp). I checked ares algebraically against every nemu64 formula; they agree everywhere except one LFV case (below).
- Ares and the wiki agree wherever the wiki is specific, including the wiki's LQV/LRV examples. A unit test reproduces those examples.

**Implemented:**
- 32 vector registers.
- VCO/VCC/VCE: CTC2/CFC2 use index & 3, with 3 also selecting VCE. VCE is 8 bits and never sign-extended (hardware; the wiki is silent).
- MFC2/MTC2: at e = 15, MFC2 wraps and MTC2 doesn't (wiki).
- Loads: LBV/LSV/LLV/LDV/LQV/LRV/LPV/LUV/LHV/LFV/LTV; LWV does nothing (hardware).
- Stores: SBV/SSV/SLV/SDV/SQV/SRV/SPV/SUV/SHV/SFV/SWV/STV.
- Vector computational instructions are still counted, not run (step 2b). History: in step 1 LWC2/SWC2 were counted too; `test_rsp_missing_ops_not_from_wiki` now expects 1 (comment).

**Tests:**
- test_rsp_vector_moves, test_rsp_vector_loads, test_rsp_vector_stores: about 276,000 new checks.
- nemu64's expected-value formulas are ported into C and swept over the same misalignment × element sets, including the DMEM-wrap variants (0xFD0/0xFE0/0xFF0).
- Mutation check: 23 planted bugs, all caught.
  - The first "LWV loads" version changed nothing (there is no LWV case), so it was replaced by an ares-style LWV load.
  - Three versions didn't compile under -Werror and were rewritten.

**Results:**
- Unit tests: 750,123 checks, 0 failures.
- Dillon's: 26 of 26.
- nemu64-test: **Failed 170 of 4637**, down from 209. All 39 vector load/store/move tests and "RSP hidden flag register" pass; no new failures.

**Uncertainties:**
- **LFV lane 0 with e = 1.** Ares reads byte (misalignment − e); nemu64's model uses (misalignment + e). With nemu64's data (each byte = its address) the two differ by 2, which has the same bit 0. Bit 0 is the only bit that reaches the stored byte, so its test can't tell them apart. I used ares's regular pattern; no hardware evidence either way.
- **Wiki typo:** the wiki's opcode table lists SWV at 0x01, which collides with SSV. Ares and nemu64 put SWV at 0x0A.
- Unassigned LWC2/SWC2 opcodes (above 0x0B) are no-ops; untested.

## RSP step 2b: vector arithmetic, multiply, logic (2026-12-03)

**Sources:**
- The wiki documents the accumulator (8 × 48 bits; VSAR slices), signed/unsigned clamping, the broadcast modifier table, and a one-line description per instruction.
- The exact arithmetic follows hardware: nemu64-test op_vm*.rs (hardware-captured tables), op_vector_arithmetic.rs (per-lane models), op_vmacq.rs, op_vrndn/p.rs and op_vsar.rs. The algorithm is as in ares.

**Implemented:**
- Accumulator.
- VMULF/VMULU/VMACF/VMACU, VMUDL/M/N/H, VMADL/M/N/H, VMULQ, VMACQ, VRNDN/VRNDP.
- VADD/VSUB (carry from VCO, which is then cleared), VABS, VADDC/VSUBC (VCO carry/borrow and not-equal bits).
- VSAR, the six logic ops, VNOP/VNULL.
- Every unassigned opcode (VSUT, VADDB..VSUM, VEXT*/VINS*, 0x1E/1F/2E/2F/3B): vd = 0 and accumulator low = vs + vt (hardware).
- Compares/selects (2c) and VRCP/VRSQ/VMOV (2d) are still counted, not run. History: `test_rsp_missing_ops_not_from_wiki` now uses VLT as its pending op; VMULF was expected to be counted before (comment).

**Clamping (no contradiction):** the wiki's "signed clamping" doesn't say which bits are clamped. Hardware matches one reading: clamp the 48-bit accumulator to the 32-bit signed range, then extract the slice. That gives the mid slice 0x8000/0x7FFF and the low slice 0x0000/0xFFFF (VMADL/VMADN). With this reading VMUDL/VMUDM/VMUDN never saturate, which matches their hardware results. Unsigned clamping is exactly the wiki pseudo-code applied to bits 47:16.

**Tests:**
- 10 new suites, about 1.44 million checks.
  - The wiki broadcast table, lane by lane.
  - The wiki clamping definitions.
  - All 39 nemu64 multiply table cases, each run as nemu64's own program. tests/rsp_vu_hw_tables.h is generated by tools/gen_vu_tables.py from the nemu64-test sources.
  - The 48-bit wrap (VMADH overflow test values).
  - nemu64's per-lane models ported as oracles: 16 elements × 16 flag settings × 5 register-aliasing configurations × broadcast variants, for VADD/VSUB/VABS/VADDC/VSUBC, the logic ops, the 19 unassigned opcodes and VNOP/VNULL.
  - VSAR for all e.
  - VMACQ against nemu64's simulate() over 2000 accumulator sets.
  - VRNDN/VRNDP tables for every even and odd vs.
- Mutation check: 31 planted bugs.
  - 30 caught. "VRNDN/VRNDP at accumulator 0" survived at first and is now covered by a new test.
  - One survivor, "write vd before reading all operands", is equivalent: operands are copied first.

**Results:**
- Unit tests: 2,195,095 checks, 0 failures.
- Dillon's: 26 of 26.
- nemu64-test: **Failed 81 of 4637**, down from 170. 89 fixed (every arithmetic/multiply/logic test, including all the accumulator-overflow tests), no new failures.

**Uncertainty:** VRNDN/VRNDP with an accumulator of exactly 0. VRNDN doesn't add and VRNDP does (ares; "round negative/positive"). No hardware test covers it.

## RSP step 2c: compares and selects (2026-12-03)

**Sources:**
- The wiki gives only a one-line description of each of VLT, VEQ, VNE, VGE, VCL, VCH, VCR and VMRG. All flag and result behavior is therefore hardware (NOT FROM THE WIKI): nemu64-test's per-lane models in op_vector_arithmetic.rs.
- Implementation as ares. I checked ares against each nemu64 model by hand (the VCC/VCO/VCE formulas for all eight ops) and they agree.
- Nothing contradicts the wiki.

**Behavior:**
- VLT/VEQ/VNE/VGE: VCC low = the comparison (equal values use VCO); vd = vs if set, else vt. The VCC high half and VCO are cleared; VCE is kept.
- VCH/VCR set all of VCC. VCH also sets VCO and VCE; VCR clears them.
- VCL uses VCO/VCE from a previous VCH (with VCO high set, the existing VCC is used rather than recomputed), then clears VCO and VCE.
- VMRG: VCC low selects vs, else vt. VCC is kept, VCO cleared.
- Accumulator bits 15:0 = vd.
- History: `test_rsp_missing_ops_not_from_wiki` now uses VRCP (pending, 2d) instead of VLT (comment).

**Tests:** `test_rsp_vu_compare_select_not_from_wiki`, about 1.87 million checks.
- nemu64's models are ported as oracles on its own input vectors: 16 elements × 16 VCO/VCC/VCE settings × 5 register-aliasing configurations, plus vs broadcast for VLT..VMRG.
- An extra sweep runs every pairing of eight edge values through the same models.

**Mutation check:** 21 planted bugs. 20 caught; one is equivalent ("VCH same-sign VCC low from vs instead of vt": the signs are equal in that branch).

**Results:**
- Unit tests: 4,067,735 checks, 0 failures.
- Dillon's: 26 of 26.
- nemu64-test: **Failed 73 of 4637**, down from 81. All 8 compare/select tests fixed, no new failures.

## RSP step 2d: VMOV, VRCP/VRCPL/VRCPH, VRSQ/VRSQL/VRSQH (2026-12-03)

**Sources:**
- Wiki "Single-lane instructions": encoding, de = vd_elem & 7, and the se pseudo-code. VMOV follows the se rule, which equals the broadcast table applied at lane de. nemu64 confirms this for VMOV on all e × vd_elem.
- Tables, algorithm and hidden registers follow hardware (NOT FROM THE WIKI). The tables are generated as in ares rsp.cpp, which nemu64's "verify table" tests check against hardware. RSQ uses a binary search with the same result as ares's count-up loop.
- **WIKI CONTRADICTION, APPROVED BY THE USER 2026-12-04 (hardware kept):** VRCP/VRCPL/VRSQ/VRSQL/VRCPH/VRSQH read source lane `e & 7` for every e. That is hardware: nemu64 "register and element combinations" sweeps all 16 e and passes only this way. For e < 8 it contradicts the wiki's se rule. Implemented as hardware, matching every previous decision. Easy to revert if the user prefers the wiki.

**Behavior:**
- All seven instructions set accumulator low = vt with the broadcast applied; high and mid are unchanged.
- Hidden state (div_in, div_dp, div_out): VRCPH/VRSQH latch the high input and set valid. VRCPL/VRSQL use it only if valid. VRCP/VRSQ/VRCPL/VRSQL clear valid. VRCPH/VRSQH output the high half of the last result.
- History: the step-1 pending-op counter (`vu_unimplemented`) is removed because every VU op now runs. `test_rsp_missing_ops_not_from_wiki` now checks that the four instructions execute (comment).

**Tests:**
- New suites, about 346,000 checks.
  - Every single-lane op × all e × all 32 vd_elem. VMOV uses the wiki's se pseudo-code written out literally.
  - Every 16-bit input for VRCP and VRSQ.
  - 32-bit inputs through H/L/H: nemu64's 32 values plus 20,000 random ones.
  - Hidden-register sequences with nemu64's hardware constants.
- The oracle is nemu64's own rcp()/rsq() with its own table layout, a formulation independent of the implementation.
- Note: nemu64's "read high VRCPL/VRSQL" values depend on the VRSQH that ends the previous test on hardware. The unit test reproduces that state explicitly.
- Mutation check for 2d (done after the first commit): 17 planted bugs, all caught. "Negated input off by one" is caught by UBSan (signed overflow abort).
  - "VRCP/VRSQ use the latched high half" was first written as an equivalent mutation (it didn't change which ops use the latch).
  - Rewritten as "every op uses the latch", it was caught once a new test was added: VRCP/VRSQ after VRCPH give the 16-bit result. Hardware basis: in nemu64's "VRCPH register combinations", each run ends with VRCPH and the next run's VRCP still gives the 16-bit result.
  - Unit tests now: 4,414,210 checks, 0 failures.

**Results:**
- Unit tests: 4,414,204 checks, 0 failures.
- Dillon's: 26 of 26.
- nemu64-test: **Failed 53 of 4637**, down from 73. All 20 reciprocal-group tests fixed, no new failures. The only RSP failure left is "STATUS: start-valid" (RDP, later step).

## RDP step 3a: command interface, command parsing, FILL-mode rectangles (2026-12-03)

**New module:** src/rdp.c/.h. n64sys maps the DP registers to it; they mirror every 0x20 bytes (wiki). The RSP reaches the same registers through COP0 c8–c15, as before.

**Sources:**
- n64brew wiki "Reality Display Processor/Interface" and "/Commands".
- nemu64-test rdp/mod.rs (hardware) where the wiki is silent.

**Implemented:**
- START/END masked to 0xFFFFF8. END is exclusive.
- START latches and sets START_PENDING. END starts the transfer, extends the running one (incremental), or, while a transfer is running, sets END_PENDING (double buffering). START/END read back the pending values; CURRENT reads the running transfer.
- FREEZE pauses. FLUSH terminates.
- XBUS fetches from DMEM: the address wraps at 4 KiB while CURRENT doesn't (hardware: the "overflowing dmem" test).
- Commands are fetched into a FIFO and executed once all their words have arrived, using the wiki's lengths: triangles 4/+8/+8/+2 words, texture rectangles 2, everything else 1.
- SYNC_FULL clears PIPE_BUSY/GCLK and raises the MI DP interrupt (wiki).
- FILL mode, per the wiki:
  - SET_COLOR_IMAGE, SET_SCISSOR, SET_OTHER_MODES (cycle type), SET_FILL_COLOR, FILL_RECTANGLE.
  - Upper-left rounded down, lower-right rounded up, both edges inclusive.
  - The scissor is inclusive on the right and exclusive on the bottom.
  - The color repeats as 32/16/8-bit.
- Every other drawing command is parsed and counted (`not_drawn`) for later steps.
- **History:** before 3a, any DPC_END write raised the DP interrupt (placeholder). `test_mi` now runs a real SYNC_FULL and also checks that END alone doesn't raise it (comment).

**Hardware where the wiki is silent (NOT FROM THE WIKI):**
- CBUF_READY reads 1 (the wiki says "?").
- GCLK is set alongside PIPE_BUSY when a transfer starts.
- CMD/TMEM/DMA_BUSY read 0 because the RDP is untimed; commands run as soon as they are fetched.
- The CLOCK and busy counters read 0 (not modelled yet).

**My choices (NOT FROM THE WIKI; no hardware evidence):**
- FLUSH moves CURRENT to the end of the transfer and drops partially fetched words.
- Setting and clearing a STATUS bit in the same write: clear wins.
- 16/8-bit fill: "even/odd pixel" is taken from the pixel's memory address (FILL writes 32-bit words). This only differs from pixel x when the image width is odd.
- 4-bit images ("crash" on hardware): nothing is drawn.
- Scissor interlace (field/odd) is parsed but not applied yet.

**WIKI CONTRADICTION, APPROVED BY THE USER 2026-12-04 (hardware kept):** the wiki says writing DPC_START while START_PENDING is set "will update the pending value". Hardware ignores the write (nemu64-test "RSP STATUS: start-valid": "Writes to start address should be ignored while start-valid is set"). Implemented as hardware.

**Tests:**
- tests/test_rdp.c: 10 suites, about 3,000 checks.
  - Masking, the pending logic, the "Flags during a run" sequence.
  - Commands split across END writes.
  - All 64 command lengths.
  - XBUS, including wrap.
  - Freeze plus double buffering, flush.
  - FILL rectangles in 16/32/8-bit, fractional rounding, scissor edges, 4-bit and the other cycle types.
  - SET_COLOR_IMAGE fields.
- test_n64sys: the DP mirror, and the RSP running an XBUS list through COP0.
- Mutation check: 24 planted bugs, all caught.

**Results:**
- Unit tests: 4,417,249 checks, 0 failures.
- Dillon's: 26 of 26.
- nemu64-test: **Failed 46 of 4637**, down from 53. All 6 RDP tests and "RSP STATUS: start-valid" (both values) fixed, no new failures. The remaining 46 are all CPU cache tests: CACHE ops and cache-line behavior, never in scope so far.

## RDP step 3b: triangle edge walker, FILL-mode triangles (2026-12-03)

**Sources:**
- Encoding: wiki "Fill Triangle". All 8 commands; the shade, texture and depth words are parsed and skipped.
- The wiki doesn't give the edge walker's exact pixel rules, and nemu64-test's triangle tests are behind its `experimental_rdp` feature (not in the ROM). So the walker follows **angrylion-rdp-plus** (`rdp/rasterizer.c`, `edgewalker_for_prims` and `render_spans_fill`), the hardware-derived reference, as ares was for the vector unit.

**Implemented:**
- Edges are walked in quarter-scanline steps from floor(yh). The minor edge switches to xl/dxldy at ym (wiki).
- x is clamped to the scissor in 1/8 pixels, with the sticky bit and the over/under flags. Crossing is tested at quarter-pixel precision.
- Subscanlines are valid in [max(yh, scissor top), min(yl, scissor bottom)), using bits 13/12 of yl/yh.
- A line is drawn if any subscanline is valid, the edges are not all over or all under the scissor, and the line has the field/keep-odd parity. Its pixels run from the major edge's extreme to the minor edge's.
- In FILL mode spans are filled with the fill color through the same pixel writer as rectangles. Angrylion also picks the 16-bit half by address, matching my 3a choice.
- In other cycle types the walker runs (spans are kept in `rdp.span` for later steps) and the triangle is counted in `not_drawn`.

**NOT FROM THE WIKI / uncertainties:**
- Not modelled: the FILL-mode "crash" cases (image read, Z enabled) and the wiki's hazard that right-major triangles in FILL mode may deadlock. They are drawn like any other triangle.
- **Source disagreement, rectangle vs triangle:**
  - The wiki says FILL_RECTANGLE is internally a left-major triangle. Through the walker:
    - a rectangle whose left edge, clamped to the scissor, is at or right of the scissor's right edge (the rectangle lies only in the last, inclusive, column, or the scissor has zero width) draws nothing;
    - by angrylion's handling of a fractional lower-right corner, it is rounded down.
  - The wiki's own rectangle description instead says lower-right is rounded up and the column is drawn.
  - FILL_RECTANGLE keeps following the wiki's description (3a). Test `test_rdp_rect_vs_triangle_last_column_not_from_wiki` documents the difference. No hardware evidence either way.

**Tests (tests/test_rdp.c, 12 new suites):**
- Hand-derived pixel grids: left- and right-major staircases, the ym switch, crossed edges (including crossing inside one pixel at quarter precision), and far edges (x < 0, x > 1024 px, yl beyond line 1024, a slope of 5000 px/line).
- The wiki's rectangle ≡ triangle equivalence, on 300 random integer rectangles and scissors.
- An independent plain-arithmetic model of the walker's rules against the implementation, on 3000 random triangles: random scissor, field mode, flat tops and bottoms, far vertices. 1319 of them draw something and 331 are clipped.
- Field mode, the extra words (0x08–0x0F identical), non-FILL modes, subscanline samples and the sticky bit.

**A test-harness bug I made and fixed before committing:** the model test's failure diagnostic reset its mismatch counter before the CHECK, so for a while that test could not fail. Mutation testing exposed it. Fixed; the real code passes the working test.

**Mutation check:** 33 mutants in total (28 in a first run, the survivors and uncompilable ones rewritten into a second run of 15, plus 2 new); all caught but one.
- First run: 6 survived (field widths, crossing, sign, last line, ylfar). The new tests above now catch all of them except ylfar.
- That survivor, "ylfar no extension", is equivalent: the extra line it walks is past the clipped bottom, all its subscanlines are invalid, and spans are reset before each walk.

**Results:**
- Unit tests: 4,425,262 checks, 0 failures.
- nemu64-test: 46 failures, unchanged and all CPU cache tests.
- Dillon's: 26 of 26.

## RDP step 3c-1: 1-cycle pixel pipeline, no textures, no Z (2026-12-03)

**Sources:**
- From the wiki ("Set Combine Mode", "Set Other Modes", "Set Key R/GB", "Set Convert", "Set Primitive/Environment/Blend/Fog Color", "Set Primitive Depth"):
  - the combiner (A − B)·C + D, its input tables, "1" = 256, and the 9-bit overflow rule (256–383 → 255, 384–511 → 0);
  - in 1-cycle mode only the second-cycle combiner and first-cycle blender configurations are used;
  - COMBINED reads the previous pixel (RH#003);
  - the blender p·a + m·b, divided by a + b for edge pixels when AA is on without force_blend;
  - the dither matrices and modes, including the alpha fallbacks;
  - the coverage destination modes, including "save without image read acts like full";
  - rectangles are exclusive in 1/2-cycle mode and are equivalent to a left-major triangle;
  - shade is invalid for rectangles (RH#004).
- The exact arithmetic follows angrylion (the same role as in 3b):
  - shade stepping and per-pixel correction (`rgba_correct`);
  - the coverage sample pattern and lookup;
  - `combiner_1cycle`, with A/B/D treating 0x180–0x1FF as negative and C sign-extending from bit 8;
  - chroma key;
  - `blender_1cycle`, its 5-bit weights and the hardware-divider table;
  - `z_compare`'s Z-disabled path (when to blend; blend shifts);
  - the 16/32-bit reads and writes;
  - partial reject, cvg × alpha and the alpha handling.

**RDRAM hidden bits:**
- Added to RdpBus and N64Sys (`rdram_hidden`): 2 bits per halfword.
- A halfword the RDP hasn't written reads as bit 0 repeated (angrylion's "clean" state).
- CPU writes don't change them (NOT FROM THE WIKI, as angrylion).
- FILL mode now writes them too.

**Not drawn yet (counted in `not_drawn`):** combiners that read texture inputs or the LOD fraction (only where they can affect the result), Z compare/update, 4/8-bit images in 1-cycle, 2-cycle, COPY.

**Not modelled:**
- Angrylion's "rejected pixel" hidden-bit writes.
- The FILL-mode crash cases.

**NOT FROM THE WIKI / uncertainties:**
- Noise and random thresholds use angrylion's LCG; the real generator is documented separately (Thar0/RDP-Noise). Tests check only the value sets and statistics.
- The blend divider: angrylion's table is exact (floor or one less) when A + B ≤ 1 (divisor ≤ 32). Beyond that it departs a lot from division (e.g. 1937/11 gives 181, not 176). Hardware unknown; one value is pinned as angrylion's.
- Angrylion's integer blender adds M·((B >> 3) + 1)/32, so B = 0 still contributes M/32. The wiki's real-valued m·b doesn't.
- Clamp coverage mode without blending writes coverage − 1. The wiki only describes the blended sum.
- Spans include the uncovered pixel under an exclusive right edge. It goes through the combiner, updating COMBINED, but isn't written.

**Sanitizer find in the implementation:** the shade correction left-shifted a possibly negative value (UB). Fixed to a multiply.

**Test history:**
- Two older tests (3a fill-rectangle "other cycle types" and 3b "not fill mode") asserted that 1-cycle draws nothing. That was true only until this step. They now cover 2-cycle and COPY only, with history comments; 1-cycle has its own suites.

**Tests (16 new suites):**
- Rectangle edges.
- The combiner against a wiki-written model on 400 random modes (4000 pixels, with saturation and wrap both exercised).
- Hand wiki values ("1" = 256, overflow).
- COMBINED from the previous pixel.
- Blender (force) exact and within 16 of the real formula.
- The divider through real edge pixels.
- Shade gradients from the wiki definitions (60 random triangles, including crossing 255 and 384).
- Dither matrices (wiki) and noise dither.
- Alpha dither modes.
- Coverage sample counts for edge fractions 0–7/8 on left and right edges.
- Coverage destination modes.
- The 16-bit format with hidden bits, and IA.
- Alpha compare, color_on_cvg, coverage as alpha, noise, chroma key, the not-yet cases.
- Gaps found by mutation.

**Test mistakes caught along the way** (all mine, none in the implementation):
- NOISE was modelled as 0 for input A.
- The uncovered edge pixel was missing from the combiner model.
- The wrong coverage mode in the divider test.
- A negative shift in the shade test.
- RGB dither left out of the alpha dither expectation.
- The blender's +1 weight left out of the key expectation.

**Mutation check:** 58 mutants, all caught. The first run left 10 survivors; new tests were added for those, and two weak tests were strengthened (color_on_cvg, clean hidden-bit read).

**Results:**
- Unit tests: 4,429,211 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3c-2: 2-cycle mode, no textures, no Z (2026-12-03)

**Structure:**
- The 1-cycle renderer was split into shared stages:
  - shade_pixel;
  - cc_eval, cc_final and cc_cycle0;
  - bl_eq and bl_final;
  - alpha_compare.
- 1-cycle and 2-cycle are two orders of the same stages.
- The 1-cycle suites pass unchanged. All 58 1-cycle mutants were re-targeted at the refactored code and rerun; results are below.

**From the wiki:**
- In 2-cycle the first cycle's combiner config feeds the second as COMBINED/COMBINED_ALPHA, with "no clamping occurring between combiner cycles".
- Code 0 of the second blender cycle's P and M is the first cycle's output.
- The field layouts of SET_COMBINE_MODE and SET_OTHER_MODES.
- The four 2-cycle pipeline bugs (RDP_Commands, "Set Other Modes"). Three are tested directly:
  - **Memory color from the previous pixel:** the first blender cycle outputs memory, and 2-cycle pixel x shows memory of x−1, where 1-cycle shows x.
  - **Shade alpha in the second cycle from the next pixel:** 2-cycle at x equals 1-cycle at x+1, and differs from 1-cycle at x.
  - **Alpha compare uses the next pixel's first-cycle alpha:** the drawn set shifts by one pixel against 1-cycle. The second cycle's alpha (0) is ignored.
- **Fourth bug, untested:** memory coverage from the previous pixel isn't observable without Z. Memory coverage only reaches the blender as memory alpha in B, and with Z off blshiftb = 4 forces that weight to 3. To revisit with Z.

**From angrylion (render_spans_2cycle_notex), NOT FROM THE WIKI:**
- The first blender cycle never divides: it is P·A + M·(B+1) >> 5, even on AA edge pixels.
- The first blender cycle can't pass P untouched. The tests' pass setting is A = 0, M = pixel, B = 1, giving M·32 >> 5 = M.
- The alpha compare value treats 0xFF as 256, as 1-cycle's pixel alpha does.
- The alpha compare value gets the dither of the pixel being drawn, not the next pixel's.
- Past the span's end the "next pixel" has no coverage. With coverage-as-alpha, the span's last pixel then compares 0.
- The first pixel of a line's memory color is the last pixel the previous line processed: the uncovered pixel under an exclusive right edge.

**Not modelled:** rejected-pixel hidden-bit writes (as in 3c-1).

**Test history:** the 3a FILL-rectangle and 3b "not fill mode" tests covered 2-cycle and COPY as not drawn. Now that 2-cycle draws, they cover COPY only, with history comments. The check count fell 521 from that.

**Tests (7 new suites):**
- The combiner against the wiki model: 600 random both-cycle configurations. In at least 30, clamping between cycles would change the result.
- The blender: both cycles exact, and the first cycle not dividing.
- The three pipeline bugs.
- The texture "not yet" cases for either cycle.
- Gaps found by mutation.

**Test mistakes caught along the way** (mine, none in the implementation):
- RGB D in cycle 0 drew 8 & 7 = 0, which is COMBINED (D's zero is 7).
- The texture case had C = 0, so the texture couldn't affect the result.

**Mutation check:** 21 2-cycle mutants. 5 survived the first run; tests were added for each, and all 21 are now caught.
- The 1-cycle mutants were re-targeted at the refactored code: 58 of 58 caught.
- Unit tests: 4,430,393 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-1: texture loading into TMEM (2026-12-03)

**Commands:** SET_TEXTURE_IMAGE, SET_TILE, SET_TILE_SIZE, LOAD_BLOCK, LOAD_TILE, LOAD_TLUT. There is no sampling yet. TMEM (4 KB, big-endian) and the 8 tile descriptors are in Rdp.

**From the wiki:**
- All field layouts.
- Load Tile:
  - the upper-left texel goes to the tile's TMEM address, and rows are `line` words apart, padded to whole words;
  - odd rows' 32-bit halves are swapped;
  - it updates the tile size.
- Load Block:
  - loads sh − sl + 1 texels word after word;
  - a u1.11 counter adds dxt per word and decides the odd (swapped) words;
  - more than 2048 texels writes nothing;
  - it sets the tile size to (sl, tl, sh, dxt).
- Load TLUT quadruples each 16-bit entry and also sets the tile size.
- upper_left offsets the RDRAM address.
- Loads wrap at the end of TMEM.

**Exact walk from angrylion** (tex.c loading_pipeline / edgewalker_for_loads, tmem.c get_tmem_idx).

**NOT FROM THE WIKI:**
- RGBA32 splits RG into the lower TMEM half and BA into the upper. This matches the programming manual's description.
- YUV splits each texel's bytes into the two halves.
- A 32-bit tile that isn't RGBA (unofficial) loads unsplit, with word 2j+1 overwriting word 2j. No source covers this; it's pinned as angrylion.
- Load Tile pad texels are the next RDRAM texels.
- A 4-bit texture image, or a TLUT spanning more than one line, "crashes" the pipeline. Nothing is written, and it's counted in load_crash.
- RDRAM reads past the end return 0.
- The 2048-texel limit counts sh − sl + 1, as libultra's lrs = texels − 1 implies; the wiki's "more than 2048 texels" doesn't say which way it counts.
- Angrylion itself has no 2048 limit; the wiki (hardware) wins here.

**Sanitizer find in the port:** angrylion's s/t accumulators rely on signed int overflow wrapping. That is UB in C and was flagged; they now use wrapping unsigned arithmetic.

**Tests (8 suites):**
- Fields on 200 random words.
- Load Tile 8/16-bit: 600 random loads, with fractional coordinates, all tile numbers, wrap, and every byte outside the expected writes checked untouched.
- The RGBA32/YUV splits: 400 loads.
- Load Block 8/16/32-bit: 600 loads, exact and imprecise dxt, the whole TMEM compared.
- The 2048 limit at 2047–2050.
- TLUT: 300 loads, plus the multi-line crash.
- The 4-bit crash and the read past the end of RDRAM.
- Non-RGBA 32-bit.

**Test mistakes caught along the way** (mine):
- The 32-bit Load Block model ignored that later words can land on earlier ones. It now builds the expected TMEM in load order.
- A guessed check-count threshold was replaced with the measured count (59088 → > 50000).
- The first non-RGBA32 expectation assumed a linear layout.

**Mutation check:** 29 mutants. 28 are caught, after one added test. 1 is equivalent: dropping the ^2 index flip on odd rows. Reachable loads always start index groups on a multiple of 4, so angrylion's bank sort undoes the flip and the swap comes only from the data swap, which is tested.

**Results:**
- Unit tests: 4,444,416 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-2a: point-sampled textures in 1-cycle, texture rectangles (2026-12-03)

**What's in it:**
- TEXTURE_RECTANGLE / _FLIP.
- Texture coordinates in the edge walker (s, t, w; triangles carry them too).
- Shift, clamp, mask and mirror.
- The texel fetch for every format.
- The YUV conversion (SET_CONVERT K0–K3).
- TEX0/TEX1 and their alphas as combiner inputs.

**Not yet** (counted in not_drawn): bilinear filtering, TLUT, perspective, LOD/detail/sharpen, the LOD fraction input, textures in 2-cycle, and COPY.

**From the wiki:**
- s, t belong to the pixel at (ulx, uly) and step by dsdx, dtdy (s10.5 / s5.10).
- Rectangles are left-major triangles.
- The shift table.
- Clamp gives the nearest texel within the tile; mask keeps that many integer bits; mirror flips.
- Tile (sl, tl) is coordinate 0.
- The convert matrix (R = Y + K0·V, G = Y + K1·U + K2·V, B = Y + K3·U, A = Y), used when bi_lerp_0 = 0.
- TEX1 in 1-cycle is the next pixel's TEX0 (RH#001).
- In FILL mode a texture rectangle acts as FILL_RECTANGLE.

**From angrylion (tex.c texture_pipeline_cycle non-TLUT point path, tcoord.c, tmem.c fetch_texel, rasterizer.c rdp_tex_rect / render_spans_1cycle_complete), NOT FROM THE WIKI:**
- Texel formats and their expansion by bit replication: 5→8 bits, IA4's 3-bit intensity, nibbles.
- Unofficial formats read a halfword as two bytes.
- Clamping is on when the mask is 0, and clamp comes before mask.
- Masks and mirror bits above 10 act as 10.
- The clamp compares with sh at quarter-texel precision.
- t addresses TMEM with its low 8 bits.
- The K scaling is (2K+1)/256 with rounding.
- TEX1 at the end of a span longer than 7 pixels, when the next line is drawn, comes from that line's start. The wiki says only "some ambiguity at scanline edges".
- For rectangles, t starts at the line uly is in, whatever its fraction, while s honours ulx's fraction.
- Texture Rectangle Flip exchanges the axes. That matches the SDK; the wiki has only the command.

**Test history:** 1-cycle `not_yet` case 0 (any TEX0 input) now draws. It now uses TEX0 with bilinear filtering, with a history comment.

**Tests (8 new suites):**
- All formats: 520 random rectangles × 192 pixels, colour and alpha, fractional and negative steps, random tile positions.
- Shift/clamp/mask/mirror against a wiki-rule model: 600 random tiles, with more than 500 each of wrap, mirror and clamp.
- TEX1 as the next pixel, plus the line-end rule.
- The YUV conversion: 100 random K sets.
- Flip.
- Scissor and fractional position.
- FILL/COPY/not-yet modes.
- Gaps found by mutation.

**Mutation check:** 40 mutants. 9 survived the first run: 5 had to be rewritten (4 didn't compile, 1 pattern was ambiguous), and 4 were real gaps, each now tested. Now 40 of 40 are caught.

**Results:**
- Unit tests: 4,447,542 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-2b: TLUT (palette) point sampling (2026-12-03)

**What's in it:** textures with tlut_en (other modes bit 47) in 1-cycle point sampling. Both entry types: RGBA16 (tlut_type 0) and IA16 (1). The YUV conversion applies to the looked-up entry when bi_lerp_0 is 0.

**Not yet:** bilinear filtering (TLUT bilinear included), 2-cycle texturing, perspective, LOD and detail.

**From the wiki:**
- The texel indexes the palette in the upper half of TMEM.
- CI4's index is the tile palette plus the nibble; CI8's is the byte.
- Entries are RGBA16 or IA16 by tlut_type.
- Load TLUT quadruples each entry.

**From angrylion (tex.c texture_pipeline_cycle TLUT branch, tmem.c fetch_texel_entlut_quadro_nearest, tile tlutswitch), NOT FROM THE WIKI:**
- Index by tile kind:
  - every 4-bit format except YUV indexes like CI4;
  - 4-bit YUV uses the byte's upper nibble, with no palette;
  - 8-bit formats, and YUV16/32, use the byte at the 8-bit address;
  - other 16/32-bit formats use the halfword's upper byte;
  - only the low half of TMEM is indexed.
- The point sample still goes through the 3-texel filter over the entry's four copies, using the fraction. Copies are read reversed (index ^ 3) on the upper triangle (sfrac + tfrac ≥ 32). YUV tiles use a halved s fraction for R/G and read B/A in the other order. mid_texel averages all four copies at (16, 16). A clamped axis drops its fraction.
- With equal copies, which Load TLUT always produces, the sample is exact. The filter only shows when TMEM holds unequal copies.

**Test history:** in `test_rdp_tex_rect_modes_not_yet`, flags[1] was TLUT. It is now detail texture (bit 50), still not drawn, with a history comment.

**Tests:**
- `tlut_point`: 560 rectangles. Palettes go in through LOAD_TLUT from RDRAM. Covers all 14 tile kinds, both entry types, colour and alpha, fractional coordinates, and 140 with the YUV conversion and random K.
- `tlut_copies_filter`: 14 cases with unequal copies. Expected values come from a separate Python transcription of angrylion's formulas, with two checked by hand.

**Mutation check:**
- First run: 27 mutants, 4 survived. Two more were void because they didn't compile.
- The surviving cases used symmetric copy values (0x10/0x30/0x50/0xF0), which hid the copy order and the upper threshold. The copies are now asymmetric; the old 5 cases are kept with recomputed expectations and 5 cases were added.
- Second run (9 mutants): the rounding constants, the centre formula's ~t3 and the t-clamp fraction survived. Fixed with fractions where rounding carries, a copy set exposing ~t3, and a t-clamp case.
- Now 29 of 29 caught (27 first-run mutants, the 2 non-compiling ones rewritten, plus 2 added).

**Results:**
- Unit tests: 4,449,250 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-3a: bilinear filtering in 1-cycle (2026-12-03)

**What's in it:** sample_type (other modes bit 45) for every texel format, with and without TLUT, and mid_texel (bit 44). With bi_lerp_0 = 0, the YUV conversion is applied instead of the filter. Point-sampled TLUT now runs on the same code path, and the 3d-2b tests still pass on it.

**From the wiki:**
- sample_type: "point-sampled (0) or 2x2 bilinear (1)".
- mid_texel: "3-point (0) or average mode (1)".

**From angrylion (tex.c texture_pipeline_cycle, tcmask_coupled; tmem.c fetch_texel_quadro, fetch_texel_entlut_quadro), NOT FROM THE WIKI:**
- The 3-point filter is t00 + fs(t10 − t00) + ft(t01 − t00) when fs + ft < 1, and from t11 otherwise, rounded to 1/32.
- Average mode applies only at the exact centre (16, 16). The formula is equivalent to (t00 + t10 + t01 + t11 + 2) >> 2, derived algebraically for the test model.
- The neighbour texel goes through the same wrap/mirror as coordinate + 1:
  - at the wrap point it is texel 0;
  - in mirrored repeats it is −1, or 0 at the turn.
- The neighbour row is (t & 0xFF) + step and is not masked again, so row 256 is real. When t wraps without mirroring, the step back is −(t & 0xFF).
- Clamping zeroes the fraction.
- YUV textures:
  - R/G use a halved s fraction (with s's low bit);
  - the chroma of the right-hand texels comes from s + 2·step;
  - YUV16/32 take Y from s + step;
  - YUV4/8 take the whole texel from s + 2·step and swap B/A diagonally when the R/G and B/A triangles differ.
- TLUT: texel k reads copy k of its own entry. YUV tile kinds step two texels.

**Gap found:** point-sampled YUV4, YUV8 and YUV32 had no test since 3d-2a. The format test covered only YUV16. They now have `test_rdp_tex_yuv_sizes_point`, and the model's texel decode was extended to them.

**Test history:**
- In 1-cycle `not_yet`, case 0 (TEX0 with bilinear) became TEX0 with texture LOD (bit 48).
- In `test_rdp_tex_rect_modes_not_yet`, flags[0] (bilinear) became sharpen (bit 49).
- Both are still not drawn, and both have history comments.
- The test model's texel and TLUT index helpers gained row-based variants (an unmasked row). The originals still mask t to 8 bits.

**Tests:**
- `bilerp_random`: 1200 random textures over 17 tile kinds, a third with TLUT palettes from LOAD_TLUT.
  - Random clamp/mask/mirror/shift with fractional tile edges, mid_texel on and off, colour and alpha, and a fifth with the YUV conversion.
  - Coverage per run: about 5300 upper-triangle pixels, 26800 lower, 229 exact centre, and 17000 at wrap/mirror edges.
- `bilerp_hand`: 8 cases worked by hand (lower, upper, centre with and without mid, wrap, mirror, clamp, unclamped).
- `bilerp_edges`: row 256, the −(t & 0xFF) wrap, and a YUV centre with mid.
- `tex_yuv_sizes_point`.

**Mutation check:**
- First run: 23 mutants, 18 caught. Two survived (row 256 masking, the YUV R/G centre flag) and three didn't compile.
- Added `bilerp_edges` and rewrote the three; now 23 of 23 caught.

**Results:**
- Unit tests: 4,453,192 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-3b: perspective correction, textured triangles (2026-12-03)

**What's in it:** persp_tex_en (other modes bit 51) in 1-cycle. The renderer now carries w (start, per-pixel step, scissor offset, and the next line's w for TEX1) alongside s and t. Textured triangles (s, t, w from the triangle's texture block) are now tested end to end. Before this step only rectangles were.

**From the wiki:**
- Bit 51 enables perspective correction.
- The texture block's s, t, w are s10.21 at (xh, floor(yh)), with d/dx, d/de, d/dy.

**From angrylion (tcoord.c tcdiv_persp, tcoord_init_lut, tclod_tcclamp; rasterizer.c), NOT FROM THE WIKI:**
- The divide:
  - w's low 15 bits are normalized, and the reciprocal is the hardware's 64-entry point/slope table interpolated linearly;
  - coordinate = s·rcp >> (13 − shift);
  - 16-bit overflow saturates to 0x7FFF / 0x8000, and w ≤ 0 gives 0x7FFF.
- The result is within about 1% of s·0x8000/w and exact at powers of two: w = 0x4000 doubles s, and 0x7FFF gives rcp 2^13 exactly, so s is unchanged.
- Texture rectangles have no w, so with perspective on every coordinate saturates.
- The test model states the divide in its own form. A separate Python transcription of angrylion matched it on 851,968 cases (every 16-bit w with 13 s values).
- The transcription's sign quirk (a product below −2^29 counts as positive overflow) can't be reached, because rcp ≤ 0x4000, so the model leaves it out.

**Observed and pinned (consistent with 3d-2a):** a left-major span with an integer minor edge ends at the minor-edge pixel itself. That pixel is uncovered and not drawn (walker span lx = xb). So the last drawn pixel's TEX1 is the next pixel along, and the next-line rule shows only for right-major spans here, or with a fractional right edge.

**Test history:** in `test_rdp_tex_rect_modes_not_yet`, flags[2] was perspective (bit 51). It is now LOD with detail (bits 48 and 50), still not drawn, with a history comment.

**Corrections made before the tests counted:**
- My hand value for w = 0x7FFF (texel 9) was wrong. The worked arithmetic gives rcp = 2^13, so the answer is texel 10. The test comment says so.
- The random generators had left shifts of negative values (UBSan). Replaced with multiplication.

**Tests:**
- `persp_triangles`: 400 random triangles, with and without perspective. 16,000 pixels, 3,356 saturated, 1,142 with w ≤ 0. Each pixel's sampled texel is read back from a (u, v)-encoded RGBA16 texture.
- `persp_hand`: 8 worked values.
- `persp_rect`.
- `persp_mutation_gaps`: right-major, left scissor, TEX1 in perspective including the next-line w, and w = 1 (the shift-14 doubling, seen through mask 10 with mirror).

**Mutation check:**
- First run: 22 mutants, 17 caught. Four survived: shift-14, w scissor offset, the next line's w, and the w step direction. One didn't compile.
- Added `persp_mutation_gaps` and rewrote the non-compiling one; now 22 of 22 caught.
- One mutant (the table shift) is counted through its test failure, because the sanitizer also stops it.

**Results:**
- Unit tests: 4,454,669 checks, 0 failures.
- nemu64-test: 46, unchanged (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-3c: texture LOD in 1-cycle (2026-12-03)

**What's in it:** texture LOD in 1-cycle mode:
- tex_lod_en (bit 48) selects the tile per pixel, from the primitive's tile plus the level;
- detail (bit 50) and sharpen (bit 49);
- the LOD_FRACTION combiner input (RGB C 13, alpha C 0);
- the triangle's maximum level (word 0, 53:51); texture rectangles use level 0;
- min_level from SET_PRIM_COLOR.

Every 1-cycle texture mode now draws. What's left: textures in 2-cycle, COPY mode, Z.

**From the wiki:**
- L = 32 · 2^(N − base);
- below min_level the base tile is used;
- detail and sharpen exist;
- texture rectangles use the base tile.

**From angrylion (tex.c / rasterizer.c: tclod_4x17_to_15, lodfrac_lodtile_signals, tclod_1cycle_current/next, render_spans_1cycle), NOT FROM THE WIKI:**
- **lod:** the larger of |Δs| and |Δt| between two later sample positions. A negative difference counts one less, and 0x4000 or more is distant.
- **Overflow:** any of the four coordinates over or underflowing the divide makes the LOD distant.
- **Level:** log2 of the low 8 bits of lod/32. It is distant at the maximum level, or at lod 0x2000 and above.
- **Fraction:** (lod·8 >> level) & 0xFF. It is 0xFF when distant and 0 when magnified, unless detail or sharpen is on (then lod·8 or min_level·8, plus 0x100 for sharpen).
- **Detail:** adds one tile when not magnified.
- **Sample positions:**
  - Each sample's LOD comes from its next and far positions: (+1, +2) normally.
  - Near the end of a span the far position is one pixel behind.
  - Near the end of a span it can instead come from the next line's start, depending on whether the span length plus scissor offset is over 7, exactly 7 or exactly 6.
- **State between primitives:** the tile and fraction carry from pixel to pixel through the TEX1 sample. Each span's first pixel computes its own.

**Decision, approved by the user 2026-12-04 (angrylion's 5 bits kept):** SET_PRIM_COLOR's min_level is 47:40 (8 bits) in the wiki, but 44:40 (5 bits) in angrylion. No hardware test settles it.
- Kept at 5 bits (hardware-derived), like the other pending items.
- It only matters for values of 32 and up.
- `test_rdp_lod_hand`'s last case (min_level written as 0x48) pins it and flips with the decision.
- The source comment said "wiki: 44:40" until this step. That was wrong, and it is now corrected.

**Test history:**
- `test_rdp_1cycle_not_yet` case 0 was TEX0 with LOD. It is now TEX0 with LOD and Z compare, not drawn because of the Z.
- In `test_rdp_tex_rect_modes_not_yet`, cases 0–4 (sharpen, detail, LOD with detail, LOD, the LOD-fraction input) now run in 2-cycle, where textures are not drawn yet.
- Both have history comments.

**Tests:**
- `lod_random`: 600 triangles, 10,392 pixels, against a model (m_lod_tri / m_lod) written in its own form.
  - Variation: LOD on and off, detail, sharpen, prim tile, min and max level, left- and right-major, widths 1–12, scissor, affine and perspective, w near 0.
  - Three passes: TEX0 tile, LOD fraction, TEX1 tile.
  - All 8 tiles were seen, and 4,114 fractions fell strictly between levels.
- `lod_hand`: 11 wiki-formula cases. k texels per pixel gives tile base + log2 k; k = 3 gives fraction 128, half way between levels; there are cases for magnified, max-level clamp, detail and min_level, plus the 5-bit min_level pin.
- `lod_rect`: rectangles always use their tile, with fraction 0xFF.
- `lod_mutation_gaps`: a one-pixel long span and a 7-pixel span taking positions from the next line, w ≤ 0 distant, lod 0x2080 (distant at 0x2000+, the detail fraction), and the alpha LOD input.
- `lod_persp_spans`: 400 perspective triangles with strong w gradients. Only these make the next-line position choices visible; with affine coordinates every pixel-to-pixel distance is equal. The next-line rule changed the tile 314 times. It also covers a near-only underflow.

**Mutation check:**
- First run: 36 mutants, 23 caught, 1 didn't compile (rewritten).
- Added the TEX1 pass, `lod_mutation_gaps` and `lod_persp_spans`. One of my own test cases was mis-set (both positions underflowed); I fixed it so only the near one does.
- Now every non-equivalent mutant is caught. Three are equivalent:
  - the 0x1C000 vs 0x18000 distant mask (bit 14 is already in lod);
  - masking lod/32 to 9 bits (log2_8 only looks at bits 1–7);
  - dropping the `lod < min_level` comparison (a 5-bit min_level is always below 32; this becomes testable if the decision goes to 8 bits).

**Results:**
- Unit tests: 4,458,960 checks, 0 failures (-Werror, ASan/UBSan).
- nemu64-test: the same 46 failures by name (cache only).
- Dillon's: 26 of 26.

## RDP step 3d-4a: textures in 2-cycle, no LOD (2026-12-03)

**What's in it:** texture inputs in 2-cycle mode:
- both samples per pixel;
- per-cycle filters (bi_lerp_0, bi_lerp_1);
- convert_one;
- the cycle-2 overlap.

Texture LOD and the LOD fraction in 2-cycle are still counted in not_drawn (3d-4b).

**From the wiki:**
- Cycle 1: TEX0 is the primitive's tile, and TEX1 is that tile plus one (mod 8).
- Cycle 2 (RH#002): "TEX0 refers to TEX1 and TEX1 refers to next pixel TEX0".
- bi_lerp_0 / bi_lerp_1 select conversion (0) or the bilinear filter (1) for the first and second cycle.
- convert_one makes the second filter's input "the result from the first texture filter cycle".

**From angrylion (render_spans_2cycle_complete, texture_pipeline_cycle, combiner_2cycle_cycle1), NOT FROM THE WIKI:**
- Both samples of a pixel are taken at the same coordinate.
- **Cycle 2's TEX1** is the next pixel along the span, also past the span's end on the same line.
- **Span-end sample:** when the next line is drawn and the span has 3+ pixels with the scissor offset, the next pixel's TEX1 comes from the next line's start. It uses the primitive's tile and the first filter's settings. Only the overlapped first cycle of the pixel past the end reads it (alpha compare, shade alpha).
- **convert_one** uses the first cycle's texel (9-bit signed):
  - without bilerp: converted again;
  - with bilerp, point sampled: every channel is its blue;
  - with bilerp, filtered: the 3-point filter weighted by its red/green, with its blue as the base (including the mid_texel centre).

**Test history:**
- `test_rdp_2cycle_not_yet`: the TEX0/TEX1 cases became LOD-fraction cases.
- `test_rdp_tex_rect_modes_not_yet`: sharpen and detail became sharpen/detail with LOD, and the plain 2-cycle TEX0 case became TEX0 with Z compare.
- Both have history comments.

**Tests:**
- `tex2_random`: 400 triangles × 4 combiner set-ups, one per texture input. Every prim tile appears, including 7 → TEX1 tile 0. The (u, v) texture has different shifts on odd tiles. Affine and perspective, scissor, left- and right-major.
- `tex2_span_end`: the next-line sample, seen through the wiki's alpha compare bug. Spans of length + offset 8, 4 and 3 are rejected at the end; 2 is not; the last line is not. The first filter's settings are shown by an RGBA16 texel whose alpha is 0 and blue 31.
- `tex2_filters`: 320 random runs. Every bi_lerp_0 / bi_lerp_1 / convert_one combination, random K values, point sampled (YUV16) and bilinear at texel corners (RGBA16), against the wiki's conversion formula.
- `tex2_convert_bilerp`: hand values 131 / 130 / 131 for the lower, upper and centre cases.

**Corrections made before the tests counted (all in my own new tests):**
- the scissor case was placed on the wrong side for a right-major span;
- the TMEM fill didn't cover the upper half;
- the texture-rectangle argument order;
- the first convert-bilerp values clamped to 0 (replaced; noted in the test).

**Mutation check:**
- First run: 29 mutants, 22 caught.
- Added the span length 3 case, the filtered variant and new hand values. Now 28 are caught.
- One is equivalent: not sign-extending Y in point-sampled convert, because the output is masked to 9 bits so ±512 cancels.

**Results:**
- Unit tests: 4,465,152 checks, 0 failures.
- nemu64-test: the same 46 failures by name.
- Dillon's: 26 of 26.

## RDP step 3d-4b: texture LOD in 2-cycle (2026-12-03)

**What's in it:** texture LOD (tile selection, detail, sharpen, the LOD fraction in either cycle) in 2-cycle mode. Every texture mode now draws in 1- and 2-cycle. Still not drawn (counted): Z compare/update, COPY mode, 4/8-bit colour images in 1/2-cycle.

**From the wiki:**
- L = 32 · 2^(N − base);
- TEX1 is the tile after LOD plus one.

**From angrylion (tclod_2cycle, tclod_2cycle_next, render_spans_2cycle_complete), NOT FROM THE WIKI:**
- **The LOD:** the larger difference between the pixel's coordinate and the next pixel's (+d/dx along the span) or the next line's (+d/dy, the triangle's DsDy field with its low 15 bits dropped). There is no "far" position as in 1-cycle. Any of the three positions overflowing makes it distant.
- **Tiles without detail:** TEX0 = base + level; TEX1 = one more, unless distant or magnified without sharpen.
- **Tiles with detail:** TEX0 = one more when not magnified; TEX1 = one beyond that unless distant or magnified.
- **Span ends:** where the next line's start is sampled (3d-4a), the next pixel's LOD fraction and TEX0 tile come from the next line's start against its +d/dy. The next-line sample's tile comes from the larger of that and its +d/dx. The wiki's alpha compare bug makes both visible.
- Each pixel's cycle 2 reads its own LOD fraction.

**Test-model corrections (my mistakes, not emulator changes):**
- **Right-major line start:** this step's tests are the first to use d/dy ≠ d/de. The edge walker's right-major line start then adds the 3b offset, 3/4 (d/de − d/dy), and the model now includes it. For vertical edges this applies to right-major only (do_offset = !flip).
- **Left-major span end:** a left-major span ends at the uncovered pixel min(xb, scissor) (as in 3d-3b), so the span-end rule never reaches a drawn left-major pixel.
- **Zero expected value:** a fraction of 0 was briefly read as "not drawn"; it now has a separate flag.

**Test history:** `test_rdp_2cycle_not_yet` and `test_rdp_tex_rect_modes_not_yet` keep their LOD cases and now add Z compare/update (not drawn for the Z), with history comments. The harmless case still draws.

**Tests:**
- `lod2_random`: 500 triangles × 7 combiner set-ups:
  - TEX0 tile;
  - TEX1 tile;
  - LOD fraction (cycle 1);
  - cycle-2 TEX1 (the next pixel's tile, from the next line at span ends);
  - alpha compare on TEX1 alpha;
  - alpha compare on the LOD fraction;
  - LOD fraction in cycle 2 only.

  The runs vary LOD on/off, detail, sharpen, min and max level, left/right major, the right scissor, separate d/de and d/dy, affine and perspective, including w near 0. Every tile appeared for TEX0 and TEX1, 386 span ends used the next line, and 7,168 fractions fell strictly between levels.
- `lod2_hand`: 8 wiki-formula cases (for example 2 texels/px gives tiles 3/4; 3 texels gives fraction 128; d/dy 4 texels per line dominates d/dx 1).
- `lod2_clamps`: one overflowing position at a time (+d/dy, the pixel itself, the next line's +d/dx).

**Mutation check:**
- First run: 29 mutants, 20 caught; one didn't compile (rewritten).
- Added the alpha-compare and cycle-2 passes, the w-near-0 runs, and `lod2_clamps`. Now 29 of 29 are caught.

**Results:**
- Unit tests: 4,472,212 checks, 0 failures.
- nemu64-test: the same 46 failures by name.
- Dillon's: 26 of 26.

## RDP step 3e-1: 4- and 8-bit color images in 1/2-cycle (2026-12-03)

**What's in it:** 1- and 2-cycle primitives now draw to 4- and 8-bit color images (COPY mode is next). What remains not drawn: Z compare/update, and COPY mode.

**From the wiki:**
- "all 8-bit modes behave identically": the format is ignored.
- "4-bit modes only write 0s as bytes".

**From angrylion (fbwrite_4/8, fbread_4/8), NOT FROM THE WIKI:**
- **Addressing:** a 4- or 8-bit pixel is one byte at image + y·width + x.
- **8-bit writes:** red at even addresses, green at odd ones. It goes by address (pinned with an image at an odd address), not by x.
- **8-bit reads:** the byte as red, green and blue, with coverage 7 (alpha 0xE0).
- **4-bit reads:** black with coverage 7.

**Not modelled (same family as 3c-1's rejected-pixel writes):** angrylion's hidden-bit bookkeeping for 8-bit writes (a per-halfword history of the last written hidden bits, and delayed writes on left-to-right spans). 8-bit writes leave hidden bits alone, as the existing 8-bit FILL already did. Worth revisiting together with the rejected-pixel writes if a test ROM touches them.

**Test history:**
- `test_rdp_1cycle_not_yet`: the 8-bit image case now also enables Z update (not drawn for the Z).
- `test_rdp_incremental_partial_commands`: used the reset state's 4-bit image as its "not drawn" marker; it now sets Z compare first.
- Both have history comments.

**Tests:**
- `ci8_write`: 1- and 2-cycle, formats 0 and 4, width 7 (lines alternate parity), plus an image at an odd address.
- `ci8_read`: 1-cycle leaves bytes unchanged through a memory pass-through blender; 2-cycle shifts each byte by one pixel, via the wiki's "memory color from the previous pixel" bug.
- `ci4_write`: zeros at the pixel byte addresses.

**Mutation check:**
- 7 mutants. The x-vs-address parity mutant survived until the odd-address image was added; one mutant didn't compile and was rewritten.
- Now all are caught except one equivalent: the 4-bit read, which can't be observed because 4-bit writes are always 0.

**Results:**
- Unit tests: 4,472,493 checks, 0 failures.
- nemu64-test: the same 46 failures.
- Dillon's: 26 of 26.

## RDP step 3e-2: COPY mode (2026-12-03)

**What's in it:** texture rectangles, fill rectangles and triangles in COPY mode. 16-bit textures go to 16-bit images; 4- and 8-bit textures go to 8-bit images; CI textures go through the 16-bit TLUT. A 32-bit image draws nothing and is counted in not_drawn, because the wiki says COPY is "unavailable" there. Not drawn yet: Z (next).

**From the wiki:**
- Rectangles are inclusive on the right and bottom, and their fractional bits are ignored.
- The scissor is inclusive on the right.
- dsdx steps 64 bits of texels.
- FILL_RECTANGLE acts as TEXTURE_RECTANGLE with tile, s, t, dsdx and dtdy all 0.
- 16-bit alpha compare looks only at texel bit 0.
- 4-bit images get zeros.

**From angrylion (NOT FROM THE WIKI):**
- **One step = one 64-bit fetch of texels s..s+3:**
  - TMEM reads are bank-sorted; shift, minus sl/tl, then mask and mirror per texel; no clamping.
  - TLUT: the four texels' palette entries.
  - 4/8-bit textures: the upper word holds texels s..s+3 made into bytes; the lower word holds the 16-bit TMEM words containing texels s+2 and s+3.
- **Writing:** a step's bytes are written from the span's start in the drawing direction (leftwards for right-major), stopping at the span's end.
- **8-bit alpha compare:** the lower word's bytes are compared with blend alpha. With dithering, the threshold is a noise byte rotated right by 2 bits per byte.
- **Tile choice (tclod_copy):** uses the next two steps' coordinates, with no minimum level.
- **Edge walker:** COPY skips the attributes' x-fraction correction.
- **Coordinates:** they go through the same divide and clamp as 1-cycle. 1-cycle fetches use row `t & 0xFF`, but COPY uses `(line * t) & 0x1FF` words, so the two differ for an unmasked t past the texture.

**Uncertainty, worth a hardware test:** in angrylion an 8-bit COPY step writes 8 pixels from only 4 distinct texels. With s even, they come out as s, s+1, s+2, s+3, s+2, s+3, s+2, s+3. The wiki's "64-bits worth of texels" would suggest 8 distinct texels. I followed angrylion. Not a direct contradiction, so it is not in the pending decisions.

**Not modelled:** hidden bits on COPY writes, including angrylion's delayed 8-bit hidden-bit writes (same family as 3e-1). Also not modelled: the wiki's "upper_left.x should be 0 (crash?)" and "lower_right.x a multiple of 4 minus 1 (memory corruption)". Both are TOVERIFY on the wiki; angrylion just clips the last step to the span.

**Test history:**
- `test_rdp_fill_rectangle`: its COPY "not drawn" case now uses a 32-bit image.
- `test_rdp_triangle_not_fill_mode`: COPY now draws there (zeros from an empty TMEM), so it expects not_drawn 0.
- Both have history comments.

**Tests:**
- `copy_16`, `copy_8`, `copy_tlut`, `copy_wrap`, `copy_alpha8` (plain and dithered).
- `copy_direction` and `copy_direction_textured` (the latter added after a dsinc-sign mutant survived).
- `copy_lod_tile`, `copy_fraction`, `copy_ci4_image`.
- `copy_coord_clamp`: cross-checks against 1-cycle point sampling, with and without perspective.

**My test errors:** a wrong palette-load tile; a byte-index mixup; an expectation of clamping in non-perspective mode (angrylion wraps 16 bits); a 1-cycle reference missing bi_lerp_0. None were emulator bugs.

**Mutation check:** 34 mutants. All are caught except one equivalent (`8 >> (size - 1)` vs `16 >> size`). The second round added tests for the 4-bit image and the perspective clamp.

**Results:**
- Unit tests: 4,472,845 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## RDP step 3f: the Z buffer in 1/2-cycle (2026-12-03)

**Sources:** the wiki gives SET_DEPTH_IMAGE, SET_PRIM_DEPTH, the other-modes Z bits and the four Z modes by name. It does not give the compression, the comparison arithmetic or the blender shifts. Those follow angrylion (rdp/zbuffer.c, coverage.c), NOT FROM THE WIKI.

**What was added:**
- **Depth image:** SET_DEPTH_IMAGE stores the address as given. Pixel x is at `(addr & ~1) + 2x`.
- **Depth per pixel:** per-pixel z is the span z stepped by dz/dx, then `(z >> 10) & 0x3FFFFF`.
  - Full coverage: `>> 3`.
  - Partial coverage: corrected to the first covered sample, `((z << 2) + offx*dzdx + offy*dzdy) >> 5`, with offsets from the coverage mask as in angrylion's coverage_init_lut.
  - Then clamped by bits 18:17: 2 gives 0x3FFFF, 3 gives 0.
- **Primitive depth (z_source_sel):** the SET_PRIM_DEPTH z (top 15 bits), with no correction and no slopes. Its dz is the given delta.
- **Storage:** 18-bit z compressed to a 3-bit exponent and 11-bit mantissa in bits 15:2. The 4-bit dz encoding goes in the low 2 bits and RDRAM's two hidden bits.
- **Compare:**
  - precision factor and force_coplanar;
  - dz is the top bit of dzpix|dzmem;
  - farther, nearer, infront, max;
  - opaque, interpenetrating (scales coverage), transparent, decal;
  - Z update stores after the color write.
- **Blender shifts:** blshifta and blshiftb are the dz encodings' difference, clamped 0..4. In 2-cycle mode, the first blender cycle uses the previous pixel's memory dz (past_rawdzmem, 0xF with Z compare off).
- **COPY mode:** ignores Z.

**Emulator bug found by the tests (fixed):** the edge walker's per-line attribute start (`(z & ~0x1FF) + diff - xfrac*dzdxh`, and the do_offset diffs) overflowed signed int with very large slopes. That is undefined behaviour in C, and UBSan caught it. The hardware wraps (two's complement), so the arithmetic is now done unsigned. Values are unchanged wherever it didn't overflow.

**Not modelled (NOT FROM THE WIKI, angrylion):**
- angrylion's FILL mode with Z compare or image read "crashes" before a line is written, and Z update without z_source_sel crashes after the first line. Here FILL ignores Z.
- past_rawdzmem starts at 0 at init.

**Test history:** `1cycle_not_yet`, `2cycle_not_yet` and `tex_rect_modes_not_yet` had Z cases that expected not_drawn. They now go through `zmark_check`, which expects the same pixels as without Z against a far depth buffer, not_drawn 0, and Z written when updating. `incremental_partial_commands` used the Z bit as its "not drawn" marker and now uses COPY to a 32-bit image. Each change has a history comment.

**Tests:**
- `z_prim_store` (including a depth image at an offset address);
- `z_per_pixel` (including slopes past 21 bits);
- `z_compare`: 1,500 random runs against a model, with biases near dz 1 and at the maximum depth, and both coverage modes;
- `z_blend_shifts`;
- `z_copy_ignored`;
- `z_masks`: partly covered pixels of every shape, plus primitive depth;
- `z_at_max`: depth held at 0x3FFFF over a stored maximum.

**My test errors:** the scissor offset wraps at 12 bits (a drawn start one past the unscissored edge counts 4095 steps); my first `z_masks` model forgot it. A depth value meant to be "past the maximum" was in the negative clamp range. Neither was an emulator bug.

**Mutation check:** 48 mutants, then reruns. All caught except four I judge equivalent:
- clamp to 3 instead of 4 for blshifta: a 5-bit input `>> 3` is already ≤ 3 and the `& 0x3C` clears it;
- 5 instead of 4 for blshiftb at enc 0xA with Z off: `>> 4` vs `>> 5` of ≤ 31, then `| 3`;
- negative clamp to 1 instead of 0: exponent-0 compression drops the low 6 bits, and the compare cases need dzenc ≥ 3;
- dropping force_coplanar: dzmem 0xFFFF gives dznew 0x40000, which is past every 18-bit depth anyway.

**Results:**
- Unit tests: 4,475,747 checks, 0 failures (-Werror, ASan+UBSan).
- nemu64: the same 46 failures by name.
- Dillon's: 26 of 26.

## Front end: VI scan-out and SDL3 window (2026-12-03)

**Added:**
- **`src/vi.c`, `vi_scanout`:** builds the VI's picture from its registers and RDRAM.
  - Active area (wiki "Video Interface"): H_END − H_START screen pixels by (V_END − V_START)/2 lines.
  - Pixel choice: the integer part of X_OFFSET + x·X_SCALE and Y_OFFSET + y·Y_SCALE (2.10) picks the framebuffer pixel.
  - TYPE 0/1, or an empty area, gives no picture.
  - 16-bit components become 8 bits with zero low bits (angrylion, NOT FROM THE WIKI).
- **`tools/n64run.c` (`make n64run`, release -O2, no sanitizers, still -Werror):**
  - an SDL3 window (Homebrew SDL3 in /opt/homebrew), the active area stretched to the window;
  - .z64/.v64/.n64 detection;
  - a picture at each V_CURRENT wrap;
  - `--frames N --dump f.bmp --headless` for checking without a window.
- **Tests (`tests/test_vi.c`):** NTSC 320×240 16-bit mapping, 40 random scale/offset/area/depth cases against the wiki's formula, colour expansion, and blank modes.

**Emulator bug found (fixed):**
- **What was wrong:** N64_PCLOCKS_PER_VI_LINE was 1490. A line is H_TOTAL+1 = 3094 VI clocks at 48.681812 MHz (wiki), about 63.56 µs, which is 5958 PClocks at 93.75 MHz. The VI ran 4× too fast against the CPU, so a game got a quarter of its CPU time per frame.
- **Fix:** the line length now comes from H_TOTAL; until a game sets it, the NTSC default 5958 is used.
- **Tests:** `test_vi` checks 5958, and that H_TOTAL 3093 and 2047 give 5958 and 3944.
- **Uncertainty:** the NTSC VI clock is used for PAL/MPAL too. PAL's VI clock is 49.66 MHz, so PAL lines are about 2% long.

**Not modelled yet:**
- VI resampling (AA_MODE other than REPLICATE is sampled as REPLICATE), AA, divot, dedither, gamma;
- the REPLICATE fetch erratum;
- the field bit of V_CURRENT (interlace);
- "no VI interrupt when TYPE is 0" (the interrupt still fires);
- mid-frame register changes.

**Speed (release build, M-series Mac, n64-systemtest):**
- 60 VI fields in 4.4 s, about 13.6 fields/s, roughly 23% of full speed. The timing model is one PClock per instruction.
- `sample` profile: nearly all the time is in the CPU interpreter (vr4300_step/execute, address translation per fetch, the generic bus read).
- Next optimisation candidates: an instruction-fetch fast path (cache the translated page) and direct RDRAM access before the generic bus.

**Results:**
- Unit tests: 4,475,778 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## PIF: joybus, controllers, CIC-6105 (2026-12-03)

**Sources:**
- **Wiki "PIF-NUS":** the frame format, the command byte, error bits, execution on SI DMA reads, and the CIC table (6105 seed 0x91, checksum 0x8618A45BC2D3).
- **Wiki "Joybus Protocol":** commands, lengths, identifier 0x0500 and status, pak CRC8 0x85, and the absent-pak answers.
- **Where the wiki is silent (NOT FROM THE WIKI):**
  - ares: joyParse rules, the button bit layout (the wiki's is an image), the 6105 challenge algorithm, the IPL2 checksum used for CIC detection, and the CIC table;
  - mupen64plus bootrom_hle.c: the boot word at PIF RAM 0x24, and the 8 IPL2 words in IMEM for x105.

**Added (`src/pif.c`):**
- **Parse:** command bit 0x01, after a PIF RAM write by SI DMA or the CPU. Handles 00 skip, FD reset, FE end, FF padding; an incomplete handshake stops the parse.
- **Run:** on every SI DMA read. Error bits are cleared first; 0x80 means no device, 0x40 means timeout; the reply is cut to RX.
- **Controller:** 00/FF answer 05 00 02 (no pak); 01 answers the state; 02 and 03 give the absent-pak answers.
- **Cartridge channel:** no device (EEPROM is not emulated yet).
- **Command 0x02:** runs the 6105 challenge instead of the frame.
- **Command 0x08:** the first one clears the byte (terminate boot).
- **CIC detection:** from cart 0x40..0xFFF at init. The ported checksum gives the table's 6102 value 0xA536C0F1D859 on the nemu64 and Dillon IPL3s, which checks the port.
- **HLE boot:** s6 and PIF RAM 0x24 take the detected seed. For a 6105, IPL2's tail goes in IMEM.

**Front end:**
- Controller 1 from the keyboard: arrows = stick, X/C/Z = A/B/Z, Enter = Start, A/S = L/R, IJKL = C buttons, TFGH = D-pad.
- Or from an SDL gamepad: left stick, south/west = A/B, left trigger = Z, right stick = C buttons.

**Test history:** `test_si` DMA'd 0xBF into the command byte and expected 0xBF back. The PIF now acts on it: 0x01 is cleared, and the first 0x08 clears the byte, so it reads 0. A history comment explains it, and a new check after it shows that a byte without 0x01 is kept as written.

**Tests:**
- `pif_read_buttons`: the libultra 4-port read; ports without a controller get 0x84; the same frame runs again on a second read.
- `pif_info_and_channels`: skip, reset, the cartridge channel without a device.
- `pif_errors`: over-long RX, unknown command, stale error bits, skip flag, a handshake past 64 bytes.
- `pif_pak_and_crc`: CRC8 against libultra's shift-in form, absent-pak read and write.
- `pif_cic6105`: boot registers, PIF 0x24, IMEM, and the challenge gated on 6105.

**Uncertainties:**
- **Unknown command or short reply:** I set 0x40 (the wiki's timeout causes). ares sets 0x80 for unanswered commands.
- **The challenge's output** is checked only for its first nibble, which follows from the algorithm; there is no independent vector. It cannot be tested end to end without a 6105 cartridge, and none is in the project or scratchpad.
- **Boot word at 0x24:** follows mupen's parse. ares's PIF writes an osInfo layout that I did not reconcile.
- **Not emulated:** controller pak, rumble pak, EEPROM (channel 4).

**Results:**
- Unit tests: 4,476,984 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.
- The front end runs windowed and headless.

## Saves: SRAM, FlashRAM, EEPROM (2026-12-04)

**Sources:**
- Wiki "Memory map": domain 2 at 0x08000000.
- Wiki "Flash" (marked WIP on the wiki):
  - the command register at 0x08010000;
  - commands D2/E1/F0/B4/3C/4B/78/A5, with bits 23:10 of the page ignored;
  - erase and program switch the chip to status mode;
  - status bit 3 ERASE_OK, bit 2 PROGRAM_OK; a status read gives "00 <u8>", and a write in status mode clears it;
  - silicon ID 0x11118001 plus manufacturer/device; page load fills unwritten bytes with 0xFF;
  - 128-byte pages, 16 KiB sectors, 128 KiB.
- Wiki "Joybus Protocol": EEPROM 0x00/0x04/0x05, identifiers 0x0080/0x00C0, 8-byte blocks; 4 Kbit blocks 64–255 repeat 0–63; a write answers 0x00 (started).
- Wiki "ROM Header": the homebrew save-type nibble.
- The wiki has no SRAM or EEPROM page (both 404). SRAM is 32 KiB, from the "Flash" page's SRAM boundary note.

**Choices (NOT FROM THE WIKI):**
- **Save type:** commercial headers don't name it, so it comes from a small game-ID table: ZL (OoT) SRAM, ZS (MM) Flash, SM and MK EEPROM 4K. `--save` overrides it.
- **FlashRAM model:** MX29L1101 A (device 0x001D), which the wiki says is byte-indexed, so no word-index halving.
- **Program** replaces the page; real flash can only clear bits, and games erase first.
- **Timing:** erase, program and EEPROM writes complete at once (busy bits are never seen).
- **Erased contents:** SRAM starts as 0, Flash and EEPROM as 0xFF.
- **Mirroring:** SRAM mirrors every 32 KiB across domain 2.

**Not emulated:** 768 Kbit banked SRAM, 1 Mbit SRAM, the 64DD, the controller pak.

**Front end:**
- `rom.sav` (raw bytes) is loaded at start and written when it changes (checked every 60 fields) and at exit.
- `--save TYPE` overrides the type. The CIC and save type are printed at start.

**Tests:**
- `save_sram`: PI DMA both ways and CPU words.
- `save_flash`: ID by DMA, page load/program, status and clear, erase without setup ignored, sector erase bounds, chip erase.
- `save_eeprom`: both sizes, info, write, read, the 4 Kbit block wrap.
- `save_detect`: homebrew nibbles and the ID table.

**My test errors:** a status expectation after a clear, and a fill range that stopped short. Neither was an emulator bug.

**Results:**
- Unit tests: 4,480,186 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## Audio Interface (2026-12-04)

**Source:** wiki "Audio Interface":
- writing AI_LENGTH (bits 17:3) queues a DMA from AI_DRAM_ADDR, double-buffered (FULL means one pending besides the playing one);
- "the AI IRQ is triggered when a DMA transfer starts, not when it ends";
- AI_LENGTH reads the bytes left, and the write-only registers read as AI_LENGTH;
- AI_STATUS: bits 31 and 0 FULL, bit 30 BUSY, bit 25 ENABLED; a write acknowledges the interrupt;
- rate = video clock / (DACRATE + 1);
- 16-bit stereo.

**NOT FROM THE WIKI:**
- A sample is a 32-bit word with left in the upper halfword (ares). The wiki doesn't give the memory order.
- A zero length queues nothing, and a third buffer while FULL is dropped.
- Samples play only while AI_CONTROL's DMA enable is set.
- The NTSC video clock 48.681812 MHz is used for every region (the wiki doesn't give the clocks).

**Not modelled:**
- the 8 KiB delayed-carry bug (on hardware, the next buffer's address gains 0x2000);
- COUNT, WC and BC in AI_STATUS (they read 0);
- BITRATE (stored, unused).

**Wiki inconsistency (not a contradiction with hardware, just the page's example):** DACRATE 1103 "gives 44136 Hz on NTSC", but its own formula gives 48681812/1104 = 44095 Hz. I follow the formula, and the test says so.

**Front end:** samples collect per VI field and go to an SDL3 audio stream at the AI's rate; the format follows rate changes. If more than a second is queued, the stream is cleared. Audio will stutter until emulation reaches full speed.

**Tests:**
- `ai_queue`: rate, interrupt on start, FULL/BUSY/ENABLED, the third buffer dropped, register mirrors, length mask.
- `ai_playback`: the sample count against the rate formula at 40 points, LENGTH counting down, the second buffer's interrupt, no playback while disabled, sample order L/R.

**My test errors:** FULL lasts until the first buffer ends, not until the first sample; and the playback loop was too short to play every sample. Neither was an emulator bug.

**Results:**
- Unit tests: 4,480,620 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## CPU speed, step 1: fast paths, LTO (2026-12-04)

**Benchmark:** `n64run n64-systemtest.z64 --headless --frames 60`, which is about 93M instructions. It went from 4.4 s to 2.3 s, about 1.9× faster: roughly 40M instructions/s, or 26 VI fields/s, about 43% of full speed. This ROM is a test suite, not a game; real game code (libultra, idle loops) will behave differently.

**Changes (results are unchanged by design):**
- **`Vr4300Bus` fast RDRAM:** new optional `fast_ram`/`fast_ram_size`/`fast_ram_writes`. The core reads and writes RDRAM directly, without the bus callback. n64sys clears `fast_ram_writes` while MI repeat mode is armed, so that write still goes through `bus_write`.
- **`fast_kseg`:** with the MMU on, KSU = 00 and KX = 0, KSEG0/KSEG1 addresses translate as va & 0x1FFFFFFF. Fetch and `data_translate` skip segment(), the TLB and the RE xor in that case. The Watch check is kept.
- **Count/Compare** and **`addr_wrap`** (KX = SX = UX = 0 means 32-bit addressing) are inlined, and `REQUIRE_64BIT` skips the mode function in Kernel mode.
- **VI line length** is cached per H_TOTAL value; it was a 64-bit division per instruction.
- **Release build** uses `-O2 -flto`, measured against -O3 and -mcpu=native, which were not faster.

**Bug in my fast path, found by the new differential test (fixed before commit):** `fast_get` read 8 bytes for the unaligned group's 3/5/6/7-byte accesses.

**Test:** `test_cpu_fast_path_same`, 40 seeds. Each runs a random kernel-mode program of loads and stores: every width, LWL/LDL…, KSEG0/KSEG1/odd bases, MI_MODE stores arming repeat mode, Watch, and sign-extension address errors. It runs once with the fast path and once without, and compares GPRs, PC, EPC, Cause, BadVAddr, Status, Count, Random and all of RDRAM. My first version armed repeat mode with the wrong bit (0x80 instead of 0x100); fixed, and the test now checks that repeat mode was armed.

**Test history:** the bus initialisers in `tests/test_branch.c`, `tests/testmem.h`, `tests/test_cop0.c` and `tools/romtest.c` gained the three new fields as NULL/0, so those tests keep using their own bus path.

**Results:**
- Unit tests: 4,480,703 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

**Next candidates:**
- A decoded-instruction cache, to avoid decoding the same instruction again.
- Idle-loop fast-forward. libultra's idle thread spins in a loop until an interrupt; skipping ahead to the next event would leave results unchanged, but it needs an event scheduler.
- Both need a real game workload to judge. None is available here.

## CPU speed, step 2: idle-loop skip (2026-12-04)

**What:** `n64sys_idle_skip`.
- **Pattern:** libultra's idle thread spins in `b .` (0x1000FFFF) or `j .` with a NOP in the delay slot.
- **Bulk passes:** once a real pass has finished (pc back at the branch, the NOP run in its delay slot), further passes change only time, so they are applied together.
- **What advances:** Count (one per pass), Random (one decrement per instruction, cycle-reduced, Wired > 31 included), the VI line clock, the AI clock and the RSP clock (RSP halted).
- **Stops before any event:** Count reaching Compare, the next VI line, the next AI sample.
- **Only when:** Kernel mode with KX = 0, the loop in KSEG0/KSEG1 RDRAM, the RSP halted, no cart write latched, no interrupt pending.
- **Front end:** calls it only after the cheap inline precondition `n64sys_maybe_idle`. systemtest and romtest don't use it.

**Test:** `test_idle_skip_same` runs 6 seeds of 400,000 steps, with both loop forms, a VI interrupt handler that also acks the AI and queues 16-sample buffers, a re-armed Count/Compare, and random Wired. Each seed runs step by step, then with the skip. GPRs, PC/delay state, Count/phase/Compare/Cause/Random/EPC/Status, the VI registers and line clock, MI, AI and RSP clock, sample count and all of RDRAM must match. The test also requires more than 80% of steps skipped and more than 12 interrupts taken.

**Mutation check:**
- Random not advanced, Compare bound off by one, RSP clock: caught.
- AI bound +1 pass: caught after the test was strengthened. At first, AI events were not observable because the AI interrupt was masked and buffers were long.
- Two equivalent survivors: `left/2` for the line bound and `<=` for the AI period. Both put the event exactly on the last skipped step, which the tick applies at the same point stepping would.

**Benchmark:** n64-systemtest never idles, so it shows no gain (0 steps skipped). Timing on this machine is currently noisy (2.4–3.0 s for the same build). The benefit shows only in games; `n64run` reports the number of idle steps skipped at exit.

**Results:**
- Unit tests: 4,480,838 checks, 0 failures.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## First real game: Majora's Mask (user's dump, roms/, git-ignored) (2026-12-04)

- Boots: CIC 6105 and FlashRAM detected; 600 VI fields run without an unimplemented instruction.
- 600 fields (10 s of NTSC time) took 18.0 s: 55% of full speed. The user reports slow play and choppy audio (audio underruns whenever emulation is behind real time).
- Idle skip applies heavily: 769,768,230 steps skipped in 600 fields.
- Profile (sampled, -O2 -g): the RDP dominates, not the CPU. Combiner input selection (cc_rgb 1027 samples, cc_eval 414) was the largest item, then rsp_step 498, draw_primitive 454, tex_sample 348, vr4300_execute+step 632.

## RDP speed, step 1: combiner inputs resolved per primitive

- cc_rgb/cc_alpha were switches run for every channel of every pixel. They are now cc_rgb_ptr/cc_alpha_ptr, which return a pointer to the input. A CcPtrs table is built once per primitive (cc_ptrs), and pixels read through it. This is angrylion's approach. The cases are unchanged; the old functions were removed (history in the comment).
- Mutation spot-check: alpha D "1" → 0 was caught. C = SHADE → ENV survived, because the combiner model test leaves SHADE out. Added test_rdp_1cycle_combiner_shade_inputs: a flat-shaded triangle with A/B/D from PRIM/SHADE/ENV and C from SHADE, SHADE_ALPHA, PRIM or ENV. It catches that mutant.
- MM 600 fields: 18.0 s → 12.1–13.0 s (about 80% of full speed), with the final frame byte-identical (cmp).
- Results: unit tests 4,480,840 checks, 0 failures; nemu64 same 46; Dillon's 26/26.

## Front end audio: pacing and underrun cushion (2026-12-04)

The user reported choppy audio, better after the RDP speedup but still choppy. There were two causes in tools/n64run.c:
- Emulation ran uncapped. In light scenes the queue grew past 1 s and was then cleared, causing a dropout.
- There was no cushion. In heavy scenes (below full speed) the device ran dry for a short gap every field.

Fix:
- The emulator waits while more than 80 ms is queued, so it is paced by the audio device.
- After the device drains, it stays paused until 50 ms is queued again.

This doesn't change emulation: the headless MM 600-field frame is byte-identical, and headless runs never call it. It is not testable here (no audio output in the harness); the user judges it by ear. Below full speed, some gaps remain unavoidable; the real fix is more speed.

## RDP speed, step 2: scanlines on several threads (2026-12-04)

**Measured first.** The MM intro runs at 20–50 VI/s, 19 at worst; my earlier "80%" covered only the first 10 s. The audio rate is right: DACRATE 1520 gives 32,006 Hz, and about 32,100 samples arrive per game second. The audio sounds slow because emulation runs below real time. The profile splits roughly RDP 37%, CPU plus per-step overhead 36%, RSP 19%.

**What changed.** `rdp_set_threads(n, min_pixels)` draws a 1/2-cycle primitive's scanlines on n threads (angrylion-plus's idea). Scanlines are taken in increasing chunks from an atomic counter. Each worker draws from a copy of the state at the primitive's start (Rdp is reordered so the span array comes last and copies skip it; `spans` points at the owner's). Afterwards, the state is taken from the copy that drew the last valid line.

**Exactness argument** (the full text is in rdp.c above par_suitable):
- Lines touch disjoint pixels when all x lie within the image width and Z doesn't overlap the color image.
- The pixel at x = width (under the exclusive right edge) aliases the next line's first pixel. It's allowed only if it is uncovered on every line, checked with compute_cvg itself. On lines other than the last, its memory/Z reads are dead and are skipped, so there's no race.
- Carried state that crosses lines:
  - **Noise generator:** a fixed number of draws per pixel (1-cycle: length+1; 2-cycle: length+2), so each line's start state is computed ahead with an LCG jump (`rand_skip`).
  - **Random alpha-compare threshold:** draws only for pixels that reach it, which depends on the data, so these primitives stay on one thread.
  - **COMBINED in the first combiner cycle:** one thread.
  - **2-cycle first blender cycle reading memory:** one thread (pastblshift matters only with memory alpha).
- Everything else is set before it's read on each line, or stays constant over the primitive.

**Tests:**
- `make test-threads` builds the whole suite with every eligible primitive threaded (4 threads, no size threshold; about 13,000 primitives). `make test-tsan` builds the same under ThreadSanitizer: 0 warnings.
- New `test_rdp_threads_same`: 400 random scenes drawn on 1 and on 4 threads must give identical RAM and hidden bits. Two-thirds use thread-eligible modes; the scenes include noise, random dither, scissor at exactly the width and fractionally past it, narrow images and overlapping Z.
- New `test_rdp_state_after_primitive`, `test_rdp_lines_wider_than_image` and `test_rdp_edge_pixel_memory_carry` cover what the random scenes reach rarely.
- Mutation check: removing or weakening each rule is caught. That covers the combined, noise, rgb-dither, alpha-dither, random-acmp, memory, width, hi > w, edge coverage and Z-overlap rules, plus state copy-back, the seeds, the 2-cycle extra draw, the noise draw count, rand_skip, and last-row reads in both cycle modes. Each one is caught by at least one test (tests were added until this held).
- The random scenes found two pre-existing UB overflows in span setup (shade/texture stepping with extreme slopes). Fixed with wrapping arithmetic.

**Pool.** A worker joins a job (active + 1, seq_cst), then checks the job is still open and is the one it woke for. The caller closes the job after taking its last line and waits only for workers that joined, so late wakers cost nothing. Workers spin with sched_yield for a while, then sleep on a condvar; the caller broadcasts only if some worker sleeps.

**MM, first 1,800 fields:**
- Frame hashes (`n64run --frame-hashes`, 620 distinct pictures) are byte-identical for 1 thread, 4 threads, 8 threads, the default (8, min 1024) and min 0.
- Time: 1 thread about 49–51 s; best 8 threads with min 1024 about 34 s. This machine is loaded (load average about 6: Firefox, an accessibility agent), so single runs vary by up to 30%.
- With threads, about 229,000 small primitives (average about 430 pixels) remain on one thread below the threshold. The CPU plus RSP (about 27 s of the 1-thread run) is now the floor.

**n64run:** `--rdp-threads N` (default: the CPU count, at most 8), `--rdp-min-pixels N` (default 1024), `--frame-hashes`.

**Results:**
- Unit tests: 4,480,848 checks, 0 failures; also in the threaded and TSan builds.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## CPU-side speed, step 1: lazy system clocks, single-step RSP clock, FPU rounding (2026-12-04)

**Measured first** (quiet machine; MM 1,800 fields; release build):
- 644M CPU steps executed (2.18 billion skipped as idle) and 308M RSP steps.
- About 29 ns per CPU step and 25 ns per RSP step on the main thread.
- A standalone microbenchmark (a simple KSEG0 loop through n64sys_step) runs at 14.9 ns/step. Removing the per-step system clock and RSP clocking (incorrect, used only as a bound) gives 11.2 ns, so that overhead is at most 25%. The CPU core itself is the larger part.

**Changes:**
- **Lazy clocks.** n64sys_step counts PClocks (`tick_pending`) and applies them with tick_raw only at the next event (`tick_left`: VI line end, next AI sample, cart latch expiry) or before anything that reads or changes that state (`n64sys_sync`: CPU accesses outside RDRAM, RSP COP0 accesses, the idle skip, n64sys_tick). Writes reschedule. tick_raw(n) equals n × tick_raw(1) when no event falls before the last of them; the idle skip already relies on this. `n64sys_sync()` is public. test_idle_skip_same now calls it before reading vi_line_clock/ai_clock directly (history comment in the test).
- **RSP clocking.** The per-step RSP clock is inlined. rsp_clock < 3 holds before each step, so there is at most one RSP step per CPU step, and the rsp_run loop is gone.
- **FPU.** host_op no longer saves, switches and restores the host rounding mode for round-to-nearest. The host is always in that mode between operations.

**Test.** New `test_lazy_clock_same` uses `n64sys_sync()` after every step as the eager reference. Its program:
- logs VI_CURRENT, AI_LEN and PI_STATUS;
- changes H_TOTAL by up to 1792 just before 150 iterations without register accesses;
- writes the cart (latch) every 4th iteration;
- runs 10-line fields (frequent VI interrupts) and AI interrupts whose handler logs EPC.

RDRAM (both logs) and CPU/VI/MI/AI/latch state must match.

Mutation check (writing the test took several rounds: register reads apply the clocks themselves, so only interrupt timing during register-free stretches exposes a wrong deadline):
- Caught: VI deadline +1, AI deadline +1, cart latch deadline ignored, no reschedule after a write.
- Equivalent, kept as defensive: the sync before register reads (registers change only at events, which sync anyway) and the sync in RSP COP0 accesses (SP/DP registers don't show these clocks).

**Results:**
- MM 1,800 fields: frame hashes identical to before.
- Time: 34.2 s → about 31.2 s, roughly 96% of full speed on average.
- Unit tests: 4,480,956 checks, 0 failures (threaded build too).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

## Speed, step 2: idle skip while the RSP runs; per-second profile of MM (2026-12-04)

**Why.** The user reported large frame-rate drops. A per-second measurement (60 fields per sample) over 3,600 fields showed the cause. The first ~15 game seconds (the opening cutscene, used for all earlier benchmarks) run near full speed. From about game second 16, in heavier scenes, speed fell to 14–35 fps. Profiling that stretch (non-LTO build, main thread):
- RSP about 33%, CPU about 33%, serial RDP about 16%. The RDP workers were mostly idle.
- About 14% was n64sys_sync inside n64sys_idle_skip. That was a regression from step 1: the idle skip synced, and so recomputed every deadline, before discovering it could not skip because the RSP was running. The CPU spends much of these scenes in libultra's idle loop waiting for the RSP.

**Changes:**
- n64sys_sync only reschedules when it applied pending PClocks. Nothing else changes the deadlines without rescheduling itself; writes do.
- n64sys_idle_skip does its cheap checks before syncing.
- New `idle_run_rsp`: with the RSP running (or a cart write latched), idle passes are stepped one instruction at a time as n64sys_step does. The CPU's part is replaced by the known effect of the branch and of its delay-slot NOP. Random, Count/Compare (IP7), the lazy clocks, the RSP clock and step, and SSTEP all advance as in n64sys_step. It stops before any step at which an interrupt would be taken; the caller then steps that one normally, so an interrupt between the branch and its delay slot gets BD/EPC exactly as before. It also stops if the code at the loop changes. It may return an odd count.
- `vr4300_interrupt_pending()` is now public.

**Test.** New `test_idle_skip_rsp_same`, compared against plain stepping over 6 seeds × 400,000 steps:
- The RSP program counts with a vector op; every 64 iterations it DMAs to RDRAM and raises an SP interrupt; every 4,096 it halts. Seed 5 halts by setting SSTEP on itself, while the CPU idles.
- The CPU handler acknowledges VI/AI/SP, restarts the RSP, logs EPC and Cause, and re-arms Compare at +256 so timer interrupts compete with SP ones.
- Requires: more than 70% of steps skipped, more than 200 interrupts, some with BD set, more than 50 timer interrupts, and DMAs seen.

Mutation check:
- Caught: no interrupt check before the delay-slot step; Random not stepped; IP7 not raised; wrong delay-slot flag; no SSTEP halt; deadline +1; sync never rescheduling.
- Getting the IP7 and SSTEP mutants caught took three rounds of test changes (Compare too far, Cause logged after the Compare write cleared IP7, SSTEP only ever set during real steps).
- Survives, defensive: the code-changed check, which only matters if the RSP DMAs over the idle loop.

**Results:**
- MM 3,600 fields: frame hashes identical to the previous build. The first 1,800 still match the original baseline.
- Game seconds 16–60: average 32.3 → 47.0 fps; worst second 11.5 → 31.3 fps. Same loaded machine, back-to-back runs.
- Unit tests: 4,481,130 checks, 0 failures (threaded build too).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

**Still below 60 in heavy scenes.** What remains there is the RSP interpreter (scalar dispatch costs more than the vector math), the CPU core, and serial RDP work.

## RSP vector unit: per-opcode loops, whole-register lane access (2026-12-04)

exec_vu has one loop per multiply opcode instead of selecting VMUL/VMAC inside the loop, a table for the broadcast modifier, and lanes_get/lanes_put (16-byte copy plus byte swap). rsp_step fetches with one 32-bit load. The arithmetic is unchanged.

**Measured: no measurable change.** Single-thread CPU time over 2,400 MM fields was 71.5–74.4 s for both old and new. The compiler was already handling the old form well; scalar dispatch in rsp_step costs more than the vector math. Kept because results are identical (unit tests; nemu64: the same 46 failures, its RSP tests included; MM 3,600 frames identical) and the code is no harder to read.

## Speed, step 3: RSP decoded-instruction cache, block copies, cheaper accumulate (2026-12-04)

**Measured first.** An RSP PC histogram over MM fields 1700–2400 showed no polling loop: about 600k real microcode instructions per field, spread over the code. A replay benchmark runs rsp_step from two RSP snapshots (IMEM, DMEM, registers at fields 1800 and 2100) with a stub bus. It measured 13.3 ns per instruction, dominated by two-level switch dispatch, byte-by-byte vector loads and the broadcast gather.

**Changes (rsp.c):**
- **Decoded-instruction cache.** Each IMEM slot keeps its decoded word and a handler for that exact opcode. The handlers are the existing code with the opcode as a constant (the `*_k` always-inline functions), so each folds to one case. The word is checked against IMEM every step and re-decoded on mismatch, so IMEM writes (DMA, CPU, tests) need no hooks. Added to Rsp (rsp.h): `dec_word`, `dec_fn`.
- **Block copies.** LBV/LSV/LLV/LDV and SBV/SSV/SLV/SDV use a fixed-size copy when neither DMEM nor the register wraps. LQV/SQV do one 16-byte copy when aligned with e = 0. All other cases take the byte loops as before.
- **Broadcast.** Computed per form, with no gather.
- **Accumulate.** `sext48(acc) + p` mod 2^48 is computed as `(acc + p)` mod 2^48.

**Tests.** Unit tests: 4,481,146 checks, 0 failures (threaded build too). New checks in test_rsp_vu_accumulator_wraps: bits 63:48 stay zero (the rsp.h representation), and 0 + (−1·1)<<16 gives 0xFFFFFFFF0000.

Mutation check, all caught:
- never re-decoding;
- the LQV and SQV fast paths ignoring e;
- the LDV fast path ignoring the DMEM wrap (caught by an ASan overflow);
- the SDV fast path ignoring the register wrap;
- the accumulate without its mask (caught only once the new direct check was added);
- both broadcast forms.

**Results:**
- Replay: 13.3 → 9.0 ns per RSP instruction, same checksum.
- MM 3,600 fields: identical frame hashes.
- MM game seconds 16–60: average 49.1 → 53.5 fps; worst second 25.4 → 35.8.
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.

**Next.** The multiply-accumulate handlers compile to scalar code (256 instructions for VMADH, no SIMD), and the VR4300 has the same nested-switch dispatch.

## RSP multiplies: 32-bit clamps, separate passes (2026-12-04)

The clamps read accumulator bits 47:16 as an int32 (`acc_hi32`, equal to sext48(a) >> 16 because the accumulator holds 48 bits) instead of a 64-bit sign extension. MULOP computes products, accumulates and results in separate passes. The compiler still emits scalar code (no NEON), but the replay drops from 9.0 to 8.6 ns per instruction, best of 8 on a noisy machine (same checksum).

**Verification:**
- Unit tests: 4,481,146 checks, 0 failures (threaded build too).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.
- MM: 3,600 frames identical.

**Mutation check:**
- Caught: the wrong shift in acc_hi32; the clamp_low bound.
- Two survivors are equivalent: clamp_mid with `x < -32767` (x = −32768 gives 0x8000 either way) and clamp_unsigned with `x < 1` (x = 0 gives 0 either way).

## VR4300 dispatch: one table of per-opcode handlers (2026-12-04)

vr4300_execute dispatches through one 128-entry table: entries 0–63 by opcode, 64–127 by SPECIAL function. The handlers are the existing code with the opcode as a constant (exec_k, exec_special_k), replacing the nested switches. vr4300_execute remains the only entry point, so all CPU unit tests go through the new dispatch.

**Measured:**
- Simple-loop microbenchmark: 15.5 → 13.4 ns/step, best of 6.
- MM over 3,600 fields with 1 RDP thread: user time 77.6/79.7 s (old) against 77.1/80.1 s (new), so no measurable change in the game. The CPU's in-game time is evidently not dominated by dispatch.

**Verification:**
- Unit tests: 4,481,146 checks, 0 failures (threaded build too).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.
- MM: 3,600 frames identical.

## Idle loop while the RSP runs: windows instead of per-step checks (2026-12-04)

**Why.** A single-thread profile of the heavy MM stretch puts about half of the main thread under idle_run_rsp: the CPU waits in its idle loop while the RSP works. On top of the RSP work itself there were about 1,500 samples of per-step bookkeeping (interrupt check, code check, CPU fields, Random, Count).

**Change.** idle_run_rsp runs windows of steps doing only what n64sys_step does outside the CPU: the lazy-clock count and sync, the RSP clock and step, and SSTEP. Within a window the CPU's interrupt state can change only through an RSP step, a clock event or Count reaching Compare. The window ends after either of the first two (if an interrupt is then pending, or the code at the loop changed) and exactly at the third. The CPU's part of the window (branch/NOP state by parity, Random by `random_advance`, Count and IP7) is applied at its end in closed form. `random_advance` was factored out of the halted-RSP path, which still uses it.

**Test.** Seed 4 of test_idle_skip_rsp_same now masks the timer interrupt (IM7 off), so Count = Compare sets IP7 without an interrupt and the loop continues from mid-pass. Without that, a mutant computing the CPU state from the window length instead of the total step parity survived.

Mutation check, all caught: compare window +1; Count increments swapped by phase; no stop after an RSP step; no stop after a sync; wrong parity; IP7 never raised; Random not advanced.

**Results:**
- Unit tests: 4,481,146 checks, 0 failures (threaded build too).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.
- MM: 3,600 frames identical.
- MM 3,600 fields with 1 RDP thread: user time 76.1/76.0 → 73.6/73.5 s.

## RSP multiply group with NEON; portable fallback tested (2026-12-04)

**Why.** VMADL/VMADM/VMADN/VMADH were about 60% of the RSP replay. Clang fully unrolls the 8-lane loops before its loop vectorizer runs, and SLP vectorization judged them unprofitable, so the code stayed scalar (about 256 instructions per VMADH).

**Change.** `mul_neon` (AArch64 only, unless RSP_NO_SIMD) does the same arithmetic for all 12 multiplies:
- 16×16→32-bit products (`vmull`), widened to 64 bits, scaled (×2, ×65536) and rounded (+0x8000);
- added to the accumulator mod 2^48;
- results from bits 47:16 as int32. The signed clamp is a saturating narrow (`vqmovn`, exactly [−32768, 32767]); the unsigned and low-slice clamps use masks.

The portable MULOP stays for other hosts. The scalar products are now formed in 32 bits (all 16×16 products fit) and widened. New `make test-scalar` runs the unit tests with -DRSP_NO_SIMD.

**New checks** (test_rsp_vu_clamping_wiki): the low slice for VMADL and VMADN, with bits 15:0 nonzero at, inside and beyond both bounds. Without them, dropping the low-side clamp went unseen. Both builds pass.

**Mutation check of the NEON code:**
- Caught: no low-side clamp; no unsigned high clamp; no rounding; no 48-bit mask; signed×unsigned treating unsigned as signed; wrong high half; the U×U product without its >>16; the accumulator not stored.
- One survivor, equivalent: VMUDM's raw mid slice replaced by a clamped one. VMUDM does not accumulate and |S×U| < 2^31, so bits 47:16 always fit in 16 bits.

**Results:**
- Unit tests: 4,481,242 checks, 0 failures (NEON, scalar and threaded builds).
- nemu64: the same 46 failures.
- Dillon's: 26 of 26.
- MM: 3,600 frames identical.
- RSP replay: 8.6 → 5.8 ns per instruction, same checksum.
- MM 3,600 fields with 1 RDP thread: user time 74.1/74.1 → 71.5/71.1 s.

## User decisions (2026-12-04)

The user approved the recommendation on all three pending items, so the code and tests are unchanged:
1. VRCP/VRSQ group reads source lane `e & 7` for every e: hardware (nemu64-test), not the wiki's element rule.
2. A DPC_START write while START_PENDING is ignored: hardware (nemu64-test), not the wiki's "update the pending value".
3. SET_PRIM_COLOR min_level is 5 bits (44:40): angrylion, not the wiki's 8 bits (47:40). No hardware test exists, and it only matters for values of 32 and up.

No decisions are pending now.

## Front end: audio time-stretching during slowdowns (2026-12-04)

**Why.** The user reported that the audio "sounds very off" when the frame rate dips. In n64run an underrun paused the device until 50 ms had queued again. At 70–90% speed that becomes a cycle of about 50 ms of sound then a gap, several times a second.

**Change.**
- New `src/stretch.c` (plain C, no SDL; not part of the emulated system): SOLA time-stretching as in SoundTouch's TDStretch. It uses 40 ms sequences, 8 ms linear cross-fades, and a 15 ms seek window chosen by normalized cross-correlation of L+R. At tempo 1 it is exact pass-through, after any frames still held.
- `audio_ctl_tempo` is the policy. It smooths the emulation speed (samples made per real second / rate) and starts stretching below 0.97 speed or below 20 ms queued. It stops at 0.995 speed with 40 ms queued. Tempo is the smoothed speed, lowered up to 10% more while the queue is under 40 ms, in [0.5, 0.995].
- n64run puts every field's samples through it. The pause-and-cushion path remains as a last resort.

Emulation is unaffected (the MM frame hashes are unchanged). What the user hears during a dip: slower tempo at the same pitch instead of stop-start.

**Tests** (new suite, "Front end: audio time-stretching"):
- tempo 1 output is byte-exact;
- at tempos 0.9, 0.75 and 0.5, on a 440/660 Hz sine: input consumed is tempo × output to within a frame, the zero-crossing rate is within 1% (at 0.75: 880.0/1319.7 crossings/s), RMS is within 5%, and no frame-to-frame step exceeds 1.2× the sine's own maximum;
- a 200→2000 Hz sweep at tempo 0.6 has no step over 1.3× the sweep's own maximum (3096 against 3142);
- returning to pass-through loses nothing held, and then outputs the input unchanged;
- out_cap and the tempo floor are respected;
- a simulated device with a 3 s dip to 0.7 speed: the queue never runs dry (it stays at 33.8 ms or more), and the tempo returns to exactly 1 after the dip.

Mutation check, all caught:
- missing cross-fade (only the sweep test sees it);
- no offset search;
- tempo ignored in the advance;
- fractional advance dropped (needed the exact consumed/output check);
- held frames lost on returning to pass-through (needed an exact count);
- tempo floor;
- policy: never stretching (today's behaviour: the queue runs dry), never leaving stretching, no refill boost, floor 0.8.

**Not verifiable here:** how it sounds. Opening a window and audio device on the user's machine from a session was avoided. The behaviour is checked numerically only.

## Fix: Majora's Mask never saved (FlashRAM page buffer) (2026-12-04)

- **Symptom (user):** a newly created file was gone after a restart.
- **Cause:** a log of the game's FlashRAM commands showed libultra writing each page as B4, a 128-byte DMA, B4 again, then A5. Our B4 refilled the page buffer with 0xFF, so every page was programmed blank. The game kept its file in RAM for that session only, and `rom.z64.sav` was never written because it never differed from an erased chip.
- **Fix:** B4 now only selects page-load mode. The buffer starts as all 1s and goes back to all 1s after each program, as the wiki's "Flash" page says (its content "is persisted until either a Page is programmed, or chip power off"). The existing `test_save_flash` still passes.
- **New test:** `test_save_flash_page_buffer_persists` covers the B4/DMA/B4/A5 sequence, the reset after a program, and the buffer surviving status and read modes. It fails under the old behaviour.
- **Checked with the new n64run options** `--press`, `--dump-every` and `--save-file`:
  - Title, then name entry, then a file created. The save holds 81,744 non-0xFF bytes.
  - After a restart the file loads, "Open this file?" appears, and the intro text leads into the forest.
  - The 3600-field hashes are unchanged, and `make test` reports 4,481,428 checks with 0 failures.
- **Unresolved:** the user saw a black screen with a short red line at the top left. The intro is about 40 s of mostly black screens with text, which may be what they saw. No red pixels were found in the top-left of any scripted screenshot.

## Speed: the RDP on a thread of its own (2026-12-04)

- **User report:** file select and cutscenes ran at about 30 fps, the audio was choppy during slow moments, and gameplay was "playable but not smooth".
- **Measured** (uncapped, quiet machine): file select ran at 35–49 VI/s.
  - The main thread spent about half its time drawing (RDP), while the 7 scanline workers were mostly idle.
  - The workers waited with `sched_yield`, thousands of system calls per primitive: 115–170 s of system time per 3600-field run.
- **Spin waits** (all four loops) now use the CPU's spin hint (`yield`/`pause`) and then sleep on a condvar. System time per run went from 115–170 s to about 2–3 s.
- **`rdp_set_async`** (on by default in n64run, `--rdp-async 0` turns it off): RDP commands execute on their own thread.
  - The emulation thread still fetches commands, handles the DPC registers, and raises SYNC_FULL's interrupt and flags at fetch, which is what the untimed RDP did before.
  - Each queued command marks the 256-byte RDRAM pages it may read or write with its sequence number. `page_bound` gives a conservative bound for each command: color rows (and Z rows when Z compare/update is on in 1/2-cycle) inside the scissor and the primitive's y range, plus 1024 pixels of slack; for loads, the exact row/step walk of `load_pipeline`, read-only.
  - Every other RDRAM access waits until the commands that may touch those bytes have executed. That covers the CPU fast path (a guard in `Vr4300Bus`), bus reads/writes, DMA (`rdram_get`/`rdram_set`), MI repeat writes, idle-skip code reads, the RDP's own command fetch from RDRAM, and VI scan-out (`vi_read_range`, `n64sys_scanout`).
  - The RDP's interface fields moved below `span`, so the scanline worker copies never touch them.
- **Pages are 256 bytes, not 4 KiB.** Majora's Mask clears a Z buffer at 0x500, right above the exception vectors, so with 4 KiB pages every interrupt waited for the clear.
- **Exactness checks:**
  - `make test-bounds` and `n64run --rdp-check-bounds` check every RDP RDRAM access against its command's bound. The whole suite gives 0 misses; its 14 "state set without commands" are tests that poke RDP state directly. Majora's Mask over 6000 fields (title, file select, narration, forest) gives 0 misses and 0 state mismatches.
  - New test `test_rdp_async_same`: the same command lists and CPU/bus/DMA accesses, synchronous and asynchronous, give the same RDRAM and the same reads. It covers RAW, WAW and WAR, by bus, by CPU instructions on the fast path and by PI DMA. `rdp_async_hold` keeps queued commands from running until something waits, so a missing guard fails deterministically. Mutants with no n64sys guard, no CPU guard, no load bound or no color bound all fail it.
  - TSan is clean, and test/test-threads/test-scalar/test-bounds pass at 4,481,547 checks with 0 failures.
  - The systemtest failure list is unchanged (46, all cache emulation), and romtest passes 26/26.
  - MM frame hashes are identical to the baseline over 1800 and 3600 fields. The 6000-field scripted run (file created, opened, forest) gives identical hashes and save bytes with async on, async off, and the build from before this change.
- **Fixed during the work:** a lost wakeup between the queue and its sleeping flags (deadlock); the head/done stores and the flag loads are now seq_cst.
- **Speed:** a 3600-field MM run takes 41–43 s with async against 54–55 s without.
  - Uncapped per-second: file select 69–73 VI/s (was 35–49), with one second at 52 during the transition into name entry; narration about 100; forest 65–88 (was 55–61).
- **Not done yet:** the audio stretching itself is unchanged. With speed above 60, it should rarely kick in now.

## n64run home menu and controls overlay (front end only)

- **Home menu:** `./build/n64run` with no ROM opens a home screen listing the games in `roms/` (`--rom-dir DIR` for another folder). The layout follows the general console-home pattern: a row of large tiles, round buttons under it (Controls, ROM folder, Refresh, Quit), a clock, and a hint bar. All original drawing, with no third-party art or logos.
  - Tiles show the header title (0x20, 20 bytes; the file name when it isn't ASCII), the region from 0x3E, and a SAVE badge when `rom.sav` exists.
  - After a game has been played, its tile shows the last picture (`rom.z64.png`). Recently played games come first.
  - Controls: arrows/WASD, a gamepad, or the mouse. Esc in a game started from the menu writes the save and returns home.
- **Controls overlay:** F1, in a game or in the menu. The game waits and the audio pauses. Every N64 input has two key slots.
  - Enter rebinds a slot. A key already in use swaps with it, so no key ever drives two inputs.
  - Backspace clears a slot and F5 restores the defaults. Changes are saved to `n64run-keys.cfg` (`--keys PATH`). Esc and F1 are reserved.
  - Gamepad buttons are still fixed.
- **Code:** SDL-free logic is in `tools/frontend.c`, tested by `tests/test_frontend.c` (6 tests: defaults, swap, save/load and bad lines, all 3 header byte orders, scan and sort, navigation). The SDL drawing is in `tools/ui.c`, using SDL's built-in 8x8 font, so no font files are needed.
  - `n64run.c`'s per-game code moved into `run_game()` and the audio state is reset for each game.
  - The picture is now letterboxed at 4:3 instead of stretched to the window. In the default 640x480 window it looks the same.
- **Checks:**
  - `make test`: 4481669 checks, 0 failures.
  - The 6000-field scripted MM run gives the same 6000 frame hashes and the same save bytes as the build at 18e1e32.
  - Menu screens were rendered offscreen with a software renderer and inspected.
  - Not checked: real keyboard and mouse input in a window. That needs a person.
