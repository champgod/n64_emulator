/* Minimal test harness. */
#ifndef TEST_H
#define TEST_H

#include <inttypes.h>
#include <stdio.h>
#include <stdint.h>

#include "../src/vr4300.h"

extern int g_checks, g_failures, g_suite_failures;

#define CHECK_EQ(actual, expected)                                                  \
    do {                                                                            \
        uint64_t a_ = (uint64_t)(actual), e_ = (uint64_t)(expected);                \
        g_checks++;                                                                 \
        if (a_ != e_) {                                                             \
            g_failures++;                                                           \
            g_suite_failures++;                                                     \
            printf("    FAIL %s:%d: %s == 0x%016" PRIx64 ", expected 0x%016" PRIx64 \
                   " (%s)\n",                                                       \
                   __FILE__, __LINE__, #actual, a_, e_, #expected);                \
        }                                                                           \
    } while (0)

#define RUN(fn)                                                                    \
    do {                                                                           \
        int before_ = g_checks;                                                    \
        g_suite_failures = 0;                                                      \
        fn();                                                                      \
        printf("  %-4s %-34s (%d checks)\n", g_suite_failures ? "FAIL" : "ok", #fn, \
               g_checks - before_);                                                \
    } while (0)

/* Instruction encoders. */
static inline uint32_t enc_r(unsigned funct, unsigned rs, unsigned rt, unsigned rd,
                             unsigned sa) {
    return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct;
}
static inline uint32_t enc_i(unsigned op, unsigned rs, unsigned rt, uint16_t imm) {
    return (op << 26) | (rs << 21) | (rt << 16) | imm;
}

/* Status register values for the mode tests (p.169). */
#define ST_KERNEL     0u
#define ST_SUPERVISOR (1u << VR4300_STATUS_KSU_SHIFT)
#define ST_USER       (2u << VR4300_STATUS_KSU_SHIFT)

void run_alu_tests(void);
void run_branch_tests(void);
void run_ldst_tests(void);
void run_system_tests(void);
void run_cop0_tests(void);
void run_fpu_tests(void);
void run_n64sys_tests(void);
void run_rsp_tests(void);
void run_rdp_tests(void);
void run_vi_tests(void);
void run_stretch_tests(void);
void run_frontend_tests(void);

#endif
