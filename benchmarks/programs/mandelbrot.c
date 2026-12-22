#include <stdint.h>
#include <stdio.h>

int main(void) {
    int64_t count = 0;
    int64_t y = -256;
    while (y < 256) {
        int64_t x = -256;
        while (x < 256) {
            double cr = (double)x / 128.0;
            double ci = (double)y / 128.0;
            double zr = 0.0;
            double zi = 0.0;
            int64_t iter = 0;
            while (iter < 100) {
                double zr2 = zr * zr;
                double zi2 = zi * zi;
                if (zr2 + zi2 > 4.0) break;
                zi = 2.0 * zr * zi + ci;
                zr = zr2 - zi2 + cr;
                iter += 1;
            }
            if (iter == 100) count += 1;
            x += 1;
        }
        y += 1;
    }
    printf("%lld\n", (long long)count);
    return 0;
}
