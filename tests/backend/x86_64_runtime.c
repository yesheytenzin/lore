/*
 * x86_64_runtime.c — C consumer linked against the object emitted by
 * tests/backend/x86_64_harness.c (and against the GAS-assembled copy of
 * its textual assembly).  Exercises the emitted functions through the
 * System V x86-64 ABI and checks globals, .rodata/.data/.bss, and
 * relocations resolved by the system linker.
 */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int64_t addmul(int64_t a, int64_t b);
extern int64_t helper(int64_t x);
extern int64_t call_chain(int64_t a);
extern int64_t extern_call(int64_t a);
extern int64_t fact(int64_t n);
extern int64_t sum_to(int64_t n);
extern int64_t eq(int64_t a, int64_t b);
extern long raw_getpid(void);
extern int64_t global_read(void);
extern const char *get_greeting(void);
extern int64_t bump_counter(void);
extern int64_t data_value;
extern const char *greeting_ptr;
extern int64_t counter;

extern double dadd(double a, double b);
extern double dsub(double a, double b);
extern double dmul(double a, double b);
extern double ddiv(double a, double b);
extern double i2d(int64_t x);
extern int64_t d2i(double x);
extern int64_t dgt(double a, double b);

extern int64_t bitmix(int64_t a, int64_t b);
extern int64_t shl_cl(int64_t a, int64_t n);
extern int64_t mem_shift(int64_t *p, int64_t n);
extern int64_t sum_index(int64_t *p, int64_t idx);
extern int64_t sum3(int64_t *p);
extern void store_imm(int64_t *p);
extern int64_t mem_add(int64_t *p, int64_t v);
extern int64_t div10(int64_t x);
extern int64_t div_mem(int64_t x);

/* Called from the generated object via R_X86_64_PLT32. */
int64_t extern_double(int64_t x);

int64_t extern_double(int64_t x)
{
    return x * 3 + 2;
}

static int failures = 0;

static void check_i64(const char *what, int64_t got, int64_t want)
{
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %" PRId64 " want %" PRId64 "\n",
                what, got, want);
        failures++;
    }
}

static void check_double(const char *what, double got, double want)
{
    double diff = got - want;
    if (diff < 0) {
        diff = -diff;
    }
    if (!(diff < 1e-9)) {
        fprintf(stderr, "FAIL %s: got %.17g want %.17g\n", what, got, want);
        failures++;
    }
}

int main(void)
{
    static const int64_t pairs[][2] = {
        { 0, 0 }, { 1, 2 }, { -3, 5 }, { 7, -11 }, { 100, -200 }
    };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        int64_t a = pairs[i][0];
        int64_t b = pairs[i][1];
        int64_t want = ((a + 3) * b) - (a ^ b);
        check_i64("addmul", addmul(a, b), want);
    }
    check_i64("helper", helper(-7), -14);
    check_i64("call_chain", call_chain(5), 11);
    check_i64("extern_call", extern_call(4), 15);

    check_i64("fact0", fact(0), 1);
    check_i64("fact1", fact(1), 1);
    check_i64("fact5", fact(5), 120);
    check_i64("fact10", fact(10), 3628800);
    check_i64("fact20", fact(20), INT64_C(2432902008176640000));
    check_i64("sum_neg", sum_to(-3), 0);
    check_i64("sum_zero", sum_to(0), 0);
    check_i64("sum1", sum_to(1), 1);
    check_i64("sum100", sum_to(100), 5050);
    check_i64("eq_yes", eq(5, 5), 1);
    check_i64("eq_no", eq(5, 6), 0);
    check_i64("eq_neg", eq(-3, -3), 1);
    if (raw_getpid() <= 0) {
        fprintf(stderr, "FAIL raw_getpid: %ld\n", raw_getpid());
        failures++;
    }

    check_i64("data_value init", data_value, INT64_C(123456789));
    check_i64("global_read", global_read(), INT64_C(123456789));
    data_value = 42;
    check_i64("global_read2", global_read(), 42);

    if (greeting_ptr == NULL ||
        strcmp(greeting_ptr, "hello from x86-64 backend\n") != 0) {
        fprintf(stderr, "FAIL greeting_ptr\n");
        failures++;
    }
    if (get_greeting() != greeting_ptr) {
        fprintf(stderr, "FAIL get_greeting\n");
        failures++;
    }
    check_i64("counter init", counter, 0);
    check_i64("bump1", bump_counter(), 1);
    counter = 5;
    check_i64("bump2", bump_counter(), 6);
    check_i64("counter final", counter, 6);

    check_double("dadd", dadd(1.5, 2.25), 3.75);
    check_double("dsub", dsub(10.0, 3.5), 6.5);
    check_double("dmul", dmul(3.0, 4.5), 13.5);
    check_double("ddiv", ddiv(9.0, 2.0), 4.5);
    check_double("i2d", i2d(INT64_C(-1234567890123)),
                 -1234567890123.0);
    check_i64("d2i_neg", d2i(-42.9), -42);
    check_i64("d2i_pos", d2i(42.9), 42);
    check_i64("dgt_true", dgt(2.0, 1.0), 1);
    check_i64("dgt_false", dgt(1.0, 2.0), 0);
    check_i64("dgt_eq", dgt(1.0, 1.0), 0);

    static const int64_t bitpairs[][2] = {
        { 1, 2 }, { -5, 7 }, { 123456, -654321 }
    };
    for (size_t i = 0; i < sizeof bitpairs / sizeof bitpairs[0]; i++) {
        int64_t a = bitpairs[i][0];
        int64_t b = bitpairs[i][1];
        uint64_t ua = (uint64_t)a;
        uint64_t ub = (uint64_t)b;
        uint64_t expect = ((ua << 3) ^ (ub >> 2)) + (~ua) +
                          (uint64_t)(-(int64_t)ub);
        check_i64("bitmix", bitmix(a, b), (int64_t)expect);
    }
    check_i64("shl_cl", shl_cl(3, 4), 48);
    check_i64("shl_cl0", shl_cl(0x1234, 0), 0x1234);

    int64_t shifted = 1024;
    check_i64("mem_shift", mem_shift(&shifted, 3), 128);
    check_i64("mem_shift mem", shifted, 128);

    int64_t arr[6] = { 10, 20, 30, 40, 50, 60 };
    check_i64("sum_index", sum_index(arr, 4), 50);
    int64_t three[3] = { 100, 20, 3 };
    check_i64("sum3", sum3(three), 123);

    int64_t stored = 0;
    store_imm(&stored);
    check_i64("store_imm", stored, INT64_C(0x11223344));

    int64_t acc = 10;
    check_i64("mem_add", mem_add(&acc, 7), 17);
    check_i64("mem_add mem", acc, 17);

    check_i64("div10_pos", div10(123), 12);
    check_i64("div10_neg", div10(-123), -12);
    check_i64("div10_zero", div10(0), 0);
    check_i64("div_mem_pos", div_mem(100), 14);
    check_i64("div_mem_neg", div_mem(-100), -14);

    if (failures != 0) {
        fprintf(stderr, "%d runtime checks failed\n", failures);
        return 1;
    }
    printf("RUNTIME OK\n");
    return 0;
}
