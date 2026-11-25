#include <stdio.h>
#include <string.h>

struct point { int x, y; char name[8]; };

static int area(struct point *p, int scale)
{
    int a = p->x * p->y;
    a *= scale;
    return a;
}

int total(int n)
{
    struct point pts[3] = {{1, 2, "a"}, {3, 4, "b"}, {5, 6, "c"}};
    int sum = 0;
    for (int i = 0; i < n; i++) {
        sum += area(&pts[i], 2);
    }
    return sum;
}

int main(int argc, char **argv)
{
    double ratio = 2.5;
    int t = total(3);
    printf("%d %g %s\n", t, ratio, argc > 1 ? argv[1] : "-");
    return t != 88;
}
