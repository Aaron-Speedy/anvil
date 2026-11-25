// regression (sqlite's sqlite3VdbeSwap inlined at -O2): a struct copy of
// more than 256 bytes (rep movsb) whose destination address is in RSI
#include <stdio.h>
#include <string.h>
typedef struct V { int db; struct V *next; struct V **prev; char *sql; int expmask; unsigned char flags; int cnt[9]; char pad[200]; } V;
void swap(V *a, V *b)
{
    V tmp, *t;
    char *z;
    tmp = *a;
    *a = *b;
    *b = tmp;
    t = a->next; a->next = b->next; b->next = t;
    z = a->sql; a->sql = b->sql; b->sql = z;
    b->expmask = a->expmask;
    b->flags = a->flags;
    memcpy(b->cnt, a->cnt, sizeof(b->cnt));
    b->cnt[3]++;
}
__attribute__((noinline)) int prep(V *p, V **out) { static V n; n = *p; n.db = 77; n.sql = "new"; *out = &n; return 0; }
int reprep(V *p)
{
    V *pnew;
    int rc = prep(p, &pnew);
    if (rc) return rc;
    swap(pnew, p);
    return 0;
}
int main(void)
{
    V a = {0};
    a.db = 1; a.sql = "old"; a.cnt[3] = 5; a.expmask = 9;
    reprep(&a);
    printf("%d %s %d %d\n", a.db, a.sql, a.cnt[3], a.expmask);
    return 0;
}
