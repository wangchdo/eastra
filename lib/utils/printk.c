/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#include <eas/sys/printk.h>
#include <eas/arch.h>
#include <eas/console.h>
#include <eas/config.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* ---- low-level output --------------------------------------------------- */

static inline void emit_char(unsigned char c)
{
	if (c == '\n')
		arch_putc('\r');
	arch_putc((char)c);
}

static inline void emit_str_n(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++)
		emit_char((unsigned char)s[i]);
}

static const char g_digits_lower[] = "0123456789abcdef";
static const char g_digits_upper[] = "0123456789ABCDEF";

/* ---- numeric formatting ------------------------------------------------- */

/*
 * Format an unsigned integer into @p buf (right-aligned, least-significant
 * digit last).  Returns the number of digits written.  @p upper selects
 * uppercase hex letters.  @p base must be 8, 10 or 16.
 */
static size_t fmt_uint(char *buf, size_t bufsz, uint64_t value, unsigned int base, bool upper)
{
	const char *digits = upper ? g_digits_upper : g_digits_lower;
	size_t n = 0;

	do {
		if (n >= bufsz)
			break;
		buf[n++] = digits[value % base];
		value /= base;
	} while (value != 0);

	/* reverse in place */
	for (size_t i = 0; i < n / 2; i++) {
		char tmp = buf[i];
		buf[i] = buf[n - 1 - i];
		buf[n - 1 - i] = tmp;
	}
	return n;
}

/*
 * Emit an integer with optional width/padding/alignment.
 *
 *   width      - minimum field width (0 = none)
 *   zero_pad   - pad with '0' instead of ' ' (ignored when left-aligned)
 *   left_align - pad on the right after the number
 *   sign       - '\0' = none, otherwise emitted before the number ('-' or '+')
 */
static void emit_number(uint64_t value, unsigned int base, bool upper, int width, bool zero_pad,
			bool left_align, char sign)
{
	char buf[32];
	size_t ndigits = fmt_uint(buf, sizeof(buf), value, base, upper);

	size_t prefix_len = (sign != '\0') ? 1 : 0;
	size_t content_len = prefix_len + ndigits;

	if (left_align) {
		if (sign)
			emit_char(sign);
		emit_str_n(buf, ndigits);
		while ((int)content_len < width) {
			emit_char(' ');
			content_len++;
		}
		return;
	}

	/* right-aligned */
	if (zero_pad) {
		if (sign)
			emit_char(sign);
		while ((int)content_len < width) {
			emit_char('0');
			content_len++;
		}
		emit_str_n(buf, ndigits);
	} else {
		while ((int)content_len < width) {
			emit_char(' ');
			content_len++;
		}
		if (sign)
			emit_char(sign);
		emit_str_n(buf, ndigits);
	}
}

static void emit_pointer(const void *ptr)
{
	uintptr_t v = (uintptr_t)ptr;
	emit_char('0');
	emit_char('x');
	/* always print all hex digits of a pointer */
	for (size_t shift = sizeof(v) * 8; shift != 0; shift -= 4)
		emit_char(g_digits_lower[(v >> (shift - 4)) & 0xf]);
}

static void emit_string(const char *s, int width, bool left_align, int precision)
{
	if (s == NULL)
		s = "(null)";

	size_t len = 0;
	while (s[len] != '\0')
		len++;

	if (precision >= 0 && (size_t)precision < len)
		len = (size_t)precision;

	if (!left_align) {
		while ((int)len < width) {
			emit_char(' ');
			len++;
		}
	}
	emit_str_n(s, len);
	if (left_align) {
		while ((int)len < width) {
			emit_char(' ');
			len++;
		}
	}
}

/* ---- format spec parser ------------------------------------------------- */

/*
 * Parsed conversion specification.  Only the subset useful for a kernel
 * printk is recognised; unsupported flags fall back to sensible defaults.
 */
