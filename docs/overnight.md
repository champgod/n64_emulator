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
