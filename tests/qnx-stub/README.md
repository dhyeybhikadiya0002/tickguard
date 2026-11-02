# QNX stub headers

These headers declare the small part of the QNX API that `ipc_qnx.c` and `ring.c` use.
The signatures follow the QNX 8.0 library reference.

`make qnx-check` compiles the QNX code against them on Linux.
This catches typos and type errors without a QNX toolchain.
It does not run anything. Build with `make qnx` and test on a QNX target for that.
