/**
 * @file  test_main.c
 * @brief Runs every module's tests, then prints one line with the number
 * passed and failed. Exits nonzero if any check failed.
 */
#include <stdio.h>

#include "check.h"

int checks_total;
int checks_failed;

int main(void) {
    run_sensor_tests();
    run_fsm_tests();
    run_aux_tests();
    run_store_tests();
    run_report_tests();
    run_replay_tests();

    printf("\n%d passed, %d failed\n",
        checks_total - checks_failed,
        checks_failed
    );

    return checks_failed != 0;
}
