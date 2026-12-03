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
1. Divide by zero: manual says result undefined, no exception. Chosen values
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
