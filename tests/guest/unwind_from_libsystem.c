// target: 10.6
// A program without the C++ library takes the unwinder from libSystem, where it has been since Mac OS X 10.6.
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unwind.h>

static int seen_inner, seen_middle, seen_main, frames, order_right = 1;

static _Unwind_Reason_Code look(struct _Unwind_Context *context, void *argument)
{
    Dl_info info;
    ++frames;
    if (dladdr((void *)_Unwind_GetIP(context), &info) && info.dli_sname) {
        if (!strcmp(info.dli_sname, "inner")) seen_inner = frames;
        if (!strcmp(info.dli_sname, "middle")) seen_middle = frames;
        if (!strcmp(info.dli_sname, "main")) seen_main = frames;
    }
    *(int *)argument += 1;
    return _URC_NO_REASON;
}

__attribute__((noinline)) int inner(int x)
{
    int counted = 0;
    _Unwind_Reason_Code code = _Unwind_Backtrace(look, &counted);
    printf("ended %d, counted all %d\n", code == _URC_END_OF_STACK, counted == frames);
    return x + frames;
}
__attribute__((noinline)) int middle(int x) { return inner(x + 1) * 2; }

int main(void)
{
    int r = middle(1);
    printf("inner %d, middle %d, main %d\n", seen_inner > 0, seen_middle > seen_inner, seen_main > seen_middle);
    return r == 0;
}
