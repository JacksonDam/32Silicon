handles-check: build/tests/handles_test_$(shell uname -m)
	$<

build/tests/handles_test_%: tests/unit/handles_test.m src/bridge/handles.c src/bridge/handles.h src/gmem.h
	@mkdir -p $(@D)
	clang -arch $* -O1 -Wall -Wextra -Werror -fno-objc-arc tests/unit/handles_test.m src/bridge/handles.c -o $@ -framework Foundation

.PHONY: handles-check
