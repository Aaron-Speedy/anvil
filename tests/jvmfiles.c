// tests/jvm.sh: files through cc/jvm/libc.c (stdio and POSIX), against gcc
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
int main(void)
{
    FILE *f = fopen("t1.txt", "w");
    if (!f) { puts("open w failed"); return 1; }
    for (int i = 0; i < 1000; i++) fprintf(f, "line %d\n", i);
    fclose(f);
    f = fopen("t1.txt", "r");
    char buf[64]; long sum = 0; int n = 0;
    while (fgets(buf, sizeof buf, f)) { sum += atoi(buf + 5); n++; }
    printf("%d lines, sum %ld, eof %d\n", n, sum, feof(f));
    fseek(f, 0, SEEK_END);
    printf("size %ld\n", ftell(f));
    fseek(f, 10, SEEK_SET);
    { int c1 = getc(f); int c2 = getc(f); printf("at 10: %c%c ftell %ld\n", c1, c2, ftell(f)); }
    fclose(f);
    f = fopen("t1.txt", "r+");
    fseek(f, 5, SEEK_SET); fputs("XYZ", f);
    fseek(f, 0, SEEK_SET); fgets(buf, sizeof buf, f); printf("r+: %s", buf);
    getc(f); fputs("Q", f); fflush(f);
    rewind(f); fgets(buf, sizeof buf, f); fgets(buf, sizeof buf, f); printf("mixed: %s", buf);
    fclose(f);
    f = fopen("t1.txt", "a"); fputs("appended\n", f); fclose(f);
    f = fopen("t1.txt", "rb"); fseek(f, -9, SEEK_END); fgets(buf, sizeof buf, f); printf("tail: %s", buf); fclose(f);
    { FILE *g = fopen("nope/none.txt", "r"); printf("missing: %d ENOENT %d\n", g != 0, errno == ENOENT); }
    { FILE *g = fopen("t1.txt", "wx"); printf("excl: %d EEXIST %d\n", g != 0, errno == EEXIST); }
    int fd = open("t2.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    unsigned char b[300]; for (int i = 0; i < 300; i++) b[i] = (unsigned char)i;
    printf("write %d\n", (int)write(fd, b, 300));
    close(fd);
    fd = open("t2.bin", O_RDONLY);
    printf("lseek end %ld\n", (long)lseek(fd, 0, SEEK_END));
    lseek(fd, 250, SEEK_SET);
    { int k = (int)read(fd, b, 100); int f0 = b[0]; int k2 = (int)read(fd, b, 10); printf("read %d first %d, again %d\n", k, f0, k2); }
    close(fd);
    { int a = rename("t2.bin", "t3.bin"); int r1 = remove("t3.bin"); int r2 = remove("t3.bin"); printf("rename %d remove %d remove again %d\n", a, r1, r2); }
    { int r = remove("t1.txt"); FILE *g = fopen("t1.txt", "r"); printf("remove t1 %d, open after %d\n", r, g != 0); }
    f = freopen("t4.txt", "w", stdout);
    printf("to a file\n");
    fclose(stdout);
    f = fopen("t4.txt", "r"); fgets(buf, sizeof buf, f); fclose(f); remove("t4.txt");
    fprintf(stderr, "freopen: %s", buf);
    return 0;
}
