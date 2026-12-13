TARGET = battfix
OBJS = main.o core.o

BUILD_PRX = 1
PRX_EXPORTS = exports.exp
USE_KERNEL_LIBS = 1

CFLAGS = -O2 -G0 -Wall -Wextra -fno-builtin-printf
ASFLAGS = $(CFLAGS)

LIBS = -lpspsystemctrl_kernel

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
