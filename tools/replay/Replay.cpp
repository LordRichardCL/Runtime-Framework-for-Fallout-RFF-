// rff_replay: run RFF's stabilization detectors over an archived Papyrus.0.log.
//
// The game feeds PapyrusMonitor and RunawayThrottle from the VM's log events in
// real time. This tool feeds the same components, configured from the same INI,
// from a Papyrus.0.log, with the log's own timestamps. It answers "what would
// this RFF version (or these settings) have done in that session" without
// launching the game, and is how new detectors are checked against real data.
//
//   rff_replay Papyrus.0.log [--ini RuntimeFramework.ini] [--throttle DryRun|Enforce|Alternate]
//              [--rate N] [--known RuntimeFramework_Known.json] [--json out.json] [--quiet]
//
// Limits: the Papyrus log has no VM stack counts and no hit / magic-effect
// deliveries, so load levels stay Normal, storms are not replayed, and the
// throttle's "hits" and "held back" counts stay 0. Flags, episodes, errors
// while flagged and near misses are replayed exactly as the game computes them.

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "rff/Analysis.h"
#include "rff/Config.h"
#include "rff/Log.h"
#include "rff/PapyrusLog.h"
#include "rff/PapyrusMonitor.h"
#include "rff/Runtime.h"
#include "rff/RunawayThrottle.h"

using namespace rff;

namespace
{
	std::string g_now = "--:--:--";

