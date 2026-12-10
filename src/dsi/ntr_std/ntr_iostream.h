// A small stand-in for <ios>/<istream>/<ostream>/<sstream>/<fstream>/<iomanip>
// for the plain-DS (4 MB) build only.
//
// libstdc++'s streams drag in the whole locale machinery (facets for char and
// wchar_t, ctype/codecvt tables, ios_base::failure, ...): about 300 KB of code and
// read-only data in the ARM9 image, for a game that formats a handful of numbers.
// This header provides the subset the game uses, char only, with no locale: the
// "C" locale rules, formatted through snprintf/strto*.
//
// It shadows the standard headers (the Makefile puts this directory first on the
// include path for NTR_COMPAT=1 only), so the DSi build keeps the real library.
// <iosfwd> and <string> stay libstdc++'s; the class templates declared there are
// defined here.
#pragma once

#include <iosfwd>
#include <string>
#include <iterator>
#include <type_traits>
#include <limits>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <cmath>

namespace std
{

// Plain-DS stand-in: no facets. Only here so `imbue(std::locale::classic())` and
// `std::locale("")` keep compiling; they change nothing.
class locale
{
public:
	locale() noexcept {}
	explicit locale(const char *) {}
	static const locale &classic()
	{
		static const locale l;
		return l;
	}
};

class ios_base
{
public:
	typedef unsigned int fmtflags;
	typedef unsigned int iostate;
	typedef unsigned int openmode;
	typedef int seekdir;

	static constexpr fmtflags boolalpha = 1u << 0;
	static constexpr fmtflags dec = 1u << 1;
	static constexpr fmtflags fixed = 1u << 2;
	static constexpr fmtflags hex = 1u << 3;
	static constexpr fmtflags internal = 1u << 4;
	static constexpr fmtflags left = 1u << 5;
	static constexpr fmtflags oct = 1u << 6;
	static constexpr fmtflags right = 1u << 7;
	static constexpr fmtflags scientific = 1u << 8;
	static constexpr fmtflags showbase = 1u << 9;
	static constexpr fmtflags showpoint = 1u << 10;
	static constexpr fmtflags showpos = 1u << 11;
	static constexpr fmtflags skipws = 1u << 12;
	static constexpr fmtflags unitbuf = 1u << 13;
	static constexpr fmtflags uppercase = 1u << 14;
	static constexpr fmtflags adjustfield = left | right | internal;
	static constexpr fmtflags basefield = dec | oct | hex;
	static constexpr fmtflags floatfield = scientific | fixed;

	static constexpr iostate goodbit = 0;
	static constexpr iostate badbit = 1u;
	static constexpr iostate eofbit = 2u;
	static constexpr iostate failbit = 4u;

	static constexpr openmode app = 1u;
	static constexpr openmode ate = 2u;
	static constexpr openmode binary = 4u;
	static constexpr openmode in = 8u;
	static constexpr openmode out = 16u;
	static constexpr openmode trunc = 32u;

	static constexpr seekdir beg = 0;
	static constexpr seekdir cur = 1;
	static constexpr seekdir end = 2;

	fmtflags flags() const { return flags_; }
	fmtflags flags(fmtflags f)
	{
		fmtflags old = flags_;
		flags_ = f;
		return old;
	}
	fmtflags setf(fmtflags f)
	{
		fmtflags old = flags_;
		flags_ |= f;
		return old;
	}
	fmtflags setf(fmtflags f, fmtflags mask)
	{
		fmtflags old = flags_;
		flags_ = (flags_ & ~mask) | (f & mask);
		return old;
	}
	void unsetf(fmtflags mask) { flags_ &= ~mask; }
	streamsize precision() const { return prec_; }
	streamsize precision(streamsize p)
	{
		streamsize old = prec_;
		prec_ = p;
		return old;
	}
	streamsize width() const { return width_; }
	streamsize width(streamsize w)
	{
		streamsize old = width_;
		width_ = w;
		return old;
	}
	locale imbue(const locale &) { return locale(); }
	locale getloc() const { return locale(); }
	static bool sync_with_stdio(bool = true) { return true; }

protected:
	ios_base() : flags_(skipws | dec), prec_(6), width_(0) {}
	~ios_base() {}

	fmtflags flags_;
	streamsize prec_;
	streamsize width_;
};

template <typename CharT, typename Traits>
class basic_streambuf
{
public:
	typedef CharT char_type;
	typedef Traits traits_type;
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;

	virtual ~basic_streambuf() {}

	basic_streambuf *pubsetbuf(char_type *s, streamsize n) { return setbuf(s, n); }
	pos_type pubseekoff(off_type off, ios_base::seekdir dir, ios_base::openmode which = ios_base::in | ios_base::out)
	{
		return seekoff(off, dir, which);
	}
	pos_type pubseekpos(pos_type pos, ios_base::openmode which = ios_base::in | ios_base::out)
	{
		return seekpos(pos, which);
	}
	int pubsync() { return sync(); }

	streamsize in_avail()
	{
		const streamsize n = egptr_ - gptr_;
		return n > 0 ? n : showmanyc();
	}
	int_type snextc()
	{
		if (Traits::eq_int_type(sbumpc(), Traits::eof()))
			return Traits::eof();
		return sgetc();
	}
	int_type sbumpc()
	{
		if (gptr_ < egptr_)
			return Traits::to_int_type(*gptr_++);
		return uflow();
	}
	int_type sgetc()
	{
		if (gptr_ < egptr_)
			return Traits::to_int_type(*gptr_);
		return underflow();
	}
	streamsize sgetn(char_type *s, streamsize n) { return xsgetn(s, n); }
	int_type sputbackc(char_type c)
	{
		if (eback_ < gptr_ && Traits::eq(c, gptr_[-1]))
		{
			--gptr_;
			return Traits::to_int_type(*gptr_);
		}
		return pbackfail(Traits::to_int_type(c));
	}
	int_type sungetc()
	{
		if (eback_ < gptr_)
		{
			--gptr_;
			return Traits::to_int_type(*gptr_);
		}
		return pbackfail();
	}
	int_type sputc(char_type c)
	{
		if (pptr_ < epptr_)
		{
			*pptr_++ = c;
			return Traits::to_int_type(c);
		}
		return overflow(Traits::to_int_type(c));
	}
	streamsize sputn(const char_type *s, streamsize n) { return xsputn(s, n); }

protected:
	basic_streambuf() : eback_(0), gptr_(0), egptr_(0), pbase_(0), pptr_(0), epptr_(0) {}

	char_type *eback() const { return eback_; }
	char_type *gptr() const { return gptr_; }
	char_type *egptr() const { return egptr_; }
	void gbump(int n) { gptr_ += n; }
	void setg(char_type *b, char_type *n, char_type *e)
	{
		eback_ = b;
		gptr_ = n;
		egptr_ = e;
	}
	char_type *pbase() const { return pbase_; }
	char_type *pptr() const { return pptr_; }
	char_type *epptr() const { return epptr_; }
	void pbump(int n) { pptr_ += n; }
	void setp(char_type *b, char_type *e)
	{
		pbase_ = pptr_ = b;
		epptr_ = e;
	}

