// One plain warning, for peglib_warnings_are_errors (test/CMakeLists.txt).
// Compiled with the warning flags of the tests it must not build: that is
// what keeps -Werror and /WX from being lost on one compiler of the matrix
// without anyone noticing, since the tests would still pass there, only more
// quietly. Every compiler of the matrix reports the unused local, under
// -Wall and under /W4, and names it.
int main()
{
    int unused = 0;
    return 0;
}
