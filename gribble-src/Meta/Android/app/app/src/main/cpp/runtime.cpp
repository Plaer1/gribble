#include <cstdlib>
// The standalone Android libraries has no AK crash reporter. Rust retains its default
// panic hook. These desktop registration symbols are required at link time.
using Append = void (*)(void*, const char*, size_t);
extern "C" void ladybird_set_rust_symbol_demangler(bool (*)(const char*, size_t, Append, void*)) {}
extern "C" void ladybird_rust_panic(const unsigned char*, size_t, const unsigned char*, size_t,
    unsigned, unsigned, bool (*)()) { std::abort(); }
extern "C" void ladybird_rust_panic_may_abort() { std::abort(); }
extern "C" void ladybird_rust_panic_hook_returned() {}
extern "C" void ladybird_rust_panic_will_abort() { std::abort(); }