	virtual basic_streambuf *setbuf(char_type *, streamsize) { return this; }
	virtual pos_type seekoff(off_type, ios_base::seekdir, ios_base::openmode = ios_base::in | ios_base::out)
	{
		return pos_type(off_type(-1));
	}
	virtual pos_type seekpos(pos_type, ios_base::openmode = ios_base::in | ios_base::out)
	{
		return pos_type(off_type(-1));
	}
	virtual int sync() { return 0; }
	virtual streamsize showmanyc() { return 0; }
	virtual streamsize xsgetn(char_type *s, streamsize n)
	{
		streamsize done = 0;
		while (done < n)
		{
			if (gptr_ < egptr_)
			{
				streamsize chunk = egptr_ - gptr_;
				if (chunk > n - done)
					chunk = n - done;
				Traits::copy(s, gptr_, static_cast<size_t>(chunk));
				s += chunk;
				gptr_ += chunk;
				done += chunk;
			}
			else
			{
				const int_type c = uflow();
				if (Traits::eq_int_type(c, Traits::eof()))
					break;
				*s++ = Traits::to_char_type(c);
				++done;
			}
		}
		return done;
	}
	virtual int_type underflow() { return Traits::eof(); }
	virtual int_type uflow()
	{
		if (Traits::eq_int_type(underflow(), Traits::eof()))
			return Traits::eof();
		return Traits::to_int_type(*gptr_++);
	}
	virtual int_type pbackfail(int_type = Traits::eof()) { return Traits::eof(); }
	virtual streamsize xsputn(const char_type *s, streamsize n)
	{
		streamsize done = 0;
		while (done < n)
		{
			if (pptr_ < epptr_)
			{
				streamsize chunk = epptr_ - pptr_;
				if (chunk > n - done)
					chunk = n - done;
				Traits::copy(pptr_, s, static_cast<size_t>(chunk));
				s += chunk;
				pptr_ += chunk;
				done += chunk;
			}
			else
			{
				if (Traits::eq_int_type(overflow(Traits::to_int_type(*s)), Traits::eof()))
					break;
				++s;
				++done;
			}
		}
		return done;
	}
	virtual int_type overflow(int_type = Traits::eof()) { return Traits::eof(); }

private:
	basic_streambuf(const basic_streambuf &);
	basic_streambuf &operator=(const basic_streambuf &);

	char_type *eback_, *gptr_, *egptr_;
	char_type *pbase_, *pptr_, *epptr_;
};

template <typename CharT, typename Traits>
class basic_ios : public ios_base
{
public:
	typedef CharT char_type;
	typedef Traits traits_type;
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;
	typedef basic_streambuf<CharT, Traits> streambuf_type;

	explicit operator bool() const { return !fail(); }
	bool operator!() const { return fail(); }
	iostate rdstate() const { return state_; }
	void clear(iostate s = goodbit) { state_ = rdbuf_ != 0 ? s : (s | badbit); }
	void setstate(iostate s) { clear(state_ | s); }
	bool good() const { return state_ == 0; }
	bool eof() const { return (state_ & eofbit) != 0; }
	bool fail() const { return (state_ & (badbit | failbit)) != 0; }
	bool bad() const { return (state_ & badbit) != 0; }
	iostate exceptions() const { return 0; }
	void exceptions(iostate) {}

	streambuf_type *rdbuf() const { return rdbuf_; }
	streambuf_type *rdbuf(streambuf_type *sb)
	{
		streambuf_type *old = rdbuf_;
		rdbuf_ = sb;
		clear();
		return old;
	}
	char_type fill() const { return fill_; }
	char_type fill(char_type c)
	{
		char_type old = fill_;
		fill_ = c;
		return old;
	}
	char widen(char c) const { return c; }
	char narrow(char_type c, char) const { return static_cast<char>(c); }

protected:
	basic_ios() : state_(goodbit), rdbuf_(0), fill_(' ') {}
	~basic_ios() {}
	void init(streambuf_type *sb)
	{
		rdbuf_ = sb;
		state_ = sb != 0 ? goodbit : badbit;
		flags_ = skipws | dec;
		prec_ = 6;
		width_ = 0;
		fill_ = ' ';
	}

private:
	iostate state_;
	streambuf_type *rdbuf_;
	char_type fill_;
};

// ---------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------

template <typename CharT, typename Traits>
class basic_ostream : virtual public basic_ios<CharT, Traits>
{
public:
	typedef CharT char_type;
	typedef Traits traits_type;
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;
	typedef basic_ios<CharT, Traits> ios_type;
	typedef basic_streambuf<CharT, Traits> streambuf_type;
	typedef basic_ostream<CharT, Traits> ostream_type;

	explicit basic_ostream(streambuf_type *sb) { this->init(sb); }
	virtual ~basic_ostream() {}

	ostream_type &put(char_type c)
	{
		if (this->good() && Traits::eq_int_type(this->rdbuf()->sputc(c), Traits::eof()))
			this->setstate(ios_base::badbit);
		return *this;
	}
	ostream_type &write(const char_type *s, streamsize n)
	{
		if (this->good() && this->rdbuf()->sputn(s, n) != n)
			this->setstate(ios_base::badbit);
		return *this;
	}
	ostream_type &flush()
	{
		if (this->rdbuf() != 0 && this->rdbuf()->pubsync() == -1)
			this->setstate(ios_base::badbit);
		return *this;
	}
	pos_type tellp()
	{
		if (this->fail())
			return pos_type(off_type(-1));
		return this->rdbuf()->pubseekoff(0, ios_base::cur, ios_base::out);
	}
	ostream_type &seekp(pos_type pos)
	{
		if (!this->fail() && this->rdbuf()->pubseekpos(pos, ios_base::out) == pos_type(off_type(-1)))
			this->setstate(ios_base::failbit);
		return *this;
	}
	ostream_type &seekp(off_type off, ios_base::seekdir dir)
	{
		if (!this->fail() && this->rdbuf()->pubseekoff(off, dir, ios_base::out) == pos_type(off_type(-1)))
			this->setstate(ios_base::failbit);
		return *this;
	}

	ostream_type &operator<<(ostream_type &(*pf)(ostream_type &)) { return pf(*this); }
	ostream_type &operator<<(ios_type &(*pf)(ios_type &))
	{
		pf(*this);
		return *this;
	}
	ostream_type &operator<<(ios_base &(*pf)(ios_base &))
	{
		pf(*this);
		return *this;
	}
	ostream_type &operator<<(bool v)
	{
		if (this->flags() & ios_base::boolalpha)
			return padded(v ? "true" : "false", v ? 4 : 5);
		return integer(static_cast<unsigned long long>(v), false);
	}
	ostream_type &operator<<(short v) { return signedInt(v); }
	ostream_type &operator<<(unsigned short v) { return unsignedInt(v); }
	ostream_type &operator<<(int v) { return signedInt(v); }
	ostream_type &operator<<(unsigned int v) { return unsignedInt(v); }
	ostream_type &operator<<(long v) { return signedInt(v); }
	ostream_type &operator<<(unsigned long v) { return unsignedInt(v); }
	ostream_type &operator<<(long long v) { return signedInt(v); }
	ostream_type &operator<<(unsigned long long v) { return unsignedInt(v); }
	ostream_type &operator<<(float v) { return floating(static_cast<double>(v)); }
	ostream_type &operator<<(double v) { return floating(v); }
	ostream_type &operator<<(long double v) { return floating(static_cast<double>(v)); }
	ostream_type &operator<<(const void *p)
	{
		char buf[32];
		const int n = snprintf(buf, sizeof(buf), "%p", p);
		return padded(buf, n);
	}
	ostream_type &operator<<(streambuf_type *sb)
	{
		if (sb == 0)
		{
			this->setstate(ios_base::badbit);
			return *this;
		}
		for (;;)
		{
			const int_type c = sb->sbumpc();
			if (Traits::eq_int_type(c, Traits::eof()))
				break;
			put(Traits::to_char_type(c));
		}
		return *this;
	}

