int sign(int a) {
    if (a < 0) { return 7; }
    if (a > 0) { return 9; }
}
int main(void) {
    int s;
    s = sign(5);
    if (s != 9) { return 1; }
    s = sign(0 - 5);
    if (s != 7) { return 2; }
}
