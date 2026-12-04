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

// scopes, enums, qualifiers, encodings, function pointers, inlined calls
enum color { RED, GREEN = 5, BLUE };
static int (*opfn)(int, int);
static int add(int a, int b) { return a + b; }
volatile int sink;
static int twice(int v)
{
    int w = v * 2;
    return w + sink;
}
__attribute__((constructor)) static void extra(void)
{
    enum color c = GREEN;
    const char *msg = "hi";
    unsigned u = 4000000000u;
    char ch = 'x';
    _Bool ok = 1;
    int x = 1;
    opfn = add;
    {
        int x = 2;
        sink = x + c + opfn(1, 2) + twice(sink);
    }
    sink = x + u + ch + ok + *msg;
}