	// The text of a formatted insertion, padded to width() and reset.
	ostream_type &padded(const char *s, int n)
	{
		streamsize w = this->width();
		this->width(0);
		if (!this->good())
			return *this;
		if (w > n)
		{
			const streamsize pad = w - n;
			const ios_base::fmtflags adj = this->flags() & ios_base::adjustfield;
			if (adj == ios_base::left)
			{
				write(s, n);
				fillN(pad);
			}
			else if (adj == ios_base::internal && n > 0 && (s[0] == '-' || s[0] == '+'))
			{
				write(s, 1);
				fillN(pad);
				write(s + 1, n - 1);
			}
			else if (adj == ios_base::internal && n > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
			{
				write(s, 2);
				fillN(pad);
				write(s + 2, n - 2);
			}
			else
			{
				fillN(pad);
				write(s, n);
			}
		}
		else
			write(s, n);
		if (this->flags() & ios_base::unitbuf)
			flush();
		return *this;
	}

private:
	void fillN(streamsize n)
	{
		const char_type c = this->fill();
		while (n-- > 0 && this->good())
			put(c);
	}

	template <typename T>
	ostream_type &signedInt(T v)
	{
		const ios_base::fmtflags base = this->flags() & ios_base::basefield;
		if (base == ios_base::hex || base == ios_base::oct)
			return integer(static_cast<unsigned long long>(static_cast<typename make_unsigned<T>::type>(v)), false);
		return integer(v < 0 ? 0ull - static_cast<unsigned long long>(static_cast<long long>(v))
		                     : static_cast<unsigned long long>(v),
			v < 0);
	}
	template <typename T>
	ostream_type &unsignedInt(T v)
	{
		return integer(static_cast<unsigned long long>(v), false);
	}
	ostream_type &integer(unsigned long long v, bool negative)
	{
		char tmp[80];
		char *end = tmp + sizeof(tmp);
		char *p = end;
		const ios_base::fmtflags fl = this->flags();
		const ios_base::fmtflags base = fl & ios_base::basefield;
		const unsigned radix = base == ios_base::hex ? 16u : (base == ios_base::oct ? 8u : 10u);
		const char *digits = (fl & ios_base::uppercase) ? "0123456789ABCDEF" : "0123456789abcdef";
		if (v == 0)
			*--p = '0';
		while (v != 0)
		{
			*--p = digits[v % radix];
			v /= radix;
		}
		if ((fl & ios_base::showbase) && radix == 16 && p != end && !(end - p == 1 && *p == '0'))
		{
			*--p = (fl & ios_base::uppercase) ? 'X' : 'x';
			*--p = '0';
		}
		else if ((fl & ios_base::showbase) && radix == 8 && *p != '0')
			*--p = '0';
		if (radix == 10)
		{
			if (negative)
				*--p = '-';
			else if (fl & ios_base::showpos)
				*--p = '+';
		}
		return padded(p, static_cast<int>(end - p));
	}
	ostream_type &floating(double v)
	{
		char fmt[16];
		char buf[400];
		const ios_base::fmtflags fl = this->flags();
		const ios_base::fmtflags ff = fl & ios_base::floatfield;
		char *f = fmt;
		*f++ = '%';
		if (fl & ios_base::showpos)
			*f++ = '+';
		if (fl & ios_base::showpoint)
			*f++ = '#';
		*f++ = '.';
		*f++ = '*';
		const bool up = (fl & ios_base::uppercase) != 0;
		if (ff == ios_base::fixed)
			*f++ = up ? 'F' : 'f';
		else if (ff == ios_base::scientific)
			*f++ = up ? 'E' : 'e';
		else if (ff == (ios_base::fixed | ios_base::scientific))
			*f++ = up ? 'A' : 'a';
		else
			*f++ = up ? 'G' : 'g';
		*f = 0;
		int prec = static_cast<int>(this->precision());
		if (prec < 0)
			prec = 6;
		if (prec > 100)
			prec = 100;
		int n = snprintf(buf, sizeof(buf), fmt, prec, v);
		if (n < 0)
			n = 0;
		if (n >= static_cast<int>(sizeof(buf)))
			n = static_cast<int>(sizeof(buf)) - 1;
		return padded(buf, n);
	}
};

template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &operator<<(basic_ostream<CharT, Traits> &os, char c)
{
	char s[1] = {c};
	return os.padded(s, 1);
}
template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &operator<<(basic_ostream<CharT, Traits> &os, signed char c)
{
	char s[1] = {static_cast<char>(c)};
	return os.padded(s, 1);
}
template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &operator<<(basic_ostream<CharT, Traits> &os, unsigned char c)
{
	char s[1] = {static_cast<char>(c)};
	return os.padded(s, 1);
}
template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &operator<<(basic_ostream<CharT, Traits> &os, const char *s)
{
	if (s == 0)
	{
		os.setstate(ios_base::badbit);
		return os;
	}
	return os.padded(s, static_cast<int>(strlen(s)));
}
// The std::string insertion: a plain function so it wins over libstdc++'s
// template (which needs the real sentry/locale members).
inline ostream &operator<<(ostream &os, const string &s)
{
	return os.padded(s.data(), static_cast<int>(s.size()));
}

template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &endl(basic_ostream<CharT, Traits> &os)
{
	os.put('\n');
	os.flush();
	return os;
}
template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &ends(basic_ostream<CharT, Traits> &os)
{
	os.put('\0');
	return os;
}
template <typename CharT, typename Traits>
basic_ostream<CharT, Traits> &flush(basic_ostream<CharT, Traits> &os)
{
	os.flush();
	return os;
}

inline ios_base &boolalpha(ios_base &b) { b.setf(ios_base::boolalpha); return b; }
inline ios_base &noboolalpha(ios_base &b) { b.unsetf(ios_base::boolalpha); return b; }
inline ios_base &showbase(ios_base &b) { b.setf(ios_base::showbase); return b; }
inline ios_base &noshowbase(ios_base &b) { b.unsetf(ios_base::showbase); return b; }
inline ios_base &showpoint(ios_base &b) { b.setf(ios_base::showpoint); return b; }
inline ios_base &noshowpoint(ios_base &b) { b.unsetf(ios_base::showpoint); return b; }
inline ios_base &showpos(ios_base &b) { b.setf(ios_base::showpos); return b; }
inline ios_base &noshowpos(ios_base &b) { b.unsetf(ios_base::showpos); return b; }
inline ios_base &skipws(ios_base &b) { b.setf(ios_base::skipws); return b; }
inline ios_base &noskipws(ios_base &b) { b.unsetf(ios_base::skipws); return b; }
inline ios_base &uppercase(ios_base &b) { b.setf(ios_base::uppercase); return b; }
inline ios_base &nouppercase(ios_base &b) { b.unsetf(ios_base::uppercase); return b; }
inline ios_base &unitbuf(ios_base &b) { b.setf(ios_base::unitbuf); return b; }
inline ios_base &nounitbuf(ios_base &b) { b.unsetf(ios_base::unitbuf); return b; }
inline ios_base &internal(ios_base &b) { b.setf(ios_base::internal, ios_base::adjustfield); return b; }
inline ios_base &left(ios_base &b) { b.setf(ios_base::left, ios_base::adjustfield); return b; }
inline ios_base &right(ios_base &b) { b.setf(ios_base::right, ios_base::adjustfield); return b; }
inline ios_base &dec(ios_base &b) { b.setf(ios_base::dec, ios_base::basefield); return b; }
inline ios_base &hex(ios_base &b) { b.setf(ios_base::hex, ios_base::basefield); return b; }
inline ios_base &oct(ios_base &b) { b.setf(ios_base::oct, ios_base::basefield); return b; }
inline ios_base &fixed(ios_base &b) { b.setf(ios_base::fixed, ios_base::floatfield); return b; }
inline ios_base &scientific(ios_base &b) { b.setf(ios_base::scientific, ios_base::floatfield); return b; }
inline ios_base &hexfloat(ios_base &b) { b.setf(ios_base::fixed | ios_base::scientific, ios_base::floatfield); return b; }
inline ios_base &defaultfloat(ios_base &b) { b.unsetf(ios_base::floatfield); return b; }

struct _Setw { int n; };
struct _Setfill { char c; };
struct _Setprecision { int n; };
struct _Setbase { int base; };
struct _Setiosflags { ios_base::fmtflags m; };
struct _Resetiosflags { ios_base::fmtflags m; };
inline _Setw setw(int n) { return _Setw{n}; }
inline _Setfill setfill(char c) { return _Setfill{c}; }
inline _Setprecision setprecision(int n) { return _Setprecision{n}; }
inline _Setbase setbase(int b) { return _Setbase{b}; }
inline _Setiosflags setiosflags(ios_base::fmtflags m) { return _Setiosflags{m}; }
inline _Resetiosflags resetiosflags(ios_base::fmtflags m) { return _Resetiosflags{m}; }
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Setw m) { os.width(m.n); return os; }
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Setfill m) { os.fill(m.c); return os; }
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Setprecision m) { os.precision(m.n); return os; }
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Setbase m)
{
	os.setf(m.base == 16 ? ios_base::hex : (m.base == 8 ? ios_base::oct : ios_base::dec), ios_base::basefield);
	return os;
}
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Setiosflags m) { os.setf(m.m); return os; }
template <typename C, typename T>
basic_ostream<C, T> &operator<<(basic_ostream<C, T> &os, _Resetiosflags m) { os.setf(0, m.m); return os; }
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, _Setw m) { is.width(m.n); return is; }
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, _Setprecision m) { is.precision(m.n); return is; }
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, _Setbase m)
{
	is.setf(m.base == 16 ? ios_base::hex : (m.base == 8 ? ios_base::oct : ios_base::dec), ios_base::basefield);
	return is;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

template <typename CharT, typename Traits>
class basic_istream : virtual public basic_ios<CharT, Traits>
{
public:
	typedef CharT char_type;
	typedef Traits traits_type;
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;
	typedef basic_ios<CharT, Traits> ios_type;
	typedef basic_streambuf<CharT, Traits> streambuf_type;
	typedef basic_istream<CharT, Traits> istream_type;

	explicit basic_istream(streambuf_type *sb) : gcount_(0), attempted_(false) { this->init(sb); }
	virtual ~basic_istream() {}

	streamsize gcount() const { return gcount_; }

	int_type get()
	{
		gcount_ = 0;
		if (!this->good())
			return Traits::eof();
		const int_type c = this->rdbuf()->sbumpc();
		if (Traits::eq_int_type(c, Traits::eof()))
		{
			this->setstate(ios_base::eofbit | ios_base::failbit);
			return c;
		}
		gcount_ = 1;
		return c;
	}
	istream_type &get(char_type &c)
	{
		const int_type r = get();
		if (!Traits::eq_int_type(r, Traits::eof()))
			c = Traits::to_char_type(r);
		return *this;
	}
	istream_type &get(char_type *s, streamsize n, char_type delim)
	{
		gcount_ = 0;
		if (!this->good() || n <= 0)
		{
			if (n <= 0)
				this->setstate(ios_base::failbit);
			return *this;
		}
		while (gcount_ < n - 1)
		{
			const int_type c = this->rdbuf()->sgetc();
			if (Traits::eq_int_type(c, Traits::eof()))
			{
				this->setstate(ios_base::eofbit);
				break;
			}
			if (Traits::to_char_type(c) == delim)
				break;
			*s++ = Traits::to_char_type(c);
			this->rdbuf()->sbumpc();
			++gcount_;
		}
		*s = char_type();
		if (gcount_ == 0)
			this->setstate(ios_base::failbit);
		return *this;
	}
	istream_type &get(char_type *s, streamsize n) { return get(s, n, '\n'); }
	istream_type &getline(char_type *s, streamsize n, char_type delim)
	{
		gcount_ = 0;
		if (!this->good())
			return *this;
		bool terminated = false;
		while (gcount_ < n - 1)
		{
			const int_type c = this->rdbuf()->sbumpc();
			if (Traits::eq_int_type(c, Traits::eof()))
			{
				this->setstate(ios_base::eofbit);
				break;
			}
			++gcount_;
			if (Traits::to_char_type(c) == delim)
			{
				terminated = true;
				break;
			}
			*s++ = Traits::to_char_type(c);
		}
		if (n > 0)
			*s = char_type();
		if (gcount_ == 0 && !terminated)
			this->setstate(ios_base::failbit);
		else if (!terminated && gcount_ >= n - 1 && !this->eof())
			this->setstate(ios_base::failbit);
		return *this;
	}
	istream_type &getline(char_type *s, streamsize n) { return getline(s, n, '\n'); }
	istream_type &read(char_type *s, streamsize n)
	{
		gcount_ = 0;
		if (!this->good())
		{
			this->setstate(ios_base::failbit);
			return *this;
		}
		gcount_ = this->rdbuf()->sgetn(s, n);
		if (gcount_ != n)
			this->setstate(ios_base::eofbit | ios_base::failbit);
		return *this;
	}
	streamsize readsome(char_type *s, streamsize n)
	{
		gcount_ = 0;
		if (!this->good())
			return 0;
		const streamsize avail = this->rdbuf()->in_avail();
		if (avail < 0)
		{
			this->setstate(ios_base::eofbit);
			return 0;
		}
		gcount_ = this->rdbuf()->sgetn(s, avail < n ? avail : n);
		return gcount_;
	}
	istream_type &ignore(streamsize n = 1, int_type delim = Traits::eof())
	{
		gcount_ = 0;
		if (!this->good())
			return *this;
		while (n == numeric_limits<streamsize>::max() || gcount_ < n)
		{
			const int_type c = this->rdbuf()->sbumpc();
			if (Traits::eq_int_type(c, Traits::eof()))
			{
				this->setstate(ios_base::eofbit);
				break;
			}
			++gcount_;
			if (Traits::eq_int_type(c, delim))
				break;
		}
		return *this;
	}
	int_type peek()
	{
		gcount_ = 0;
		if (!this->good())
			return Traits::eof();
		const int_type c = this->rdbuf()->sgetc();
		if (Traits::eq_int_type(c, Traits::eof()))
			this->setstate(ios_base::eofbit);
		return c;
	}
	istream_type &putback(char_type c)
	{
		gcount_ = 0;
		this->clear(this->rdstate() & ~ios_base::eofbit);
		if (this->good() && Traits::eq_int_type(this->rdbuf()->sputbackc(c), Traits::eof()))
			this->setstate(ios_base::badbit);
		return *this;
	}
	istream_type &unget()
	{
		gcount_ = 0;
		this->clear(this->rdstate() & ~ios_base::eofbit);
		if (this->good() && Traits::eq_int_type(this->rdbuf()->sungetc(), Traits::eof()))
			this->setstate(ios_base::badbit);
		return *this;
	}
	int sync()
	{
		if (this->rdbuf() == 0)
			return -1;
		if (this->rdbuf()->pubsync() == -1)
		{
			this->setstate(ios_base::badbit);
			return -1;
		}
		return 0;
	}
	pos_type tellg()
	{
		if (this->fail())
			return pos_type(off_type(-1));
		return this->rdbuf()->pubseekoff(0, ios_base::cur, ios_base::in);
	}
	istream_type &seekg(pos_type pos)
	{
		this->clear(this->rdstate() & ~ios_base::eofbit);
		if (!this->fail() && this->rdbuf()->pubseekpos(pos, ios_base::in) == pos_type(off_type(-1)))
			this->setstate(ios_base::failbit);
		return *this;
	}
	istream_type &seekg(off_type off, ios_base::seekdir dir)
	{
		this->clear(this->rdstate() & ~ios_base::eofbit);
		if (!this->fail() && this->rdbuf()->pubseekoff(off, dir, ios_base::in) == pos_type(off_type(-1)))
			this->setstate(ios_base::failbit);
		return *this;
	}

	istream_type &operator>>(istream_type &(*pf)(istream_type &)) { return pf(*this); }
	istream_type &operator>>(ios_type &(*pf)(ios_type &))
	{
		pf(*this);
		return *this;
	}
	istream_type &operator>>(ios_base &(*pf)(ios_base &))
	{
		pf(*this);
		return *this;
	}
	istream_type &operator>>(bool &v)
	{
		long long t = 0;
		if (parseInteger(t))
			v = t != 0;
		return *this;
	}
	istream_type &operator>>(short &v) { return integral(v); }
	istream_type &operator>>(unsigned short &v) { return integral(v); }
	istream_type &operator>>(int &v) { return integral(v); }
	istream_type &operator>>(unsigned int &v) { return integral(v); }
	istream_type &operator>>(long &v) { return integral(v); }
	istream_type &operator>>(unsigned long &v) { return integral(v); }
	istream_type &operator>>(long long &v) { return integral(v); }
	istream_type &operator>>(unsigned long long &v) { return integral(v); }
	istream_type &operator>>(float &v)
	{
		const bool wasGood = this->good();
		double t = 0;
		if (parseDouble(t))
			v = static_cast<float>(t);
		else if (wasGood && attempted_)
			v = 0;
		return *this;
	}
	istream_type &operator>>(double &v)
	{
		const bool wasGood = this->good();
		double t = 0;
		if (parseDouble(t))
			v = t;
		else if (wasGood && attempted_)
			v = 0;
		return *this;
	}
	istream_type &operator>>(long double &v)
	{
		const bool wasGood = this->good();
		double t = 0;
		if (parseDouble(t))
			v = t;
		else if (wasGood && attempted_)
			v = 0;
		return *this;
	}
	istream_type &operator>>(streambuf_type *sb)
	{
		gcount_ = 0;
		for (;;)
		{
			const int_type c = this->rdbuf()->sbumpc();
			if (Traits::eq_int_type(c, Traits::eof()))
				break;
			if (Traits::eq_int_type(sb->sputc(Traits::to_char_type(c)), Traits::eof()))
				break;
			++gcount_;
		}
		return *this;
	}

	// Skips leading white space (when skipws is set); false if nothing can be read.
	bool begin()
	{
		gcount_ = 0;
		if (!this->good())
		{
			this->setstate(ios_base::failbit);
			return false;
		}
		if (this->flags() & ios_base::skipws)
		{
			for (;;)
			{
				const int_type c = this->rdbuf()->sgetc();
				if (Traits::eq_int_type(c, Traits::eof()))
				{
					this->setstate(ios_base::eofbit | ios_base::failbit);
					return false;
				}
				const char ch = Traits::to_char_type(c);
				if (!(ch == ' ' || (ch >= '\t' && ch <= '\r')))
					break;
				this->rdbuf()->sbumpc();
			}
		}
		return true;
	}

private:
	template <typename T>
	istream_type &integral(T &out)
	{
		const bool wasGood = this->good();
		long long v = 0;
		if (numeric_limits<T>::is_signed)
		{
			if (parseInteger(v))
				out = static_cast<T>(v);
			else if (wasGood && attempted_)
				out = 0;
		}
		else
		{
			unsigned long long u = 0;
			if (parseUnsigned(u))
				out = static_cast<T>(u);
			else if (wasGood && attempted_)
				out = 0;
		}
		return *this;
	}
	int digitBase()
	{
		const ios_base::fmtflags b = this->flags() & ios_base::basefield;
		return b == ios_base::hex ? 16 : (b == ios_base::oct ? 8 : (b == ios_base::dec ? 10 : 0));
	}
	// Collects the characters of one token that strto* will accept.
	bool collect(char *buf, int cap, bool floating)
	{
		int n = 0;
		bool any = false, dot = false, exp = false, expDigits = false;
		for (;;)
		{
			const int_type c = this->rdbuf()->sgetc();
			if (Traits::eq_int_type(c, Traits::eof()))
			{
				this->setstate(ios_base::eofbit);
				break;
			}
			const char ch = Traits::to_char_type(c);
			bool ok = false;
			if (ch >= '0' && ch <= '9')
			{
				ok = true;
				if (exp)
					expDigits = true;
				else
					any = true;
			}
			else if (ch == '+' || ch == '-')
				ok = n == 0 || (floating && exp && (buf[n - 1] == 'e' || buf[n - 1] == 'E'));
			else if (floating)
			{
				if (ch == '.' && !dot && !exp)
				{
					ok = true;
					dot = true;
				}
				else if ((ch == 'e' || ch == 'E') && any && !exp)
				{
					ok = true;
					exp = true;
				}
			}
			else if (digitBase() != 10 && digitBase() != 8)
				ok = ((ch == 'x' || ch == 'X') && n > 0) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
			if (!ok || n >= cap - 1)
				break;
			if (!floating && ch >= 'a' && ch <= 'f')
				any = true;
			buf[n++] = ch;
			this->rdbuf()->sbumpc();
		}
		buf[n] = 0;
		if (!any || (floating && exp && !expDigits))
		{
			this->setstate(ios_base::failbit);
			return false;
		}
		return true;
	}
	bool parseInteger(long long &out)
	{
		char buf[80];
		attempted_ = false;
		if (!begin())
			return false;
		attempted_ = true;
		out = 0; // a failed extraction stores zero (C++11)
		if (!collect(buf, sizeof(buf), false))
			return false;
		char *end = 0;
		errno = 0;
		out = strtoll(buf, &end, digitBase());
		if (end == buf || errno == ERANGE)
		{
			this->setstate(ios_base::failbit);
			if (errno == ERANGE)
				out = out < 0 ? numeric_limits<long long>::min() : numeric_limits<long long>::max();
			return errno == ERANGE ? false : false;
		}
		return true;
	}
	bool parseUnsigned(unsigned long long &out)
	{
		char buf[80];
		attempted_ = false;
		if (!begin())
			return false;
		attempted_ = true;
		out = 0;
		if (!collect(buf, sizeof(buf), false))
			return false;
		char *end = 0;
		errno = 0;
		out = strtoull(buf, &end, digitBase());
		if (end == buf || errno == ERANGE)
		{
			this->setstate(ios_base::failbit);
			return false;
		}
		return true;
	}
	bool parseDouble(double &out)
	{
		char buf[80];
		attempted_ = false;
		if (!begin())
			return false;
		attempted_ = true;
		out = 0;
		if (!collect(buf, sizeof(buf), true))
			return false;
		char *end = 0;
		out = strtod(buf, &end);
		if (end == buf)
		{
			this->setstate(ios_base::failbit);
			return false;
		}
		return true;
	}

	streamsize gcount_;
	bool attempted_ = false;
};

template <typename C, typename T>
basic_istream<C, T> &ws(basic_istream<C, T> &is)
{
	for (;;)
	{
		const typename T::int_type c = is.rdbuf()->sgetc();
		if (T::eq_int_type(c, T::eof()))
		{
			is.setstate(ios_base::eofbit);
			break;
		}
		const char ch = T::to_char_type(c);
		if (!(ch == ' ' || (ch >= '\t' && ch <= '\r')))
			break;
		is.rdbuf()->sbumpc();
	}
	return is;
}

template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, char &c)
{
	if (is.begin())
	{
		const typename T::int_type r = is.rdbuf()->sbumpc();
		if (T::eq_int_type(r, T::eof()))
			is.setstate(ios_base::eofbit | ios_base::failbit);
		else
			c = T::to_char_type(r);
	}
	return is;
}
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, unsigned char &c)
{
	char t = 0;
	is >> t;
	if (!is.fail())
		c = static_cast<unsigned char>(t);
	return is;
}
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, signed char &c)
{
	char t = 0;
	is >> t;
	if (!is.fail())
		c = static_cast<signed char>(t);
	return is;
}
template <typename C, typename T>
basic_istream<C, T> &operator>>(basic_istream<C, T> &is, char *s)
{
	if (!is.begin())
		return is;
	streamsize limit = is.width() > 0 ? is.width() - 1 : numeric_limits<streamsize>::max() - 1;
	is.width(0);
	streamsize n = 0;
	while (n < limit)
	{
		const typename T::int_type c = is.rdbuf()->sgetc();
		if (T::eq_int_type(c, T::eof()))
		{
			is.setstate(ios_base::eofbit);
			break;
		}
		const char ch = T::to_char_type(c);
		if (ch == ' ' || (ch >= '\t' && ch <= '\r'))
			break;
		*s++ = ch;
		++n;
		is.rdbuf()->sbumpc();
	}
	*s = 0;
	if (n == 0)
		is.setstate(ios_base::failbit);
	return is;
}
// std::string extraction and getline: plain functions, preferred over libstdc++'s
// templates (which need the real sentry/locale members).
inline istream &operator>>(istream &is, string &str)
{
	if (!is.begin())
		return is;
	str.clear();
	streamsize limit = is.width() > 0 ? is.width() : static_cast<streamsize>(str.max_size());
	is.width(0);
	streamsize n = 0;
	while (n < limit)
	{
		const int c = is.rdbuf()->sgetc();
		if (char_traits<char>::eq_int_type(c, char_traits<char>::eof()))
		{
			is.setstate(ios_base::eofbit);
			break;
		}
		const char ch = static_cast<char>(c);
		if (ch == ' ' || (ch >= '\t' && ch <= '\r'))
			break;
		str.push_back(ch);
		++n;
		is.rdbuf()->sbumpc();
	}
	if (n == 0)
		is.setstate(ios_base::failbit);
	return is;
}
inline istream &getline(istream &is, string &str, char delim)
{
	str.clear();
	if (!is.good())
	{
		is.setstate(ios_base::failbit);
		return is;
	}
	streamsize n = 0;
	bool terminated = false;
	for (;;)
	{
		const int c = is.rdbuf()->sbumpc();
		if (char_traits<char>::eq_int_type(c, char_traits<char>::eof()))
		{
			is.setstate(ios_base::eofbit);
			break;
		}
		++n;
		if (static_cast<char>(c) == delim)
		{
			terminated = true;
			break;
		}
		str.push_back(static_cast<char>(c));
	}
	if (n == 0 && !terminated)
		is.setstate(ios_base::failbit);
	return is;
}
inline istream &getline(istream &is, string &str) { return getline(is, str, '\n'); }

