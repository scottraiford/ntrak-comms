#pragma once
// The whole test framework.
#include <stdio.h>
#include <stdlib.h>
static int checks_ = 0;
#define CHECK(cond) do { checks_++; if (!(cond)) { \
    fprintf(stderr, "\nFAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)
#define DONE() do { printf("ok (%d checks)\n", checks_); return 0; } while (0)
