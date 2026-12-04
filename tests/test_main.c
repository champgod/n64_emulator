#include "../src/rdp.h"
#include "test.h"

int g_checks, g_failures, g_suite_failures;

int main(void) {
#ifdef RDP_TEST_THREADS
    /* every suitable RDP primitive drawn on RDP_TEST_THREADS threads,
       whatever its size: the RDP tests must give the same results */
    rdp_set_threads(RDP_TEST_THREADS, 0);
    printf("RDP scanlines on %d threads\n", RDP_TEST_THREADS);
#endif
    printf("Group 1: computational instructions\n");
    run_alu_tests();
    printf("Group 2: jumps and branches\n");
    run_branch_tests();
    printf("Group 3: loads and stores\n");
    run_ldst_tests();
    printf("Group 3: system instructions and exceptions\n");
    run_system_tests();
    printf("COP0: TLB, translation, exceptions, interrupts, timer, reset\n");
    run_cop0_tests();
    printf("COP1: floating point\n");
    run_fpu_tests();
    printf("System layer: memory map, MI, SP/PI/SI DMA, VI, ISViewer, HLE boot\n");
    run_n64sys_tests();
    printf("RSP: scalar unit\n");
    run_rsp_tests();
    printf("RDP: interface and fill mode\n");
    run_rdp_tests();
    printf("VI: scan-out\n");
    run_vi_tests();
    printf("Front end: audio time-stretching\n");
    run_stretch_tests();
    /* Later groups append their suites here so every run re-tests earlier groups. */

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    #ifdef RDP_TEST_THREADS
    printf("RDP primitives drawn on several threads: %llu\n", (unsigned long long)rdp_parallel_primitives());
#endif
    return g_failures ? 1 : 0;
}
