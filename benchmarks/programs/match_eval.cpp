#include <cstdint>
#include <cstdio>

enum class OpKind { Lit, Add, Mul };

struct Op {
    OpKind kind;
    int64_t value;
};

static int64_t apply(Op op, int64_t acc) {
    switch (op.kind) {
        case OpKind::Lit:
            return op.value;
        case OpKind::Add:
            return acc + 3;
        case OpKind::Mul:
            return acc * 2;
    }
    return acc;
}

int main() {
    int64_t acc = 0;
    int64_t i = 0;
    while (i < 500000) {
        acc = apply(Op{OpKind::Lit, i}, acc);
        acc = apply(Op{OpKind::Add, 0}, acc);
        acc = apply(Op{OpKind::Mul, 0}, acc);
        i += 1;
    }
    std::printf("%lld\n", (long long)acc);
    return 0;
}