template <typename CharT, typename Traits>
class basic_iostream : public basic_istream<CharT, Traits>, public basic_ostream<CharT, Traits>
{
public:
	explicit basic_iostream(basic_streambuf<CharT, Traits> *sb)
		: basic_istream<CharT, Traits>(sb), basic_ostream<CharT, Traits>(sb)
	{
	}
	virtual ~basic_iostream() {}
};

// ---------------------------------------------------------------------------
// String streams
// ---------------------------------------------------------------------------

// libstdc++'s <iosfwd> declares these in the inline namespace __cxx11.
inline namespace __cxx11
{
template <typename CharT, typename Traits, typename Alloc>
class basic_stringbuf : public basic_streambuf<CharT, Traits>
{
public:
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;
	typedef basic_string<CharT, Traits, Alloc> string_type;

	explicit basic_stringbuf(ios_base::openmode mode = ios_base::in | ios_base::out)
		: mode_(mode), gpos_(0), ppos_(0)
	{
	}
	explicit basic_stringbuf(const string_type &s, ios_base::openmode mode = ios_base::in | ios_base::out)
		: str_(s), mode_(mode), gpos_(0), ppos_((mode & (ios_base::ate | ios_base::app)) ? s.size() : 0)
	{
	}
	string_type str() const { return str_; }
	void str(const string_type &s)
	{
		str_ = s;
		gpos_ = 0;
		ppos_ = (mode_ & (ios_base::ate | ios_base::app)) ? s.size() : 0;
	}

protected:
	virtual int_type underflow()
	{
		if (!(mode_ & ios_base::in) || gpos_ >= str_.size())
			return Traits::eof();
		return Traits::to_int_type(str_[gpos_]);
	}
	virtual int_type uflow()
	{
		if (!(mode_ & ios_base::in) || gpos_ >= str_.size())
			return Traits::eof();
		return Traits::to_int_type(str_[gpos_++]);
	}
	virtual streamsize showmanyc()
	{
		return (mode_ & ios_base::in) && gpos_ < str_.size() ? static_cast<streamsize>(str_.size() - gpos_) : 0;
	}
	virtual streamsize xsgetn(CharT *s, streamsize n)
	{
		if (!(mode_ & ios_base::in) || gpos_ >= str_.size())
			return 0;
		size_t avail = str_.size() - gpos_;
		size_t count = static_cast<size_t>(n) < avail ? static_cast<size_t>(n) : avail;
		Traits::copy(s, str_.data() + gpos_, count);
		gpos_ += count;
		return static_cast<streamsize>(count);
	}
	virtual int_type pbackfail(int_type c = Traits::eof())
	{
		if (!(mode_ & ios_base::in) || gpos_ == 0)
			return Traits::eof();
		if (!Traits::eq_int_type(c, Traits::eof()) && !Traits::eq(Traits::to_char_type(c), str_[gpos_ - 1]))
		{
			if (!(mode_ & ios_base::out))
				return Traits::eof();
			str_[gpos_ - 1] = Traits::to_char_type(c);
		}
		--gpos_;
		return Traits::to_int_type(str_[gpos_]);
	}
	virtual int_type overflow(int_type c = Traits::eof())
	{
		if (!(mode_ & ios_base::out))
			return Traits::eof();
		if (Traits::eq_int_type(c, Traits::eof()))
			return Traits::not_eof(c);
		put(Traits::to_char_type(c));
		return c;
	}
	virtual streamsize xsputn(const CharT *s, streamsize n)
	{
		if (!(mode_ & ios_base::out))
			return 0;
		if (mode_ & ios_base::app)
			ppos_ = str_.size();
		if (ppos_ > str_.size())
			ppos_ = str_.size();
		const size_t count = static_cast<size_t>(n);
		const size_t overlap = str_.size() - ppos_ < count ? str_.size() - ppos_ : count;
		if (overlap != 0)
			str_.replace(ppos_, overlap, s, overlap);
		if (count > overlap)
			str_.append(s + overlap, count - overlap);
		ppos_ += count;
		return n;
	}
	virtual pos_type seekoff(off_type off, ios_base::seekdir dir, ios_base::openmode which = ios_base::in | ios_base::out)
	{
		const bool wantIn = (which & ios_base::in) != 0 && (mode_ & ios_base::in);
		const bool wantOut = (which & ios_base::out) != 0 && (mode_ & ios_base::out);
		if (!wantIn && !wantOut)
			return pos_type(off_type(-1));
		const off_type base = dir == ios_base::beg ? 0
		                    : dir == ios_base::end ? static_cast<off_type>(str_.size())
		                                           : static_cast<off_type>(wantOut && !wantIn ? ppos_ : gpos_);
		const off_type target = base + off;
		if (target < 0 || static_cast<size_t>(target) > str_.size())
			return pos_type(off_type(-1));
		if (wantIn)
			gpos_ = static_cast<size_t>(target);
		if (wantOut)
			ppos_ = static_cast<size_t>(target);
		return pos_type(target);
	}
	virtual pos_type seekpos(pos_type pos, ios_base::openmode which = ios_base::in | ios_base::out)
	{
		return seekoff(off_type(pos), ios_base::beg, which);
	}

private:
	void put(CharT c) { xsputn(&c, 1); }

	string_type str_;
	ios_base::openmode mode_;
	size_t gpos_;
	size_t ppos_;
};

template <typename CharT, typename Traits, typename Alloc>
class basic_istringstream : public basic_istream<CharT, Traits>
{
public:
	typedef basic_string<CharT, Traits, Alloc> string_type;
	explicit basic_istringstream(ios_base::openmode mode = ios_base::in)
		: basic_istream<CharT, Traits>(0), buf_(mode | ios_base::in)
	{
		this->init(&buf_);
	}
	explicit basic_istringstream(const string_type &s, ios_base::openmode mode = ios_base::in)
		: basic_istream<CharT, Traits>(0), buf_(s, mode | ios_base::in)
	{
		this->init(&buf_);
	}
	basic_stringbuf<CharT, Traits, Alloc> *rdbuf() const { return const_cast<basic_stringbuf<CharT, Traits, Alloc> *>(&buf_); }
	string_type str() const { return buf_.str(); }
	void str(const string_type &s) { buf_.str(s); }

private:
	basic_stringbuf<CharT, Traits, Alloc> buf_;
};

template <typename CharT, typename Traits, typename Alloc>
class basic_ostringstream : public basic_ostream<CharT, Traits>
{
public:
	typedef basic_string<CharT, Traits, Alloc> string_type;
	explicit basic_ostringstream(ios_base::openmode mode = ios_base::out)
		: basic_ostream<CharT, Traits>(0), buf_(mode | ios_base::out)
	{
		this->init(&buf_);
	}
	explicit basic_ostringstream(const string_type &s, ios_base::openmode mode = ios_base::out)
		: basic_ostream<CharT, Traits>(0), buf_(s, mode | ios_base::out)
	{
		this->init(&buf_);
	}
	basic_stringbuf<CharT, Traits, Alloc> *rdbuf() const { return const_cast<basic_stringbuf<CharT, Traits, Alloc> *>(&buf_); }
	string_type str() const { return buf_.str(); }
	void str(const string_type &s) { buf_.str(s); }

private:
	basic_stringbuf<CharT, Traits, Alloc> buf_;
};

template <typename CharT, typename Traits, typename Alloc>
class basic_stringstream : public basic_iostream<CharT, Traits>
{
public:
	typedef basic_string<CharT, Traits, Alloc> string_type;
	explicit basic_stringstream(ios_base::openmode mode = ios_base::in | ios_base::out)
		: basic_iostream<CharT, Traits>(0), buf_(mode)
	{
		this->init(&buf_);
	}
	explicit basic_stringstream(const string_type &s, ios_base::openmode mode = ios_base::in | ios_base::out)
		: basic_iostream<CharT, Traits>(0), buf_(s, mode)
	{
		this->init(&buf_);
	}
	basic_stringbuf<CharT, Traits, Alloc> *rdbuf() const { return const_cast<basic_stringbuf<CharT, Traits, Alloc> *>(&buf_); }
	string_type str() const { return buf_.str(); }
	void str(const string_type &s) { buf_.str(s); }

private:
	basic_stringbuf<CharT, Traits, Alloc> buf_;
};

} // namespace __cxx11

