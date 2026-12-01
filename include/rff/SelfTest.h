#pragma once
// In-game self-test. Exercises every subsystem against the live game through
// the same platform interfaces the runtime uses, and reports PASS/FAIL per check.
//
// Run from the console:  cgf "RFF:Runtime.RunSelfTest"
// Results go to RuntimeFramework.log; a one-line summary is shown on the HUD.

#include <functional>
#include <string>
#include <vector>

namespace rff
{
	class Runtime;

	struct SelfTestReport
	{
		struct Item
		{
			std::string name;
			bool ok{ false };
			std::string detail;
		};
		std::vector<Item> items;

		void Add(std::string name, bool ok, std::string detail = {});
		[[nodiscard]] std::size_t Passed() const noexcept;
		[[nodiscard]] bool AllPassed() const noexcept { return Passed() == items.size(); }
		[[nodiscard]] std::string Summary() const;  // "RFF self-test: 11/12 passed"
		[[nodiscard]] std::string Format() const;   // one line per check
	};

	// A host-specific check (e.g. "event sinks registered"). Runs on the main thread.
	struct SelfTestCheck
	{
		std::string name;
		std::function<bool(std::string& detail)> run;
	};

	// Must be called on the main thread. Synchronous checks run immediately;
	// checks that need the dispatcher/worker threads finish ~0.5 s later, after
	// which `done` is invoked on the main thread with the full report.
	void RunSelfTest(Runtime& rt, std::vector<SelfTestCheck> extra, std::function<void(const SelfTestReport&)> done);
}
