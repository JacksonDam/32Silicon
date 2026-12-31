// library: thrower.cc
// link: -std=c++17
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeinfo>
#include <unordered_map>
#include <variant>
#include <vector>

struct Base { virtual ~Base() {} virtual const char *name() const { return "base"; } };
struct Derived : Base { const char *name() const override { return "derived"; } };
struct Loud {
    std::string text;
    Loud(const char *t) : text(t) { std::cout << "make " << text << "\n"; }
    ~Loud() { std::cout << "end " << text << "\n"; }
};

void library_throws(int kind);
int library_catches(const std::function<void()> &f);
Base *library_base();

static Loud global("global");
static thread_local int per_thread = 3;

static int depth(int n)
{
    Loud here(("level " + std::to_string(n)).c_str());
    if (!n) throw std::runtime_error("bottom");
    return depth(n - 1) + 1;
}

static int compare(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int main()
{
    std::cout << "hello " << 42 << ' ' << 2.5 << ' ' << std::hex << 255 << std::dec << ' ' << std::setprecision(3) << 3.14159 << std::endl;
    try {
        depth(2);
    } catch (const std::exception &e) {
        std::cout << "caught " << e.what() << " " << (typeid(e) == typeid(std::runtime_error)) << "\n";
    }
    for (int kind = 0; kind < 5; ++kind) {
        try {
            library_throws(kind);
        } catch (int n) {
            std::cout << "int " << n << "\n";
        } catch (const std::string &s) {
            std::cout << "string " << s << "\n";
        } catch (const std::out_of_range &e) {
            std::cout << "range " << e.what() << "\n";
        } catch (const std::exception &e) {
            std::cout << "exception " << (e.what()[0] != 0) << "\n";
        } catch (...) {
            std::cout << "something\n";
        }
    }
    std::cout << library_catches([] { throw std::logic_error("from the program"); }) << "\n";
    try {
        try {
            throw 5;
        } catch (int) {
            throw;
        }
    } catch (int n) {
        std::cout << "again " << n << "\n";
    }
    std::exception_ptr kept;
    std::thread thrower([&] {
        ++per_thread;
        try {
            throw std::invalid_argument("in a thread");
        } catch (...) {
            kept = std::current_exception();
        }
    });
    thrower.join();
    try {
        std::rethrow_exception(kept);
    } catch (const std::invalid_argument &e) {
        std::cout << e.what() << " " << per_thread << "\n";
    }
    std::unique_ptr<Base> object(new Derived);
    std::cout << object->name() << " " << (dynamic_cast<Derived *>(object.get()) != nullptr) << " " << (dynamic_cast<Derived *>(library_base()) == nullptr) << "\n";
    std::map<std::string, int> words;
    std::istringstream in("the cat and the dog and the bird");
    for (std::string w; in >> w;) ++words[w];
    for (auto &w : words) std::cout << w.first << "=" << w.second << " ";
    std::cout << "\n";
    std::vector<int> v(20);
    std::iota(v.begin(), v.end(), 0);
    std::shuffle(v.begin(), v.end(), std::minstd_rand(5));
    std::sort(v.begin(), v.end(), std::greater<int>());
    std::cout << v[0] << " " << v[19] << " " << std::accumulate(v.begin(), v.end(), 0) << "\n";
    std::smatch m;
    std::string text = "key = value 17";
    if (std::regex_search(text, m, std::regex("(\\w+) = (\\w+) (\\d+)"))) std::cout << m[1] << "," << m[2] << "," << std::stoi(m[3]) << "\n";
    std::mutex lock;
    std::condition_variable ready;
    int turns = 0;
    std::vector<std::thread> threads;
    for (int k = 0; k < 4; ++k)
        threads.emplace_back([&, k] {
            std::unique_lock<std::mutex> hold(lock);
            ready.wait(hold, [&] { return turns == k; });
            ++turns;
            ready.notify_all();
        });
    for (auto &t : threads) t.join();
    std::cout << turns << "\n";
    std::variant<int, std::string> either = "text";
    std::cout << either.index() << " " << std::get<std::string>(either) << "\n";
    try {
        std::get<int>(either);
    } catch (const std::bad_variant_access &) {
        std::cout << "bad variant\n";
    }
    std::unordered_map<std::string, std::shared_ptr<Base>> objects{{"a", std::make_shared<Derived>()}};
    std::cout << objects.at("a")->name() << " " << objects.count("b") << "\n";
    int numbers[] = {3, 1, 2};
    qsort(numbers, 3, sizeof(int), compare);
    std::printf("%d%d%d %s\n", numbers[0], numbers[1], numbers[2], std::to_string(1.5).c_str());
    std::ostringstream out;
    out << std::setw(8) << std::setfill('*') << 3.5 << std::left << std::setw(6) << true;
    std::cout << out.str() << " " << std::string(30, 'x').size() << "\n";
    try {
        std::string().at(3);
    } catch (const std::out_of_range &) {
        std::cout << "at\n";
    }
    try {
        volatile size_t much = SIZE_MAX / 4;
        delete[] new char[much];
    } catch (const std::bad_alloc &) {
        std::cout << "bad_alloc\n";
    }
    return 0;
}
