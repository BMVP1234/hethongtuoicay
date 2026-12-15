CC      ?= gcc
CFLAGS   = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Ilib/irr_core/include
CORE     = lib/irr_core/src/irr_ctrl.c

.PHONY: test strict misra clean

build:
	mkdir -p build

test: build
	$(CC) $(CFLAGS) -o build/test_ctrl test/test_ctrl.c $(CORE)
	./build/test_ctrl

strict: build
	$(CC) $(CFLAGS) -Werror -c $(CORE) -o build/irr_ctrl.o

misra:
	bash tools/misra/run_misra.sh

clean:
	rm -rf build
