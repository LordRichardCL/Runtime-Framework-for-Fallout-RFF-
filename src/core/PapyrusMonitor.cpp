#include "rff/PapyrusMonitor.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace rff
{
	namespace
	{
		bool IsIdentChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':'; }

		std::string_view FirstLine(std::string_view s)
		{
			const auto nl = s.find_first_of("\r\n");
			return Trim(nl == std::string_view::npos ? s : s.substr(0, nl));
		}

		bool ContainsI(std::string_view hay, std::string_view needle)
		{
			if (needle.size() > hay.size()) {
				return false;
			}
			for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
				if (IEquals(hay.substr(i, needle.size()), needle)) {
					return true;
				}
			}
			return false;
		}

		// After a stack-dump warning the VM logs the dumped stacks as further
		// messages; attribute frames seen within this window to the dump.
		constexpr auto kDumpWindow = std::chrono::seconds(2);
	}

	bool PapyrusMonitor::IsStackDumpMessage(std::string_view message) noexcept
	{
		// "Suspended stack count is over our warning threshold, dumping stacks:"
		return ContainsI(message, "dumping stacks") || ContainsI(message, "over our warning threshold");
	}

	std::vector<std::pair<std::string, std::string>> PapyrusMonitor::ParseStackFrames(std::string_view msg)
	{
		// Papyrus frames look like:
		//   [Alias Foo on quest Bar (0F00ABCD)].MyMod:MyScript.OnHit() - "MyScript.psc" Line 42
		//   [None].MyMod:Utility.DoThing() - ...
		//   [MyQuest (0F012345)].MyMod:QuestScript.OnTimer() - ...
		// i.e. "]." then Script(.State)?.Function "(".  Take the last two dotted
		// identifiers before "(" as script and function.
		std::vector<std::pair<std::string, std::string>> out;
		std::size_t pos = 0;
		while ((pos = msg.find("].", pos)) != std::string_view::npos) {
			std::size_t i = pos + 2;
			const std::size_t start = i;
			while (i < msg.size() && (IsIdentChar(msg[i]) || msg[i] == '.')) {
				++i;
			}
			if (i < msg.size() && msg[i] == '(' && i > start) {
				const auto chain = msg.substr(start, i - start);
				const auto lastDot = chain.rfind('.');
				if (lastDot != std::string_view::npos && lastDot > 0) {
					const auto function = chain.substr(lastDot + 1);
					auto scriptPart = chain.substr(0, lastDot);
					// Optional state: "Script.StateName" -> keep "Script" (states have no ':' and
					// scripts in namespaces do; fall back to the first segment).
					if (const auto dot = scriptPart.find('.'); dot != std::string_view::npos) {
						scriptPart = scriptPart.substr(0, dot);
					}
					if (!scriptPart.empty() && !function.empty()) {
						out.emplace_back(std::string(scriptPart), std::string(function));
					}
				}
			}
			pos = i;
		}
		return out;
	}

	ScriptIssue& PapyrusMonitor::Issue(const std::string& script)
	{
		auto [it, inserted] = _scripts.try_emplace(ToLower(script));
		if (inserted) {
			it->second.script = script;
		}
		return it->second;
	}

	void PapyrusMonitor::EvictIfNeeded()
	{
		if (_scripts.size() <= _cfg.maxTrackedScripts) {
			return;
		}
		// Drop the least recently seen quarter.
		std::vector<std::pair<TimePoint, std::string>> order;
		for (const auto& [k, v] : _scripts) {
			order.emplace_back(v.lastSeen, k);
		}
		std::sort(order.begin(), order.end());
		for (std::size_t i = 0; i < order.size() / 4; ++i) {
			_scripts.erase(order[i].second);
		}
	}

	void PapyrusMonitor::OnStats(std::uint32_t running, std::uint32_t suspended, std::uint32_t pendingMessages, std::uint32_t detachedObjects,
		TimePoint)
	{
		std::lock_guard lock(_mutex);
		auto& s = _stats;
		s.running = running;
		s.suspended = suspended;
		s.pendingMessages = pendingMessages;
		s.detachedObjects = detachedObjects;
		s.peakSuspended = std::max(s.peakSuspended, suspended);
		s.avgSuspended = s.samples == 0 ? static_cast<float>(suspended) : s.avgSuspended * 0.9f + static_cast<float>(suspended) * 0.1f;
		++s.samples;

		// Hysteresis like BackpressureMonitor: rise immediately on the smoothed
		// value, fall only once well below the threshold.
		const float v = s.avgSuspended;
		const auto elevated = static_cast<float>(_cfg.elevatedSuspended);
		const auto critical = static_cast<float>(_cfg.criticalSuspended);
		LoadLevel next = s.level;
		if (v >= critical) {
			next = LoadLevel::Critical;
		} else if (v >= elevated) {
			next = (s.level == LoadLevel::Critical && v > critical * 0.75f) ? LoadLevel::Critical : LoadLevel::Elevated;
		} else if (v < elevated * 0.75f) {
			next = LoadLevel::Normal;
		}
		if (next != s.level) {
			_activity = true;
		}
		s.level = next;
	}

	void PapyrusMonitor::OnLog(LogSeverity severity, std::string_view message, TimePoint now)
	{
		std::lock_guard lock(_mutex);
		if (IsStackDumpMessage(message)) {
			++_stats.stackDumps;
			_stats.lastStackDump = now;
			_inDump = true;
			_dumpUntil = now + kDumpWindow;
			_activity = true;
		} else if (_inDump && now > _dumpUntil) {
			_inDump = false;
		}

		const bool isError = severity == LogSeverity::Error || severity == LogSeverity::Fatal;
		const bool isWarning = severity == LogSeverity::Warning;
		if (isError) {
			++_stats.errors;
			_activity = true;
		} else if (isWarning) {
			++_stats.warnings;
		}

		const auto frames = ParseStackFrames(message);
		if (frames.empty()) {
			return;
		}
		// Innermost frame is the script that hit the error; during a dump every
		// frame is a stack that was suspended.
		if (_inDump) {
			for (const auto& [script, function] : frames) {
				auto& i = Issue(script);
				++i.inStackDumps;
				i.function = function;
				i.lastSeen = now;
			}
		}
		if (isError || isWarning) {
			auto& i = Issue(frames.front().first);
			(isError ? i.errors : i.warnings) += 1;
			i.function = frames.front().second;
			i.lastMessage = std::string(FirstLine(message).substr(0, 200));
			i.lastSeen = now;
		}
		EvictIfNeeded();
	}

	VMStatsSnapshot PapyrusMonitor::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	LoadLevel PapyrusMonitor::Level() const noexcept
	{
		std::lock_guard lock(_mutex);
		return _stats.level;
	}

	std::vector<ScriptIssue> PapyrusMonitor::TopScripts(std::size_t n) const
	{
		std::vector<ScriptIssue> out;
		{
			std::lock_guard lock(_mutex);
			for (const auto& [k, v] : _scripts) {
				out.push_back(v);
			}
		}
		auto score = [](const ScriptIssue& i) { return i.errors * 3 + i.inStackDumps * 2 + i.warnings; };
		std::sort(out.begin(), out.end(), [&](const ScriptIssue& a, const ScriptIssue& b) {
			return score(a) != score(b) ? score(a) > score(b) : a.script < b.script;
		});
		if (out.size() > n) {
			out.resize(n);
		}
		return out;
	}

	std::string PapyrusMonitor::Report(std::size_t topN) const
	{
		const auto s = Stats();
		std::string r = std::format("Papyrus VM: {} | stacks running {} suspended {} (avg {:.0f}, peak {}) | pending msgs {} | "
									"stack dumps {} | errors {} warnings {}\n",
			LoadLevelName(s.level), s.running, s.suspended, s.avgSuspended, s.peakSuspended, s.pendingMessages, s.stackDumps, s.errors,
			s.warnings);
		const auto top = TopScripts(topN);
		if (top.empty()) {
			r += "Papyrus VM: no script errors attributed yet\n";
		}
		for (const auto& i : top) {
			r += std::format("  {:<40} errors {:>5}  warnings {:>5}  in dumps {:>4}  last {}(): {}\n", i.script, i.errors, i.warnings,
				i.inStackDumps, i.function, i.lastMessage);
		}
		return r;
	}

	bool PapyrusMonitor::ConsumeActivity()
	{
		std::lock_guard lock(_mutex);
		return std::exchange(_activity, false);
	}

	void PapyrusMonitor::Reset()
	{
		std::lock_guard lock(_mutex);
		_stats = {};
		_scripts.clear();
		_activity = false;
		_inDump = false;
	}
}