	std::string Hms(std::int64_t s)
	{
		s %= 86400;
		return std::format("{:02}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
	}

	int Usage()
	{
		std::fputs(
			"usage: rff_replay Papyrus.0.log [--ini RuntimeFramework.ini] [--throttle DryRun|Enforce|Alternate]\n"
			"                  [--rate N] [--known RuntimeFramework_Known.json] [--json out.json] [--quiet]\n",
			stderr);
		return 2;
	}

	// Per handler script: errors per second, for the burst table.
	struct HandlerSeries
	{
		GatedEvent event{ GatedEvent::Hit };
		std::map<std::int64_t, std::uint32_t> perSecond;
	};
}

int main(int argc, char** argv)
{
	if (argc < 2) {
		return Usage();
	}
	std::string logPath, iniPath, jsonPath, knownPath, throttleMode;
	int rate = -1;
	bool quiet = false;
	logPath = argv[1];
	for (int i = 2; i < argc; ++i) {
		const std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
		if (a == "--ini") iniPath = next();
		else if (a == "--json") jsonPath = next();
		else if (a == "--known") knownPath = next();
		else if (a == "--throttle") throttleMode = next();
		else if (a == "--rate") rate = std::atoi(next().c_str());
		else if (a == "--quiet") quiet = true;
		else return Usage();
	}

	Config cfg;
	if (!iniPath.empty()) {
		const auto text = ReadTextFile(iniPath);
		if (!text) {
			std::fprintf(stderr, "cannot read %s\n", iniPath.c_str());
			return 1;
		}
		cfg = Config::FromIni(IniDocument::Parse(*text));
	}
	auto& st = cfg.stabilization;
	st.enableMonitor = true;
	if (!throttleMode.empty()) {
		st.runawayThrottle = throttleMode;
	} else if (iniPath.empty() || IEquals(Trim(st.runawayThrottle), "Off")) {
		st.runawayThrottle = "DryRun";  // the point of replaying is to see what it would do
	}
	if (rate > 0) {
		st.runawayErrorsPerSecond = static_cast<std::uint32_t>(rate);
	}

	log::SetSink([quiet](log::Level level, std::string_view msg) {
		if (quiet && level < log::Level::Warn) {
			return;
		}
		std::printf("[%s] %.*s\n", g_now.c_str(), static_cast<int>(msg.size()), msg.data());
	});

	PapyrusMonitor monitor(MonitorConfigFrom(st));
	RunawayThrottle throttle(ThrottleConfigFrom(st));
	if (!knownPath.empty()) {
		if (const auto text = ReadTextFile(knownPath)) {
			throttle.Remember(KnownRunawaysFromJson(*text, UnixNow(), 3650));
		}
	}

	std::ifstream in(logPath, std::ios::binary);
	if (!in) {
		std::fprintf(stderr, "cannot read %s\n", logPath.c_str());
		return 1;
	}
	std::printf("rff_replay %s: %s | throttle %s, flag at avg %u errors/s over %u s\n\n", kVersionString, logPath.c_str(),
		st.runawayThrottle.c_str(), st.runawayErrorsPerSecond, st.runawaySustainSeconds);

	PapyrusLogReader reader(in);
	PapyrusLogMessage m;
	const auto base = Clock::now();
	std::int64_t first = -1, last = -1;
	std::uint64_t messages = 0;
	std::map<std::string, HandlerSeries> handlers;
	while (reader.Next(m)) {
		if (first < 0) {
			first = m.secondsSinceEpoch;
		}
		if (m.secondsSinceEpoch < last) {
			continue;  // clock went back (a new log appended): keep time monotonic
		}
		const auto t = base + std::chrono::seconds(m.secondsSinceEpoch - first) + std::chrono::milliseconds(std::min<std::uint32_t>(m.indexInSecond, 999));
		if (m.secondsSinceEpoch != last) {
			// The game closes seconds on its 10 s maintenance tick and on each hit,
			// even when the log is quiet: tick through the gap like it would.
			if (last >= 0) {
				const auto gap = m.secondsSinceEpoch - last;
				const auto step = gap > 600 ? gap / 60 : 1;  // long idle: coarser, still in order
				for (auto s = last + step; s < m.secondsSinceEpoch; s += step) {
					g_now = Hms(s);
					const auto at = base + std::chrono::seconds(s - first);
					monitor.Tick(at);
					throttle.Tick(at);
				}
			}
			g_now = Hms(m.secondsSinceEpoch);
			monitor.Tick(t);
			throttle.Tick(t);
			last = m.secondsSinceEpoch;
		}
		++messages;
		monitor.OnLog(m.severity, m.text, t);
		if (m.severity == LogSeverity::Error || m.severity == LogSeverity::Fatal) {
			std::string script;
			GatedEvent ev{};
			if (RunawayThrottle::FindHandler(PapyrusMonitor::ParseStackFrames(m.text), script, ev)) {
				throttle.OnHandlerError(script, ev, t);
				auto& h = handlers[ToLower(script)];
				h.event = ev;
				++h.perSecond[m.secondsSinceEpoch];
			}
		}
	}
	if (last >= 0) {
		const auto end = base + std::chrono::seconds(last - first + 61);
		monitor.Tick(end);
		throttle.Tick(end);
	}

	std::printf("\n== %llu messages, %s to %s\n\n", static_cast<unsigned long long>(messages), first >= 0 ? Hms(first).c_str() : "-",
		last >= 0 ? Hms(last).c_str() : "-");
	std::fputs(monitor.Report(15).c_str(), stdout);
	std::fputs("\n", stdout);
	std::fputs(throttle.Report().c_str(), stdout);

	// Bursts per handler script: runs of seconds with errors, gaps of up to 3 s joined.
	std::fputs("\n== Handler error bursts (gaps of 3 s or less joined; 20+ errors shown)\n", stdout);
	for (const auto& [script, h] : handlers) {
		std::uint64_t total = 0;
		for (const auto& [_, n] : h.perSecond) {
			total += n;
		}
		std::printf("%s (%s): %llu errors in %zu seconds\n", script.c_str(), std::string(GatedEventName(h.event)).c_str(),
			static_cast<unsigned long long>(total), h.perSecond.size());
		auto it = h.perSecond.begin();
		while (it != h.perSecond.end()) {
			const auto start = it->first;
			auto stop = start;
			std::uint64_t n = 0;
			std::uint32_t peak = 0, busy = 0;
			while (it != h.perSecond.end() && it->first - stop <= 3) {
				stop = it->first;
				n += it->second;
				peak = std::max(peak, it->second);
				++busy;
				++it;
			}
			if (n >= 20) {
				std::printf("  %s  %3lld s  %6llu errors  busy %2u s  peak %u/s\n", Hms(start).c_str(), static_cast<long long>(stop - start + 1),
					static_cast<unsigned long long>(n), busy, peak);
			}
		}
	}

	if (!jsonPath.empty()) {
		AnalysisSources src;
		src.origin = "replay";
		src.monitor = &monitor;
		src.throttle = &throttle;
		src.nowUnix = UnixNow();
		if (!WriteTextFileAtomic(jsonPath, json::Write(BuildAnalysis(src), 2) + "\n")) {
			std::fprintf(stderr, "cannot write %s\n", jsonPath.c_str());
			return 1;
		}
		std::printf("\nanalysis written to %s\n", jsonPath.c_str());
	}
	return 0;
}