struct fmt_spec {
	int width;          /* minimum field width, 0 if none            */
	int precision;      /* digits after point (or max str chars), -1 */
	bool has_precision; /* explicit precision was given               */
	bool zero_pad;      /* '0' flag                                   */
	bool left_align;    /* '-' flag                                   */
	bool plus;          /* '+' flag (force sign for signed)           */
	bool space;         /* ' ' flag (space for positive signed)       */
	bool alt;           /* '#' flag (0x prefix for hex / dp for float)*/
	char length;        /* 'h','l','L','z','j', or '\0'               */
	int length2;        /* second char for 'll'/'hh' (0 if none)      */
	char conv;          /* conversion character                       */
};

static const char *parse_flags(const char *fmt, struct fmt_spec *s)
{
	for (;; fmt++) {
		switch (*fmt) {
			case '-':
				s->left_align = true;
				continue;
			case '0':
				s->zero_pad = true;
				continue;
			case '+':
				s->plus = true;
				continue;
			case ' ':
				s->space = true;
				continue;
			case '#':
				s->alt = true;
				continue;
		}
		break;
	}
	return fmt;
}

static const char *parse_width(const char *fmt, struct fmt_spec *s)
{
	int w = 0;
	while (*fmt >= '0' && *fmt <= '9') {
		w = w * 10 + (*fmt - '0');
		fmt++;
	}
	s->width = w;
	return fmt;
}

static const char *parse_length(const char *fmt, struct fmt_spec *s)
{
	switch (*fmt) {
		case 'h':
		case 'l':
		case 'L':
		case 'z':
		case 'j':
		case 't':
			s->length = *fmt++;
			if ((s->length == 'l' && *fmt == 'l') || (s->length == 'h' && *fmt == 'h'))
				s->length2 = *fmt++;
			break;
	}
	return fmt;
}

static const char *parse_precision(const char *fmt, struct fmt_spec *s)
{
	if (*fmt != '.')
		return fmt;

	fmt++;
	int p = 0;
	while (*fmt >= '0' && *fmt <= '9') {
		p = p * 10 + (*fmt - '0');
		fmt++;
	}
	s->precision = p;
	s->has_precision = true;
	return fmt;
}

static const char *parse_spec(const char *fmt, struct fmt_spec *s)
{
	s->width = 0;
	s->precision = -1;
	s->has_precision = false;
	s->zero_pad = false;
	s->left_align = false;
	s->plus = false;
	s->space = false;
	s->alt = false;
	s->length = '\0';
	s->length2 = 0;
	s->conv = '\0';

	fmt = parse_flags(fmt, s);
	fmt = parse_width(fmt, s);
	fmt = parse_precision(fmt, s);
	fmt = parse_length(fmt, s);

	s->conv = *fmt;
	if (*fmt != '\0')
		fmt++;
	return fmt;
}

/*
 * Arg-extraction helpers.  va_list may be an array type on some ABIs
 * (e.g. x86), so we cannot portably pass &args to a helper.  Instead
 * these are macros that expand inline at the call site, operating on
 * the caller's va_list directly.
 */
#define ARG_SIGNED(args, s)                                                             \
	((s)->length == 'l'   ? ((s)->length2 == 'l' ? (int64_t)va_arg(args, long long) \
						     : (int64_t)va_arg(args, long))     \
	 : (s)->length == 'z' ? (int64_t)va_arg(args, ptrdiff_t)                        \
	 : (s)->length == 'j' ? (int64_t)va_arg(args, intmax_t)                         \
	 : (s)->length == 't' ? (int64_t)va_arg(args, ptrdiff_t)                        \
			      : (int64_t)va_arg(args, int))

#define ARG_UNSIGNED(args, s)                                                                     \
	((s)->length == 'l'   ? ((s)->length2 == 'l' ? (uint64_t)va_arg(args, unsigned long long) \
						     : (uint64_t)va_arg(args, unsigned long))     \
	 : (s)->length == 'z' ? (uint64_t)va_arg(args, size_t)                                    \
	 : (s)->length == 'j' ? (uint64_t)va_arg(args, uintmax_t)                                 \
	 : (s)->length == 't' ? (uint64_t)va_arg(args, ptrdiff_t)                                 \
			      : (uint64_t)va_arg(args, unsigned int))

