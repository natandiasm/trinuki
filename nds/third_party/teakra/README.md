# Teakra

The DSi's sound processor (XpertTeak), by Weiyi Wang and others: https://github.com/wwylele/teakra, at commit
3d697a18df504f4677b65129d9ab14c7c597e3eb, MIT (`LICENSE`). Only the emulator itself is here, without its tools and tests.

Changed for Trinuki: its memory is the console's, in blocks that move; ticks that change nothing are added up; an error stops
the processor instead of the app; what is not known is said only a few times;
instructions are looked for when first met; a program that only waits is skipped over; a copy starts whatever its other
settings are.
