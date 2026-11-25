// avcc-only: old-style definitions (not C23, so checked against
// kandr.out). With no prototype in scope a float parameter is passed as
// double (default promotions); with one, gcc follows the prototype
// (tcc's tests2/133_old_func.c).
int printf(const char *s, ...);
float fx(x)
float x;
{
    return 2.0 * x;
}
void func(float a);
int main(void)
{
    float fy();
    printf("%g %g\n", fx(2.0), fy(10.0));
    printf("%g %g\n", fx(2.0f), fy(10.0f));
    func(1);
    return 0;
}
float fy(x)
float x;
{
    return 3.0 * x;
}
void func(a)
float a;
{
    printf("%g\n", a);
}
