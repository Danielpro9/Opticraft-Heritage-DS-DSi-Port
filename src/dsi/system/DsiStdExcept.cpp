// The standard exception classes (<stdexcept>) and the library's
// std::__throw_*() helpers, defined here so the linker never pulls in
// libstdc++'s own (stdexcept.o, cow-stdexcept.o, cxx11-stdexcept.o,
// functexcept.o). Theirs keep each message in an old-ABI, reference-counted
// std::string, and that one need dragged in the whole old-ABI string
// (cow-string-inst.o) and, through it, std::random_device and
// std::system_error: ~25 KB of code and tables in RAM the game never uses
// otherwise (ARM9 link map). Same classes, same layout (the message is the
// one pointer __cow_string holds), same types thrown and caught, same what()
// text; the message is a plain malloc'd copy instead.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <exception>

namespace
{
const char kEmpty[1] = {0};

const char *copyMessage(const char *s, std::size_t n)
{
	char *p = static_cast<char *>(std::malloc(n + 1));
	if (p == nullptr)
		return kEmpty; // no memory for the text: an empty what()
	std::memcpy(p, s, n);
	p[n] = 0;
	return p;
}
void freeMessage(const char *p)
{
	if (p != nullptr && p != kEmpty)
		std::free(const_cast<char *>(p));
}
} // namespace

namespace std
{
__cow_string::__cow_string() : _M_p(kEmpty) {}
__cow_string::__cow_string(const std::string &s) : _M_p(copyMessage(s.data(), s.size())) {}
__cow_string::__cow_string(const char *s, size_t n) : _M_p(copyMessage(s, n)) {}
__cow_string::__cow_string(const __cow_string &o) noexcept : _M_p(copyMessage(o._M_p, std::strlen(o._M_p))) {}
__cow_string &__cow_string::operator=(const __cow_string &o) noexcept
{
	if (this != &o)
	{
		const char *p = copyMessage(o._M_p, std::strlen(o._M_p));
		freeMessage(_M_p);
		_M_p = p;
	}
	return *this;
}
__cow_string::~__cow_string() { freeMessage(_M_p); }
__cow_string::__cow_string(__cow_string &&o) noexcept : _M_p(o._M_p) { o._M_p = kEmpty; }
__cow_string &__cow_string::operator=(__cow_string &&o) noexcept
{
	if (this != &o)
	{
		freeMessage(_M_p);
		_M_p = o._M_p;
		o._M_p = kEmpty;
	}
	return *this;
}

logic_error::logic_error(const string &a) : _M_msg(a) {}
logic_error::logic_error(const char *a) : _M_msg(a, std::strlen(a)) {}
logic_error::logic_error(logic_error &&) noexcept = default;
logic_error &logic_error::operator=(logic_error &&) noexcept = default;
logic_error::logic_error(const logic_error &) noexcept = default;
logic_error &logic_error::operator=(const logic_error &) noexcept = default;
logic_error::~logic_error() noexcept {}
const char *logic_error::what() const noexcept { return _M_msg._M_p; }

runtime_error::runtime_error(const string &a) : _M_msg(a) {}
runtime_error::runtime_error(const char *a) : _M_msg(a, std::strlen(a)) {}
runtime_error::runtime_error(runtime_error &&) noexcept = default;
runtime_error &runtime_error::operator=(runtime_error &&) noexcept = default;
runtime_error::runtime_error(const runtime_error &) noexcept = default;
runtime_error &runtime_error::operator=(const runtime_error &) noexcept = default;
runtime_error::~runtime_error() noexcept {}
const char *runtime_error::what() const noexcept { return _M_msg._M_p; }

#define DSI_STDEXCEPT_CLASS(name, base) \
	name::name(const string &a) : base(a) {} \
	name::name(const char *a) : base(a) {} \
	name::~name() noexcept {}
DSI_STDEXCEPT_CLASS(domain_error, logic_error)
DSI_STDEXCEPT_CLASS(invalid_argument, logic_error)
DSI_STDEXCEPT_CLASS(length_error, logic_error)
DSI_STDEXCEPT_CLASS(out_of_range, logic_error)
DSI_STDEXCEPT_CLASS(range_error, runtime_error)
DSI_STDEXCEPT_CLASS(overflow_error, runtime_error)
DSI_STDEXCEPT_CLASS(underflow_error, runtime_error)
#undef DSI_STDEXCEPT_CLASS

void __throw_bad_exception() { throw bad_exception(); }
void __throw_bad_alloc() { throw bad_alloc(); }
void __throw_bad_array_new_length() { throw bad_array_new_length(); }
void __throw_bad_cast() { throw bad_cast(); }
void __throw_bad_typeid() { throw bad_typeid(); }
void __throw_logic_error(const char *s) { throw logic_error(s); }
void __throw_domain_error(const char *s) { throw domain_error(s); }
void __throw_invalid_argument(const char *s) { throw invalid_argument(s); }
void __throw_length_error(const char *s) { throw length_error(s); }
void __throw_out_of_range(const char *s) { throw out_of_range(s); }
void __throw_runtime_error(const char *s) { throw runtime_error(s); }
void __throw_range_error(const char *s) { throw range_error(s); }
void __throw_overflow_error(const char *s) { throw overflow_error(s); }
void __throw_underflow_error(const char *s) { throw underflow_error(s); }
void __throw_out_of_range_fmt(const char *fmt, ...)
{
	// The library's own formatter only knows %s, %zu and %%; vsnprintf
	// reads those the same way.
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	throw out_of_range(buf);
}
} // namespace std
