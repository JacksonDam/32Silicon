shader-model-3-check: build/tests/shader_model_3_test
	$<

build/tests/shader_model_3_test: tests/unit/shader_model_3_test.c src/fixes/garrys_mod_shaders.c
	@mkdir -p $(@D)
	clang -O1 -Wall -Wextra -Werror -Wno-unused-function tests/unit/shader_model_3_test.c -o $@ -framework OpenGL

.PHONY: shader-model-3-check