// ---------------------------------------------------------------------------
// File streams (stdio underneath)
// ---------------------------------------------------------------------------

template <typename CharT, typename Traits>
class basic_filebuf : public basic_streambuf<CharT, Traits>
{
public:
	typedef typename Traits::int_type int_type;
	typedef typename Traits::pos_type pos_type;
	typedef typename Traits::off_type off_type;

	basic_filebuf() : file_(0), lastWrite_(false), have_(0), at_(0) {}
	virtual ~basic_filebuf() { close(); }

	bool is_open() const { return file_ != 0; }

	basic_filebuf *open(const char *name, ios_base::openmode mode)
	{
		if (file_ != 0)
			return 0;
		const unsigned m = mode & ~static_cast<unsigned>(ios_base::ate | ios_base::binary);
		const char *fm = 0;
		const bool bin = (mode & ios_base::binary) != 0;
		if (m == ios_base::out || m == (ios_base::out | ios_base::trunc))
			fm = bin ? "wb" : "w";
		else if (m == (ios_base::out | ios_base::app) || m == ios_base::app)
			fm = bin ? "ab" : "a";
		else if (m == ios_base::in)
			fm = bin ? "rb" : "r";
		else if (m == (ios_base::in | ios_base::out))
			fm = bin ? "r+b" : "r+";
		else if (m == (ios_base::in | ios_base::out | ios_base::trunc))
			fm = bin ? "w+b" : "w+";
		else if (m == (ios_base::in | ios_base::out | ios_base::app) || m == (ios_base::in | ios_base::app))
			fm = bin ? "a+b" : "a+";
		if (fm == 0)
			return 0;
		file_ = fopen(name, fm);
		if (file_ == 0)
			return 0;
		have_ = at_ = 0;
		lastWrite_ = false;
		if (mode & ios_base::ate)
			fseek(file_, 0, SEEK_END);
		return this;
	}
	basic_filebuf *close()
	{
		if (file_ == 0)
			return 0;
		sync();
		const int r = fclose(file_);
		file_ = 0;
		have_ = at_ = 0;
		return r == 0 ? this : 0;
	}

protected:
	virtual int_type underflow()
	{
		if (file_ == 0)
			return Traits::eof();
		if (at_ < have_)
			return Traits::to_int_type(buf_[at_]);
		if (!fill())
			return Traits::eof();
		return Traits::to_int_type(buf_[at_]);
	}
	virtual int_type uflow()
	{
		const int_type c = underflow();
		if (!Traits::eq_int_type(c, Traits::eof()))
			++at_;
		return c;
	}
	virtual streamsize showmanyc() { return at_ < have_ ? static_cast<streamsize>(have_ - at_) : 0; }
	virtual streamsize xsgetn(CharT *s, streamsize n)
	{
		if (file_ == 0)
			return 0;
		streamsize done = 0;
		if (at_ < have_)
		{
			size_t chunk = have_ - at_;
			if (chunk > static_cast<size_t>(n))
				chunk = static_cast<size_t>(n);
			memcpy(s, buf_ + at_, chunk);
			at_ += chunk;
			done = static_cast<streamsize>(chunk);
		}
		if (done < n)
		{
			enterRead();
			done += static_cast<streamsize>(fread(s + done, 1, static_cast<size_t>(n - done), file_));
		}
		return done;
	}
	virtual int_type pbackfail(int_type c = Traits::eof())
	{
		if (file_ == 0 || at_ == 0)
			return Traits::eof();
		--at_;
		if (!Traits::eq_int_type(c, Traits::eof()))
			buf_[at_] = Traits::to_char_type(c);
		return Traits::to_int_type(buf_[at_]);
	}
	virtual int_type overflow(int_type c = Traits::eof())
	{
		if (file_ == 0)
			return Traits::eof();
		if (Traits::eq_int_type(c, Traits::eof()))
			return Traits::not_eof(c);
		enterWrite();
		return fputc(Traits::to_char_type(c), file_) == EOF ? Traits::eof() : c;
	}
	virtual streamsize xsputn(const CharT *s, streamsize n)
	{
		if (file_ == 0)
			return 0;
		enterWrite();
		return static_cast<streamsize>(fwrite(s, 1, static_cast<size_t>(n), file_));
	}
	virtual int sync()
	{
		if (file_ == 0)
			return 0;
		if (at_ < have_)
		{
			// Hand the unread bytes back so the file position is the stream position.
			fseek(file_, -static_cast<long>(have_ - at_), SEEK_CUR);
			have_ = at_ = 0;
		}
		return fflush(file_) == 0 ? 0 : -1;
	}
	virtual pos_type seekoff(off_type off, ios_base::seekdir dir, ios_base::openmode = ios_base::in | ios_base::out)
	{
		if (file_ == 0)
			return pos_type(off_type(-1));
		if (dir == ios_base::cur)
		{
			// tellg()/tellp(): the stdio position less what has been read ahead.
			const long here = ftell(file_);
			if (here < 0)
				return pos_type(off_type(-1));
			const off_type logical = static_cast<off_type>(here) - static_cast<off_type>(have_ - at_);
			if (off == 0)
				return pos_type(logical);
			return seekAbsolute(logical + off);
		}
		if (dir == ios_base::beg)
			return seekAbsolute(off);
		have_ = at_ = 0;
		if (fseek(file_, static_cast<long>(off), SEEK_END) != 0)
			return pos_type(off_type(-1));
		lastWrite_ = false;
		return pos_type(static_cast<off_type>(ftell(file_)));
	}
	virtual pos_type seekpos(pos_type pos, ios_base::openmode = ios_base::in | ios_base::out)
	{
		return seekAbsolute(off_type(pos));
	}

private:
	pos_type seekAbsolute(off_type target)
	{
		have_ = at_ = 0;
		if (target < 0 || fseek(file_, static_cast<long>(target), SEEK_SET) != 0)
			return pos_type(off_type(-1));
		lastWrite_ = false;
		return pos_type(target);
	}
	bool fill()
	{
		enterRead();
		const size_t n = fread(buf_, 1, sizeof(buf_), file_);
		have_ = n;
		at_ = 0;
		return n != 0;
	}
	void enterRead()
	{
		if (lastWrite_)
		{
			fflush(file_);
			fseek(file_, 0, SEEK_CUR); // stdio needs a positioning call between a write and a read
			lastWrite_ = false;
		}
	}
	void enterWrite()
	{
		if (at_ < have_)
		{
			fseek(file_, -static_cast<long>(have_ - at_), SEEK_CUR);
			have_ = at_ = 0;
		}
		else if (!lastWrite_)
		{
			fseek(file_, 0, SEEK_CUR);
			have_ = at_ = 0;
		}
		lastWrite_ = true;
	}

