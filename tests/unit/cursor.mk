# The image of a hidden pointer.
#   make -f tests/unit/cursor.mk cursor-check
CURSOR_OUT ?= build/tests

$(CURSOR_OUT)/cursor_test: tests/unit/cursor_test.m src/bridge/hidden_cursor.m src/bridge/cgdisplay.h tests/unit/cursor.mk
	@mkdir -p $(CURSOR_OUT)
	clang -O1 -Wall -Wextra -Werror -Wno-unused-parameter tests/unit/cursor_test.m src/bridge/hidden_cursor.m -framework AppKit -o $@

cursor-check: $(CURSOR_OUT)/cursor_test
	$(CURSOR_OUT)/cursor_test

.PHONY: cursor-check
