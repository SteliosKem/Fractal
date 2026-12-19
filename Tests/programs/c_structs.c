// C side of the c_structs test: functions taking and returning structs by
// value, covering each case of the System V / Win64 rules.
#include <stdint.h>

typedef struct { int32_t a; } S4;                 // one 4-byte piece
typedef struct { int32_t a, b; } S8;              // one register
typedef struct { int32_t a, b, c; } S12;          // two pieces: 8 + 4
typedef struct { int64_t a, b; } S16;             // two registers / rax:rdx
typedef struct { int64_t a, b, c; } S24;          // memory (System V)
typedef struct { int64_t v; int32_t *p; } SP;     // a pointer field

S4  c_s4(S4 s, int32_t k)   { s.a = s.a * k; return s; }
S8  c_s8(S8 s)              { S8 r = { s.b, s.a }; return r; }
S12 c_s12(S12 s, int64_t k) { S12 r = { s.a + (int32_t)k, s.b + (int32_t)k, s.c + (int32_t)k }; return r; }
S16 c_s16(S16 s)            { S16 r = { s.b * 2, s.a * 3 }; return r; }
S24 c_s24(S24 s, int64_t k) { S24 r = { s.a * k, s.b * k, s.c * k }; return r; }

// Registers run out: five integers fill rdi..r8, so `s` (two pieces) goes
// on the stack on System V and `last` takes r9.
int64_t c_crowded(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, S16 s, int64_t last) {
    return a + b + c + d + e + s.a * 100 + s.b * 1000 + last * 10000;
}

int64_t c_sp(SP s) { return s.v + *s.p; }
