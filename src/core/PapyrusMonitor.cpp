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
		// The engine's message: "Suspended stack count is over our warning threshold, dumping stacks:".
		// In-game data showed a second match at only 7 suspended stacks, so require the
		// dump phrase itself rather than the threshold wording alone.
		return ContainsI(message, "dumping stack");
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

	std::string PapyrusMonitor::FirstFrameObject(std::string_view msg)
	{
		const auto end = msg.find("].");
		if (end == std::string_view::npos) {
			return {};
		}
		const auto start = msg.rfind('[', end);
		if (start == std::string_view::npos) {
			return {};
		}
		return std::string(Trim(msg.substr(start + 1, end - start - 1)).substr(0, 120));
	}

	bool PapyrusMonitor::IsIgnored(std::string_view script) const noexcept
	{
		for (const auto& pattern : _cfg.ignoredScripts) {
			std::string_view p = pattern;
			if (!p.empty() && p.back() == '*') {
				p.remove_suffix(1);
				if (script.size() >= p.size() && IEquals(script.substr(0, p.size()), p)) {
					return true;
				}
			} else if (IEquals(script, p)) {
				return true;
			}
		}
		return false;
	}

	ScriptIssue& PapyrusMonitor::Issue(const std::string& script)
	{
		auto [it, inserted] = _scripts.try_emplace(ToLower(script));
		if (inserted) {
			it->second.script = script;
			it->second.ignored = IsIgnored(script);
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
		TimePoint now)
	{
		std::lock_guard lock(_mutex);
		auto& s = _stats;
		s.running = running;
		s.suspended = suspended;
		s.pendingMessages = pendingMessages;
		s.detachedObjects = detachedObjects;
		s.peakSuspended = std::max(s.peakSuspended, suspended);
		s.avgSuspended = s.samples == 0 ? static_cast<float>(suspended) : s.avgSuspended * 0.9f + static_cast<float>(suspended) * 0.1f;
		s.peakRunning = std::max(s.peakRunning, running);
		++s.samples;

		// The game's own limits, on the raw counts like the engine. A gap between samples
		// (loading, menus) counts as one frame, not as time spent over the limit.
		const auto step = _lastSample == TimePoint{} || now <= _lastSample ? Duration::zero()
																		   : std::min<Duration>(now - _lastSample, std::chrono::milliseconds(250));
		_lastSample = std::max(_lastSample, now);
		if (running > _cfg.limitRunning || suspended > _cfg.limitSuspended) {
			_overFor += step;
			_underFor = Duration::zero();
			s.overGameLimitSeconds += std::chrono::duration<double>(step).count();
			s.longestOverGameLimitSeconds = std::max(s.longestOverGameLimitSeconds, std::chrono::duration<double>(_overFor).count());
			if (!s.overGameLimit && _overFor >= _cfg.limitEnter) {
				s.overGameLimit = true;
				++s.gameLimitEpisodes;
			}
		} else {
			_underFor += step;
			_overFor = Duration::zero();
			if (_underFor >= _cfg.limitExit) {
				s.overGameLimit = false;
			}
		}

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
		if (_cfg.useGameLimits && s.overGameLimit && next == LoadLevel::Normal) {
			next = LoadLevel::Elevated;
		}
		if (next != s.level) {
			_activity = true;
		}
		s.level = next;
	}

	bool PapyrusMonitor::OnLog(LogSeverity severity, std::string_view message, TimePoint now, std::vector<std::pair<std::string, std::string>>* framesOut)
	{
		auto frames = ParseStackFrames(message);  // before the lock: other VM threads log too
		std::lock_guard lock(_mutex);
		bool newDump = false;
		const bool isError = severity == LogSeverity::Error || severity == LogSeverity::Fatal;
		++_stats.messages;

		// Error rate in one-second windows.
		if (_rateWindow == TimePoint{}) {
			_rateWindow = now;
		} else if (now - _rateWindow >= std::chrono::seconds(1)) {
			const bool wasFlood = _stats.errorFlood;
			// Errors beyond the parse cap carry no text, so the ignored share of the
			// whole second is estimated from the share among the analysed ones.
			const bool stale = now - _rateWindow >= std::chrono::seconds(2);
			const std::uint32_t ignored = stale || _parsedErrorsThisSecond == 0 ? 0
				: static_cast<std::uint32_t>(static_cast<std::uint64_t>(_errorsThisSecond) * _ignoredErrorsThisSecond / _parsedErrorsThisSecond);
			_stats.ignoredErrorsPerSecond = ignored;
			_stats.errorsPerSecond = stale ? 0 : _errorsThisSecond - ignored;
			_stats.peakErrorsPerSecond = std::max(_stats.peakErrorsPerSecond, _stats.errorsPerSecond);
			_stats.errorFlood = _stats.errorsPerSecond >= _cfg.errorFloodPerSecond;
			if (wasFlood != _stats.errorFlood) {
				_activity = true;
			}
			_errorsThisSecond = 0;
			_parsedErrorsThisSecond = 0;
			_ignoredErrorsThisSecond = 0;
			_rateWindow = now;
		}
		if (isError) {
			++_errorsThisSecond;
		}
		if (!message.empty()) {
			++_stats.parsed;
		}

		if (IsStackDumpMessage(message)) {
			// One dump is a header line followed by one "Dumping stack N:" message per
			// suspended stack (in-game: 37 in 2 ms). Only the first starts a new dump;
			// the rest belong to it and keep the window open.
			if (!(_inDump && now <= _dumpUntil)) {
				++_stats.stackDumps;
				newDump = true;
				_stats.lastStackDump = now;
				_stats.lastDumpMessage = std::string(FirstLine(message).substr(0, 200));
				_activity = true;
			}
			_inDump = true;
			_dumpUntil = now + kDumpWindow;
		} else if (_inDump && now > _dumpUntil) {
			_inDump = false;
		}

		const bool isWarning = severity == LogSeverity::Warning;
		if (isError) {
			++_stats.errors;
			_activity = true;
		} else if (isWarning) {
			++_stats.warnings;
		}

		if (frames.empty()) {
			return newDump;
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
		if (isError) {
			++_parsedErrors;
		}
		if (isError || isWarning) {
			auto& i = Issue(frames.front().first);
			if (isError) {
				++_parsedErrorsThisSecond;
				if (i.ignored) {
					++_ignoredErrorsThisSecond;
					++_stats.ignoredErrors;
				}
			}
			(isError ? i.errors : i.warnings) += 1;
			i.function = frames.front().second;
			i.lastMessage = std::string(FirstLine(message).substr(0, 200));
			if (auto obj = FirstFrameObject(message); !obj.empty()) {
				i.lastObject = std::move(obj);
			}
			i.lastSeen = now;
		}
		EvictIfNeeded();
		if (framesOut) {
			*framesOut = std::move(frames);
		}
		return newDump;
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
		if (s.gameLimitEpisodes > 0) {
			r += std::format("Papyrus VM: over the game's own limit ({} running / {} suspended stacks) {} time(s), {:.1f} s in total, longest {:.1f} s "
							 "without a break (the game dumps stacks after 5 s) | peak {} running{}\n",
				_cfg.limitRunning, _cfg.limitSuspended, s.gameLimitEpisodes, s.overGameLimitSeconds, s.longestOverGameLimitSeconds, s.peakRunning,
				s.overGameLimit ? " | OVER IT NOW" : "");
		}
		if (s.errors > 0) {
			r += std::format("Papyrus VM: error rate {}/s now{}, peak {}/s{} | text analysed for {} of {} messages (cap per second protects the game)\n",
				s.errorsPerSecond,
				_cfg.ignoredScripts.empty() ? std::string()
											: std::format(" (+{}/s from ignored scripts, {} analysed in total)", s.ignoredErrorsPerSecond, s.ignoredErrors),
				s.peakErrorsPerSecond, s.errorFlood ? " | ERROR FLOOD: a script is stuck in an error loop" : "", s.parsed,
				s.messages);
		}
		if (!s.lastDumpMessage.empty()) {
			r += std::format("Papyrus VM: last stack dump message: \"{}\"\n", s.lastDumpMessage);
		}
		const auto top = TopScripts(topN);
		std::uint64_t parsedErrors = 0;
		{
			std::lock_guard lock(_mutex);
			parsedErrors = _parsedErrors;
		}
		if (top.empty()) {
			r += "Papyrus VM: no script errors attributed yet\n";
		}
		for (const auto& i : top) {
			const double share = parsedErrors ? 100.0 * static_cast<double>(i.errors) / static_cast<double>(parsedErrors) : 0.0;
			r += std::format("  {:<40} errors {:>7} ({:>4.1f}%)  warnings {:>5}  in dumps {:>4}  last {}(): {}{}\n", i.script, i.errors, share,
				i.warnings, i.inStackDumps, i.function, i.lastMessage, i.ignored ? "  [ignored]" : "");
			if (!i.lastObject.empty()) {
				r += std::format("      on [{}]\n", i.lastObject);
			}
		}
		return r;
	}

	void PapyrusMonitor::Tick(TimePoint now)
	{
		std::lock_guard lock(_mutex);
		if (_rateWindow != TimePoint{} && now - _rateWindow >= std::chrono::seconds(2)) {
			if (_stats.errorFlood) {
				_activity = true;
			}
			_stats.errorsPerSecond = 0;
			_stats.ignoredErrorsPerSecond = 0;
			_stats.errorFlood = false;
			_errorsThisSecond = 0;
			_parsedErrorsThisSecond = 0;
			_ignoredErrorsThisSecond = 0;
			_rateWindow = TimePoint{};
		}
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
		_rateWindow = {};
		_errorsThisSecond = 0;
		_parsedErrors = 0;
	}
}