static void emit_hex_prefix(bool upper)
{
	emit_char('0');
	emit_char(upper ? 'X' : 'x');
}

/* The double formatter is arithmetic on the FP/SIMD registers, which
 * an image built without them (arm64 without ARM64_FP_SUPPORT) does
 * not have: it is left out there, and the float conversions fall
 * through to the verbatim default in vprintk(). */
#ifdef CONFIG_PRINTK_FLOAT

/* ---- floating-point ----------------------------------------------------- */

/*
 * Minimal, dependency-free double formatting (no libm, no heap).
 *
 * Strategy: decode the IEEE-754 bit pattern, extract the decimal
 * integer and fractional digits via double arithmetic, and render
 * into a stack buffer before applying width/alignment.  Precision is
 * capped at 18 digits (beyond which double arithmetic loses exactness
 * anyway).  Supports %f/%F, %e/%E, %g/%G.
 */

#define EAS_MAX_PREC 18

/* Build the body (significand + exponent/sign) of a non-negative
 * finite double into @p buf, returning the number of bytes written.
 * @p conv selects fixed ('f'/'F'), exponential ('e'/'E') or compact
 * ('g'/'G') style. */
static size_t fmt_double_body(char *buf, size_t bufsz, double v, char conv, int prec, bool alt)
{
	size_t len = 0;
	bool upper = (conv == 'F' || conv == 'E' || conv == 'G');

	/* Decimal exponent estimation via scaling. */
	int exp10 = 0;
	double t = v;
	if (t != 0.0) {
		if (t >= 10.0) {
			while (t >= 10.0) {
				t /= 10.0;
				exp10++;
			}
		} else if (t < 1.0) {
			while (t < 1.0) {
				t *= 10.0;
				exp10--;
			}
		}
	}

	bool use_exp;
	if (conv == 'e' || conv == 'E') {
		use_exp = true;
	} else if (conv == 'g' || conv == 'G') {
		int gp = (prec == 0) ? 1 : prec;
		use_exp = (exp10 < -4 || exp10 >= gp);
		/* %g's precision counts significant digits.  For %e style that
		 * is digits-after-point = gp-1; for %f style it is gp-1-exp10
		 * (exp10 may be negative, increasing the fractional width). */
		prec = use_exp ? gp - 1 : gp - 1 - exp10;
		if (prec < 0)
			prec = 0;
		/* %g strips trailing zeros in the fractional part (and the
		 * dangling '.') unless '#' (alt) keeps them. */
	} else {
		use_exp = false;
	}

	if (use_exp) {
		/* Normalised value lives in [1,10); lead digit then fraction. */
		int lead = (int)t;
		if (lead < 0)
			lead = 0;
		if (lead > 9)
			lead = 9;
		buf[len++] = (char)('0' + lead);
		double frac = t - lead;
		if (prec > 0 || alt) {
			if (len < bufsz)
				buf[len++] = '.';
			for (int i = 0; i < prec && len < bufsz; i++) {
				frac *= 10.0;
				int d = (int)frac;
				if (d < 0)
					d = 0;
				if (d > 9)
					d = 9;
				buf[len++] = (char)('0' + d);
				frac -= d;
			}
		}
		if (len < bufsz)
			buf[len++] = upper ? 'E' : 'e';
		if (exp10 < 0) {
			if (len < bufsz)
				buf[len++] = '-';
			exp10 = -exp10;
		} else {
			if (len < bufsz)
				buf[len++] = '+';
		}
		if (exp10 < 10 && len < bufsz)
			buf[len++] = '0';
		char eb[8];
		size_t en = fmt_uint(eb, sizeof(eb), (uint64_t)exp10, 10, false);
		for (size_t i = 0; i < en && len < bufsz; i++)
			buf[len++] = eb[i];
	} else {
		/* Fixed-point: integer part via uint64, fraction by scaling. */
		uint64_t i64 = (uint64_t)v;
		char ibuf[24];
		size_t in = fmt_uint(ibuf, sizeof(ibuf), i64, 10, false);
		for (size_t i = 0; i < in && len < bufsz; i++)
			buf[len++] = ibuf[i];
		double frac = v - (double)i64;
		if (prec > 0 || alt) {
			if (len < bufsz)
				buf[len++] = '.';
			for (int i = 0; i < prec && len < bufsz; i++) {
				frac *= 10.0;
				int d = (int)frac;
				if (d < 0)
					d = 0;
				if (d > 9)
					d = 9;
				buf[len++] = (char)('0' + d);
				frac -= d;
			}
		}
	}

	/* %g: strip trailing zeros in the fractional part (and a dangling
	 * '.') unless alt.  We find the last '.' and trim from the end
	 * only if a fractional part exists. */
	if ((conv == 'g' || conv == 'G') && !alt) {
		long dot = -1;
		for (long i = (long)len - 1; i >= 0; i--) {
			if (buf[i] == '.') {
				dot = i;
				break;
			}
			if (buf[i] < '0' || buf[i] > '9')
				break; /* hit sign/exp/non-digit: stop */
		}
		if (dot >= 0) {
			while ((long)len > dot + 1 && buf[len - 1] == '0')
				len--;
			if ((long)len == dot + 1)
				len--; /* dangling '.' */
		}
	}

	return len;
}

