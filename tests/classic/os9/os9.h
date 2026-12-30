/* For small Mac OS 9 applications made with Mac OS X's gcc and mkos9.py. One source file, everything static. IMPORTS
   lists what is needed from Mac OS 9's libraries, F(n) is the address of the n-th function: a few instructions that
   load its TOC and jump. */
struct os9import {
    unsigned long code[9];
    void *tv;
};

#define X(lib, name) \
    {{0x7c0802a6, 0x429f0005, 0x7d8802a6, 0x7c0803a6, 0x818c001c, 0x800c0000, 0x804c0004, 0x7c0903a6, 0x4e800420}, 0},
#define IMPORTS(...) static volatile struct os9import os9imports[] = {__VA_ARGS__};
#define F(n) ((void *)&os9imports[n])
