/*
 * Dospeka - play your PC's sound on any device with a browser
 * Copyright (C) 2026 Dogukan Sahil and Dospeka contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Runs every test. Exit code 0 when all checks pass.
 */
#include "check.h"

int ds_checks, ds_failures;

int main(void)
{
    test_core();
    test_qr();
    test_engine();
    if (ds_failures) {
        fprintf(stderr, "%d of %d checks failed\n", ds_failures, ds_checks);
        return 1;
    }
    printf("All %d checks passed.\n", ds_checks);
    return 0;
}