/*
 * Top-level float emitter honouring sign, width, padding, alignment
 * and the inf/nan special cases.
 */
static void emit_double(double v, char conv, const struct fmt_spec *s)
{
	bool negative = false;
	if (v < 0.0) {
		negative = true;
		v = -v;
	}

	/* inf / nan detection without libm (v != v is NaN). */
	bool is_nan = (v != v);
	bool is_inf = !is_nan && (v + v == v) && (v != 0.0);

	if (is_nan || is_inf) {
		const char *p;
		if (is_nan)
			p = (conv == 'F' || conv == 'E' || conv == 'G') ? "NAN" : "nan";
		else
			p = (conv == 'F' || conv == 'E' || conv == 'G') ? "INF" : "inf";
		/* Render with sign for inf. */
		char sign = negative ? '-' : (s->plus ? '+' : (s->space ? ' ' : '\0'));
		char tmp[8];
		size_t tl = 0;
		if (sign)
			tmp[tl++] = sign;
		for (size_t i = 0; p[i]; i++)
			tmp[tl++] = p[i];
		/* width/align */
		int cl = (int)tl;
		if (s->left_align) {
			for (size_t i = 0; i < tl; i++)
				emit_char((unsigned char)tmp[i]);
			while (cl < s->width) {
				emit_char(' ');
				cl++;
			}
		} else {
			while (cl < s->width) {
				emit_char(' ');
				cl++;
			}
			for (size_t i = 0; i < tl; i++)
				emit_char((unsigned char)tmp[i]);
		}
		return;
	}

	int prec = s->has_precision ? s->precision : 6;
	if (prec > EAS_MAX_PREC)
		prec = EAS_MAX_PREC;

	char sign = negative ? '-' : (s->plus ? '+' : (s->space ? ' ' : '\0'));

	char buf[64];
	size_t blen = 0;
	if (sign)
		buf[blen++] = sign;
	blen += fmt_double_body(buf + blen, sizeof(buf) - blen, v, conv, prec, s->alt);

	int content_len = (int)blen;
	if (s->left_align) {
		for (size_t i = 0; i < blen; i++)
			emit_char((unsigned char)buf[i]);
		while (content_len < s->width) {
			emit_char(' ');
			content_len++;
		}
	} else if (s->zero_pad) {
		/* emit sign first, then zeros, then body. */
		size_t idx = 0;
		if (sign) {
			emit_char((unsigned char)buf[0]);
			idx = 1;
		}
		while (content_len < s->width) {
			emit_char('0');
			content_len++;
		}
		for (; idx < blen; idx++)
			emit_char((unsigned char)buf[idx]);
	} else {
		while (content_len < s->width) {
			emit_char(' ');
			content_len++;
		}
		for (size_t i = 0; i < blen; i++)
			emit_char((unsigned char)buf[i]);
	}
}

