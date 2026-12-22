#include <stdint.h>
#include <stdio.h>

static int64_t steps(int64_t n) {
    int64_t x = n;
    int64_t s = 0;
    while (x != 1) {
        if (x % 2 == 0) x = x / 2;
        else x = 3 * x + 1;
        s += 1;
    }
    return s;
}

int main(void) {
    int64_t best = 0;
    int64_t best_n = 0;
    int64_t i = 1;
    while (i < 1000000) {
        int64_t s = steps(i);
        if (s > best) {
            best = s;
            best_n = i;
        }
        i += 1;
    }
    printf("%lld\n%lld\n", (long long)best_n, (long long)best);
    return 0;
}
