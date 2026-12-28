#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ffi_abi_tour.h"

_Static_assert(sizeof(lore_str) == 16, "lore_str layout");
_Static_assert(sizeof(lore_slice) == 16, "lore_slice layout");
_Static_assert(sizeof(Packet) == 56, "Packet layout");
_Static_assert(offsetof(Packet, id) == 0, "Packet.id");
_Static_assert(offsetof(Packet, out) == 8, "Packet.out");
_Static_assert(offsetof(Packet, data) == 16, "Packet.data");
_Static_assert(offsetof(Packet, label) == 32, "Packet.label");
_Static_assert(offsetof(Packet, cb) == 48, "Packet.cb");

int32_t c_sum_ptr(const int32_t *p, int32_t n) {
    int32_t total = 0;
    int32_t i;
    for (i = 0; i < n; i++) {
        total += p[i];
    }
    return total;
}

void c_fill_ptr(int32_t *p, int32_t n, int32_t start) {
    int32_t i;
    for (i = 0; i < n; i++) {
        p[i] = start + i;
    }
}

int32_t c_sum_slice(lore_slice s) {
    const int32_t *p = (const int32_t *)s.ptr;
    int32_t total = 0;
    uint64_t i;
    for (i = 0; i < s.len; i++) {
        total += p[i];
    }
    return total;
}

void c_scale_slice(lore_slice s, int32_t k) {
    int32_t *p = (int32_t *)s.ptr;
    uint64_t i;
    for (i = 0; i < s.len; i++) {
        p[i] *= k;
    }
}

int32_t c_ref_add(const int32_t *x, int32_t y) {
    return *x + y;
}

int32_t *c_alloc_pair(int32_t a, int32_t b) {
    int32_t *p = (int32_t *)lore_alloc(2u * sizeof(int32_t));
    if (p == NULL) {
        return NULL;
    }
    p[0] = a;
    p[1] = b;
    return p;
}

void c_free_pair(int32_t *p) {
    lore_free(p);
}

int32_t c_str_len_c(lore_str s) {
    char *c = lore_str_to_cstr(s);
    size_t n;
    if (c == NULL) {
        return -1;
    }
    n = strlen(c);
    lore_free(c);
    return (int32_t)n;
}

lore_str c_static_str(void) {
    return lore_str_from_cstr("c-str");
}

static int32_t c_double_cb(int32_t x) {
    return x * 2;
}

int32_t c_probe_packet(void) {
    int32_t out = 7;
    int32_t arr[2] = {3, 4};
    Packet q;
    q.id = 5;
    q.out = &out;
    q.data = lore_slice_from_parts(arr, 2);
    q.label = lore_str_from_cstr("packet");
    q.cb = c_double_cb;
    return lore_packet(q);
}

int32_t c_take_packet(Packet p) {
    int32_t cbv = p.cb != NULL ? p.cb(p.id) : 0;
    return p.id + cbv + (int32_t)p.label.len +
           (int32_t)p.data.len + *p.out;
}

int32_t c_call_exports(void) {
    int32_t x = 5;
    int32_t arr[3] = {2, 3, 4};
    int32_t total = 0;
    lore_slice s = lore_slice_from_parts(arr, 3);
    lore_str picked = lore_str_from_cstr("c-pick");
    total += lore_sum(s);
    lore_scale(s, 2);
    total += lore_sum(s);
    total += lore_add_ref(&x, 4);
    total += lore_str_len(picked);
    total += lore_str_len(lore_str_pick(lore_str_from_cstr("ignored"), 0));
    total += lore_bump(&x, 3);
    return total;
}
