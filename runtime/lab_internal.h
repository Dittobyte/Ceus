// Between runtime/lab.c and runtime/lab_freeze.c
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct Cpu Cpu;
void lab_serve(Cpu *c);                              // keeps guest memory and runs commands for ever
void lab_pages_clear(void);                          // the guest window was taken down
void lab_pages_from_file(uint64_t addr, uint64_t size);  // mapped from the file, write protected
const char *lab_frozen_open(const char *path);       // NULL, or why not
void lab_frozen_start(void);                         // main.c, in place of the main thread's start
void lab_freeze_register(void);
void lab_full_option(void);                          // --lab: the hooks, before anything starts
void lab_full_boot(void);                            // its tick hook and commands
void lab_full_info(char *out, size_t cap);           // more fields for lab.info
uint64_t lab_ready_ns(void);                         // when the first tick could run