	FILE *file_;
	bool lastWrite_;
	size_t have_, at_;
	char buf_[512];
};

template <typename CharT, typename Traits>
class basic_ifstream : public basic_istream<CharT, Traits>
{
public:
	basic_ifstream() : basic_istream<CharT, Traits>(0) { this->init(&buf_); }
	explicit basic_ifstream(const char *name, ios_base::openmode mode = ios_base::in)
		: basic_istream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name, mode);
	}
	explicit basic_ifstream(const string &name, ios_base::openmode mode = ios_base::in)
		: basic_istream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name.c_str(), mode);
	}
	basic_filebuf<CharT, Traits> *rdbuf() const { return const_cast<basic_filebuf<CharT, Traits> *>(&buf_); }
	bool is_open() const { return buf_.is_open(); }
	void open(const char *name, ios_base::openmode mode = ios_base::in)
	{
		if (buf_.open(name, mode | ios_base::in) == 0)
			this->setstate(ios_base::failbit);
		else
			this->clear();
	}
	void open(const string &name, ios_base::openmode mode = ios_base::in) { open(name.c_str(), mode); }
	void close()
	{
		if (buf_.close() == 0)
			this->setstate(ios_base::failbit);
	}

private:
	basic_filebuf<CharT, Traits> buf_;
};

