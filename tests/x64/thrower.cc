#include <functional>
#include <stdexcept>
#include <string>
struct Base { virtual ~Base() {} virtual const char *name() const { return "base"; } };
struct Strange {};
void library_throws(int kind)
{
    switch (kind) {
    case 0: throw 17;
    case 1: throw std::string("a longer string than the small ones");
    case 2: throw std::out_of_range("three");
    case 3: throw std::bad_alloc();
    default: throw Strange();
    }
}
int library_catches(const std::function<void()> &f)
{
    try {
        f();
    } catch (const std::logic_error &e) {
        return (int)std::string(e.what()).size();
    }
    return 0;
}
Base *library_base() { static Base b; return &b; }
