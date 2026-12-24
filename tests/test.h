#pragma once
#include <stdio.h>

extern int checks, failures;
extern const char* test_name;

#define CHECK(condition)                                                         \
    do {                                                                         \
        checks++;                                                                \
        if(!(condition)) {                                                       \
            failures++;                                                          \
            printf("FAILED %s, line %d: %s\n", test_name, __LINE__, #condition); \
        }                                                                        \
    } while(0)