template <typename CharT, typename Traits>
class basic_ofstream : public basic_ostream<CharT, Traits>
{
public:
	basic_ofstream() : basic_ostream<CharT, Traits>(0) { this->init(&buf_); }
	explicit basic_ofstream(const char *name, ios_base::openmode mode = ios_base::out)
		: basic_ostream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name, mode);
	}
	explicit basic_ofstream(const string &name, ios_base::openmode mode = ios_base::out)
		: basic_ostream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name.c_str(), mode);
	}
	basic_filebuf<CharT, Traits> *rdbuf() const { return const_cast<basic_filebuf<CharT, Traits> *>(&buf_); }
	bool is_open() const { return buf_.is_open(); }
	void open(const char *name, ios_base::openmode mode = ios_base::out)
	{
		if (buf_.open(name, mode | ios_base::out) == 0)
			this->setstate(ios_base::failbit);
		else
			this->clear();
	}
	void open(const string &name, ios_base::openmode mode = ios_base::out) { open(name.c_str(), mode); }
	void close()
	{
		if (buf_.close() == 0)
			this->setstate(ios_base::failbit);
	}

private:
	basic_filebuf<CharT, Traits> buf_;
};

template <typename CharT, typename Traits>
class basic_fstream : public basic_iostream<CharT, Traits>
{
public:
	basic_fstream() : basic_iostream<CharT, Traits>(0) { this->init(&buf_); }
	explicit basic_fstream(const char *name, ios_base::openmode mode = ios_base::in | ios_base::out)
		: basic_iostream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name, mode);
	}
	explicit basic_fstream(const string &name, ios_base::openmode mode = ios_base::in | ios_base::out)
		: basic_iostream<CharT, Traits>(0)
	{
		this->init(&buf_);
		open(name.c_str(), mode);
	}
	basic_filebuf<CharT, Traits> *rdbuf() const { return const_cast<basic_filebuf<CharT, Traits> *>(&buf_); }
	bool is_open() const { return buf_.is_open(); }
	void open(const char *name, ios_base::openmode mode = ios_base::in | ios_base::out)
	{
		if (buf_.open(name, mode) == 0)
			this->setstate(ios_base::failbit);
		else
			this->clear();
	}
	void open(const string &name, ios_base::openmode mode = ios_base::in | ios_base::out) { open(name.c_str(), mode); }
	void close()
	{
		if (buf_.close() == 0)
			this->setstate(ios_base::failbit);
	}

private:
	basic_filebuf<CharT, Traits> buf_;
};

} // namespace std
