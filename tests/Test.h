#pragma once
// Tiny self-contained test harness (no external dependencies).

#include <cmath>
#include <format>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace rfftest
{
	struct Case
	{
		const char* name;
		std::function<void()> fn;
	};

	inline std::vector<Case>& Registry()
	{
		static std::vector<Case> r;
		return r;
	}

	struct Registrar
	{
		Registrar(const char* name, std::function<void()> fn) { Registry().push_back({ name, std::move(fn) }); }
	};

	struct Failure
	{
		std::string message;
	};

	inline int& Checks()
	{
		static int n = 0;
		return n;
	}
}

#define RFF_CONCAT2(a, b) a##b
#define RFF_CONCAT(a, b) RFF_CONCAT2(a, b)

#define TEST_CASE(name)                                                                            \
	static void RFF_CONCAT(rff_test_fn_, __LINE__)();                                              \
	static ::rfftest::Registrar RFF_CONCAT(rff_test_reg_, __LINE__)(name, &RFF_CONCAT(rff_test_fn_, __LINE__)); \
	static void RFF_CONCAT(rff_test_fn_, __LINE__)()

#define CHECK(expr)                                                                                     \
	do {                                                                                                \
		++::rfftest::Checks();                                                                          \
		if (!(expr)) {                                                                                  \
			throw ::rfftest::Failure{ std::format("{}:{}: CHECK({}) failed", __FILE__, __LINE__, #expr) }; \
		}                                                                                               \
	} while (0)

#define CHECK_EQ(a, b)                                                                                    \
	do {                                                                                                  \
		++::rfftest::Checks();                                                                            \
		const auto _va = (a);                                                                            \
		const auto _vb = (b);                                                                            \
		if (!(_va == _vb)) {                                                                              \
			throw ::rfftest::Failure{ std::format("{}:{}: CHECK_EQ({}, {}) failed", __FILE__, __LINE__, #a, #b) }; \
		}                                                                                                 \
	} while (0)

#define CHECK_NEAR(a, b, eps) CHECK(std::fabs(static_cast<double>(a) - static_cast<double>(b)) <= (eps))
