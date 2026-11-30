// C math functions that avcc compiles as anvil operations, against libm
#include <math.h>
#include <stdio.h>
#include <errno.h>
int main(void) {
    double v[] = {0.5, -0.5, 2.5, -2.5, 1e300, -0.0, 3.7, -3.7, 16, -4, 0.0/0.0};
    for (int i = 0; i < 11; i++) {
        double x = v[i];
        errno = 0;
        double s = sqrt(x);
        printf("%g %g %d | %g %g %g %g %g %g | %g %g %g %g\n", x, s, errno, fabs(x), floor(x), ceil(x), trunc(x), round(x), rint(x),
               fmin(x, 1.0), fmax(x, 1.0), copysign(2.0, x), fma(x, x, 1.0));
        float f = (float)x;
        printf("%g %g %g %g %g\n", sqrtf(f < 0 ? -f : f), floorf(f), roundf(f), fminf(f, 0), copysignf(1, f));
    }
}
