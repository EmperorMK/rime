#include <stdint.h>
#include <stdio.h>

typedef enum { OP_LIT, OP_ADD, OP_MUL } OpKind;

typedef struct {
    OpKind kind;
    int64_t value;
} Op;

static int64_t apply(Op op, int64_t acc) {
    switch (op.kind) {
        case OP_LIT:
            return op.value;
        case OP_ADD:
            return acc + 3;
        case OP_MUL:
            return acc * 2;
    }
    return acc;
}

int main(void) {
    int64_t acc = 0;
    int64_t i = 0;
    while (i < 500000) {
        Op lit = {OP_LIT, i};
        Op add = {OP_ADD, 0};
        Op mul = {OP_MUL, 0};
        acc = apply(lit, acc);
        acc = apply(add, acc);
        acc = apply(mul, acc);
        i += 1;
    }
    printf("%lld\n", (long long)acc);
    return 0;
}
