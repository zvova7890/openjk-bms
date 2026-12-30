#ifndef TESTLIB_H
#define TESTLIB_H

/*
 * A minimal test runner. Each TEST runs in its own forked process, so the
 * firmware's static state starts fresh every time.
 *
 *     ./test_protect [name-substring]     TEST_VERBOSE=1: the log live
 */

#include <stdio.h>
#include <string>

namespace testlib
{

typedef void (*Fn)();

struct Reg
{
	Reg(const char *name, Fn fn);
};

[[noreturn]] void fail(const char *file, int line, const std::string &what);

}

#define TEST(name) \
	static void test_##name(); \
	static testlib::Reg reg_##name(#name, test_##name); \
	static void test_##name()

#define CHECK(cond) \
	do { \
		if (!(cond)) \
			testlib::fail(__FILE__, __LINE__, #cond); \
	} while (0)

#define CHECK_EQ(a, b) \
	do { \
		auto va_ = (a); \
		auto vb_ = (b); \
		if (!(va_ == vb_)) \
			testlib::fail(__FILE__, __LINE__, std::string(#a " == " #b ": ") + std::to_string(va_) \
				+ " vs " + std::to_string(vb_)); \
	} while (0)

#endif
