// avcc-only: code under a constant-false condition or after a return may
// name functions that exist nowhere (busybox relies on it, as gcc drops it)
extern int nothere(void);
int main(void){ int x = 0; if (0) x = nothere(); x += 1 ? 2 : nothere(); switch (x) { case 2: if (0) { case 3: x = 9; } } return x - 2; }
