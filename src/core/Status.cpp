#include "rff/Status.h"

#include <cmath>
#include <format>

#include "rff/Runtime.h"

namespace rff
{
	StatusSnapshot StatusTracker::Update(Runtime& rt, TimePoint now)
	{
		auto& prof = rt.GetProfiler();
		const auto published = prof.Total(&Profiler::TypeCounters::published);
		const auto dropped = prof.Total(&Profiler::TypeCounters::dropped);
		const bool first = _lastTime == TimePoint{};
		if (!first) {
			const float secs = std::chrono::duration<float>(now - _lastTime).count();
			if (secs > 0.0f) {
				const float inst = static_cast<float>(published - _lastPublished) / secs;
				_rate = _rate == 0.0f ? inst : _rate * 0.5f + inst * 0.5f;  // light smoothing
			}
		}
		const bool droppedRecently = !first && dropped > _lastDropped;
		_lastPublished = published;
		_lastDropped = dropped;
		_lastTime = now;

		const auto load = rt.Backpressure().Level();
		const auto test = rt.LastSelfTest();
		const bool testFailed = test.total > 0 && test.passed < test.total;
		const bool monitor = rt.GetConfig().stabilization.enableMonitor;
		const auto vm = monitor ? rt.Monitor().Stats() : VMStatsSnapshot{};
		const bool recentDump = monitor && vm.stackDumps > 0 && now - vm.lastStackDump < std::chrono::seconds(60);

		StatusSnapshot s;
		std::string state;
		if (!rt.IsReady()) {
			s.level = HealthLevel::Warn;
			state = "STARTING";
		} else if (load == LoadLevel::Critical) {
			s.level = HealthLevel::Error;
			state = "OVERLOADED";
		} else if (recentDump) {
			s.level = HealthLevel::Warn;
			state = "STACK DUMP";
		} else if (monitor && vm.errorFlood) {
			s.level = HealthLevel::Warn;
			state = "ERROR FLOOD";
		} else if (testFailed) {
			s.level = HealthLevel::Warn;
			state = "CHECK LOG";
		} else if (load == LoadLevel::Elevated || droppedRecently) {
			s.level = HealthLevel::Warn;
			state = "BUSY";
		} else {
			s.level = HealthLevel::Ok;
			state = "OK";
		}

		s.text = std::format("RFF {} | {}", kVersionString, state);
		if (_cfg.showLoad) {
			s.text += std::format(" | {}", LoadLevelName(load));
		}
		if (_cfg.showEventRate) {
			s.text += std::format(" | {} ev/s", static_cast<int>(std::lround(_rate)));
		}
		if (monitor && vm.samples > 0) {
			s.text += std::format(" | VM {}/{}", vm.running, vm.suspended);
			if (vm.stackDumps > 0) {
				s.text += std::format(" dumps {}", vm.stackDumps);
			}
			if (vm.errorsPerSecond > 0) {
				s.text += vm.errorsPerSecond >= 1000 ? std::format(" err {:.1f}k/s", vm.errorsPerSecond / 1000.0)
				                                     : std::format(" err {}/s", vm.errorsPerSecond);
			}
			if (rt.Throttle().Mode() != CoalesceMode::Off) {
				if (const auto n = rt.Throttle().ActiveCount(); n > 0) {
					// "runaway 1" (DryRun: flagged, measuring) / "throttling 1" (Enforce: limiting)
					s.text += std::format(" {} {}", rt.Throttle().Mode() == CoalesceMode::Enforce ? "throttling" : "runaway", n);
				}
			}
			if (rt.Relief().Mode() == CoalesceMode::Enforce && rt.Relief().Boosted()) {
				s.text += " +budget";  // backlog relief is giving the VM extra time
			}
		}
		if (_cfg.showLastEvent) {
			if (const auto last = rt.LastEvent(); !last.name.empty()) {
				s.text += std::format(" | last {}", last.name);
			}
		}
		if (_cfg.showSelfTest && test.total > 0) {
			s.text += std::format(" | test {}/{}", test.passed, test.total);
		}
		s.color = s.level == HealthLevel::Ok ? _cfg.colorOk : (s.level == HealthLevel::Warn ? _cfg.colorWarn : _cfg.colorError);
		return s;
	}
}
