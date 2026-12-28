// libpython.so: the python3 command; CPython itself is libpython3.14.so, found through LD_LIBRARY_PATH
#include <Python.h>
int main(int argc, char **argv) { return Py_BytesMain(argc, argv); }
