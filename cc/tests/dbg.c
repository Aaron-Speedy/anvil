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

// debug types: a record reached first through a typedef'd pointer to it
// that it contains; record names without struct/union; an anonymous one
typedef struct node *nodep;
struct node { nodep next; int v; };
struct node chain2 = {0, 2}, chain1 = {&chain2, 1};
struct { int a; } anon = {3};
int walk(nodep n) { return n->next ? walk(n->next) + n->v : n->v; }