#endif /* CONFIG_PRINTK_FLOAT */

/* ---- vprintk / printk --------------------------------------------------- */

void vprintk(const char *format, va_list args)
{
	if (format == NULL)
		return;

	while (*format != '\0') {
		if (*format != '%') {
			emit_char((unsigned char)*format++);
			continue;
		}

		/* "%%" is a literal percent. */
		if (format[1] == '%') {
			emit_char('%');
			format += 2;
			continue;
		}

		struct fmt_spec s;
		format = parse_spec(format + 1, &s);

		switch (s.conv) {
			case 'd':
			case 'i': {
				int64_t v = ARG_SIGNED(args, &s);
				char sign = '\0';
				uint64_t mag;
				if (v < 0) {
					sign = '-';
					mag = (uint64_t)(-v);
				} else {
					if (s.plus)
						sign = '+';
					else if (s.space)
						sign = ' ';
					mag = (uint64_t)v;
				}
				emit_number(mag, 10, false, s.width, s.zero_pad, s.left_align,
					    sign);
				break;
			}
			case 'u': {
				uint64_t v = ARG_UNSIGNED(args, &s);
				emit_number(v, 10, false, s.width, s.zero_pad, s.left_align, '\0');
				break;
			}
			case 'x':
			case 'X': {
				uint64_t v = ARG_UNSIGNED(args, &s);
				bool upper = (s.conv == 'X');
				if (s.alt && v != 0)
					emit_hex_prefix(upper);
				emit_number(v, 16, upper, s.width, s.zero_pad, s.left_align, '\0');
				break;
			}
			case 'o': {
				uint64_t v = ARG_UNSIGNED(args, &s);
				if (s.alt && v != 0)
					emit_char('0');
				emit_number(v, 8, false, s.width, s.zero_pad, s.left_align, '\0');
				break;
			}
			case 'p': {
				void *p = va_arg(args, void *);
				emit_pointer(p);
				break;
			}
			case 'c': {
				int c = va_arg(args, int);
				if (!s.left_align) {
					for (int i = 1; i < s.width; i++)
						emit_char(' ');
				}
				emit_char((unsigned char)c);
				if (s.left_align) {
					for (int i = 1; i < s.width; i++)
						emit_char(' ');
				}
				break;
			}
			case 's': {
				const char *str = va_arg(args, const char *);
				emit_string(str, s.width, s.left_align, s.precision);
				break;
			}
#ifdef CONFIG_PRINTK_FLOAT
			case 'f':
			case 'F':
			case 'e':
			case 'E':
			case 'g':
			case 'G': {
				/* %f/%e/%g take double (default arg promotion).  %Lf would
				 * mean long double; we treat it as double, which is exact
				 * enough for kernel diagnostics. */
				double d = va_arg(args, double);
				emit_double(d, s.conv, &s);
				break;
			}
#endif
			case '\0':
				/* trailing '%' with no conversion char */
				emit_char('%');
				return;
			default:
				/* unknown conversion: emit verbatim */
				emit_char('%');
				emit_char((unsigned char)s.conv);
				break;
		}
	}
}

void printk(const char *format, ...)
{
	va_list args;

	/* Whole-line serialization against the log drain thread's
	 * console writes (see console.h); ISR-context callers (the
	 * fault reporter) skip the mutex -- their output may
	 * interleave, which is accepted for panic paths. */
	bool locked = !arch_in_isr();

	if (locked)
		console_line_lock();
	va_start(args, format);
	vprintk(format, args);
	va_end(args);
	if (locked)
		console_line_unlock();
}
