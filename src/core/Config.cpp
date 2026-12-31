#include "rff/Config.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "rff/Types.h"

namespace rff
{
	IniDocument IniDocument::Parse(std::string_view text)
	{
		IniDocument doc;
		std::string section;
		if (text.starts_with("\xEF\xBB\xBF")) {
			text.remove_prefix(3);  // UTF-8 BOM (Notepad): would hide a [Section] on the first line
		}
		for (auto rawLine : Split(text, '\n')) {
			auto line = Trim(rawLine);
			if (line.empty() || line.front() == ';' || line.front() == '#') {
				continue;
			}
			if (line.front() == '[') {
				const auto end = line.find(']');
				section = ToLower(Trim(line.substr(1, end == std::string_view::npos ? std::string_view::npos : end - 1)));
				continue;
			}
			const auto eq = line.find('=');
			if (eq == std::string_view::npos) {
				continue;
			}
			auto key = ToLower(Trim(line.substr(0, eq)));
			auto value = Trim(line.substr(eq + 1));
			// Strip trailing inline comments ("value ; comment").
			if (value.starts_with(';')) {
				value = {};  // "key = ; comment": empty, not the comment
			} else if (const auto c = value.find(" ;"); c != std::string_view::npos) {
				value = Trim(value.substr(0, c));
			}
			if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
				value = value.substr(1, value.size() - 2);
			}
			doc._sections[section][std::move(key)] = std::string(value);
		}
		return doc;
	}

	IniDocument IniDocument::LoadFile(const std::string& path, bool* found)
	{
		std::ifstream f(path, std::ios::binary);
		if (found) {
			*found = f.is_open();
		}
		if (!f) {
			return {};
		}
		std::stringstream ss;
		ss << f.rdbuf();
		return Parse(ss.str());
	}

	const std::string* IniDocument::Find(std::string_view section, std::string_view key) const
	{
		const auto s = _sections.find(ToLower(section));
		if (s == _sections.end()) {
			return nullptr;
		}
		const auto k = s->second.find(ToLower(key));
		return k == s->second.end() ? nullptr : &k->second;
	}

	std::string IniDocument::GetString(std::string_view section, std::string_view key, std::string def) const
	{
		const auto* v = Find(section, key);
		return v ? *v : std::move(def);
	}

	std::int64_t IniDocument::GetInt(std::string_view section, std::string_view key, std::int64_t def) const
	{
		const auto* v = Find(section, key);
		if (!v) {
			return def;
		}
		if (auto p = ParseInt(*v)) {
			return *p;
		}
		log::warn("Config: [{}] {} = '{}' is not an integer, using {}", section, key, *v, def);
		return def;
	}

	double IniDocument::GetFloat(std::string_view section, std::string_view key, double def) const
	{
		const auto* v = Find(section, key);
		if (!v) {
			return def;
		}
		if (auto p = ParseFloat(*v)) {
			return *p;
		}
		log::warn("Config: [{}] {} = '{}' is not a number, using {}", section, key, *v, def);
		return def;
	}

	bool IniDocument::GetBool(std::string_view section, std::string_view key, bool def) const
	{
		const auto* v = Find(section, key);
		if (!v) {
			return def;
		}
		const auto s = ToLower(*v);
		if (s == "1" || s == "true" || s == "yes" || s == "on") {
			return true;
		}
		if (s == "0" || s == "false" || s == "no" || s == "off") {
			return false;
		}
		if (!s.empty()) {
			log::warn("Config: [{}] {} = '{}' is not true or false, using {}", section, key, *v, def);
		}
		return def;
	}

	namespace
	{
		// A typo in a mode ("Enfroce") would otherwise silently mean the default.
		void CheckChoice(std::string_view key, const std::string& value, std::initializer_list<std::string_view> choices, std::string_view used)
		{
			for (const auto c : choices) {
				if (IEquals(value, c)) {
					return;
				}
			}
			std::string list;
			for (const auto c : choices) {
				list += std::string(list.empty() ? "" : ", ") + std::string(c);
			}
			log::warn("Config: [Stabilization] {} = '{}' is not one of {}; using {}", key, value, list, used);
		}

		template <class T>
		T Clamped(std::int64_t v, std::int64_t lo, std::int64_t hi)
		{
			return static_cast<T>(std::clamp(v, lo, hi));
		}
	}

	Config Config::FromIni(const IniDocument& ini)
	{
		Config c;
		c.general.logLevel = log::ParseLevel(ini.GetString("General", "sLogLevel", "info"));
		c.general.enableProfiling = ini.GetBool("General", "bEnableProfiling", c.general.enableProfiling);
		c.general.selfTestOnLoad = ini.GetBool("General", "bSelfTestOnLoad", c.general.selfTestOnLoad);

		auto& e = c.eventBus;
		e.queueCapacity = Clamped<std::uint32_t>(ini.GetInt("EventBus", "iQueueCapacity", e.queueCapacity), 256, 1 << 20);
		e.backlogCapacity = Clamped<std::uint32_t>(ini.GetInt("EventBus", "iBacklogCapacity", e.backlogCapacity), 256, 1 << 20);
		e.maxDeliveriesPerPump = Clamped<std::uint32_t>(ini.GetInt("EventBus", "iMaxDeliveriesPerPump", e.maxDeliveriesPerPump), 8, 65536);
		e.dispatchIntervalMs = Clamped<std::uint32_t>(ini.GetInt("EventBus", "iDispatchIntervalMs", e.dispatchIntervalMs), 1, 100);
		e.auxSlots = Clamped<std::uint32_t>(ini.GetInt("EventBus", "iAuxSlots", e.auxSlots), 64, 65535);
		e.coalesce = ini.GetBool("EventBus", "bCoalesce", e.coalesce);

		auto& t = c.tasks;
		t.workerThreads = Clamped<std::int32_t>(ini.GetInt("Tasks", "iWorkerThreads", t.workerThreads), 0, 32);
		t.resultTtlSeconds = Clamped<std::uint32_t>(ini.GetInt("Tasks", "iResultTtlSeconds", t.resultTtlSeconds), 5, 3600);
		t.maxResultSets = Clamped<std::uint32_t>(ini.GetInt("Tasks", "iMaxResultSets", t.maxResultSets), 64, 65535);

		auto& s = c.safety;
		s.subscriberRate = static_cast<float>(std::max(1.0, ini.GetFloat("Safety", "fSubscriberRate", s.subscriberRate)));
		s.subscriberBurst = static_cast<float>(std::max<double>(s.subscriberRate, ini.GetFloat("Safety", "fSubscriberBurst", s.subscriberBurst)));
		s.elevatedLatencyMs = Clamped<std::uint32_t>(ini.GetInt("Safety", "iElevatedLatencyMs", s.elevatedLatencyMs), 1, 10000);
		s.criticalLatencyMs = Clamped<std::uint32_t>(ini.GetInt("Safety", "iCriticalLatencyMs", s.criticalLatencyMs), s.elevatedLatencyMs + 1, 60000);
		s.quarantineAfterFailures = Clamped<std::uint32_t>(ini.GetInt("Safety", "iQuarantineAfterFailures", s.quarantineAfterFailures), 1, 100000);
		s.slowHandlerMs = Clamped<std::uint32_t>(ini.GetInt("Safety", "iSlowHandlerMs", s.slowHandlerMs), 1, 60000);

		auto& ind = c.indicator;
		ind.enabled = ini.GetBool("Indicator", "bEnabled", ind.enabled);
		ind.position = ini.GetString("Indicator", "sPosition", ind.position);
		if (!IEquals(ind.position, "TopRight") && !IEquals(ind.position, "TopLeft") && !IEquals(ind.position, "BottomRight") &&
			!IEquals(ind.position, "BottomLeft")) {
			log::warn("Config: [Indicator] sPosition = '{}' is not TopRight/TopLeft/BottomRight/BottomLeft, using TopRight", ind.position);
			ind.position = "TopRight";
		}
		ind.marginX = Clamped<std::int32_t>(ini.GetInt("Indicator", "iMarginX", ind.marginX), 0, 2000);
		ind.marginY = Clamped<std::int32_t>(ini.GetInt("Indicator", "iMarginY", ind.marginY), 0, 2000);
		ind.fontSize = Clamped<std::int32_t>(ini.GetInt("Indicator", "iFontSize", ind.fontSize), 6, 72);
		ind.font = ini.GetString("Indicator", "sFont", ind.font);
		ind.embedFonts = ini.GetBool("Indicator", "bEmbedFonts", ind.embedFonts);
		ind.opacity = static_cast<float>(std::clamp(ini.GetFloat("Indicator", "fOpacity", ind.opacity), 0.05, 1.0));
		ind.colorOk = Clamped<std::uint32_t>(ini.GetInt("Indicator", "iColorOk", ind.colorOk), 0, 0xFFFFFF);
		ind.colorWarn = Clamped<std::uint32_t>(ini.GetInt("Indicator", "iColorWarn", ind.colorWarn), 0, 0xFFFFFF);
		ind.colorError = Clamped<std::uint32_t>(ini.GetInt("Indicator", "iColorError", ind.colorError), 0, 0xFFFFFF);
		ind.updateMs = Clamped<std::uint32_t>(ini.GetInt("Indicator", "iUpdateMs", ind.updateMs), 100, 60000);
		ind.showLoad = ini.GetBool("Indicator", "bShowLoad", ind.showLoad);
		ind.showEventRate = ini.GetBool("Indicator", "bShowEventRate", ind.showEventRate);
		ind.showSelfTest = ini.GetBool("Indicator", "bShowSelfTest", ind.showSelfTest);
		ind.notifyOnLoad = ini.GetBool("Indicator", "bNotifyOnLoad", ind.notifyOnLoad);
		ind.showLastEvent = ini.GetBool("Indicator", "bShowLastEvent", ind.showLastEvent);

		auto& d = c.debug;
		d.enableEventSinks = ini.GetBool("Debug", "bEnableEventSinks", d.enableEventSinks);
		d.enablePollers = ini.GetBool("Debug", "bEnablePollers", d.enablePollers);
		d.enablePapyrusDelivery = ini.GetBool("Debug", "bEnablePapyrusDelivery", d.enablePapyrusDelivery);
		d.traceEvents = std::string(Trim(ini.GetString("Debug", "sTraceEvents", d.traceEvents)));
		d.traceMaxPerSecond = Clamped<std::uint32_t>(ini.GetInt("Debug", "iTraceMaxPerSecond", d.traceMaxPerSecond), 1, 10000);

		auto& st = c.stabilization;
		st.enableMonitor = ini.GetBool("Stabilization", "bEnablePapyrusMonitor", st.enableMonitor);
		st.elevatedSuspended = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iVMElevatedSuspended", st.elevatedSuspended), 1, 100000);
		st.criticalSuspended = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iVMCriticalSuspended", st.criticalSuspended),
			st.elevatedSuspended + 1, 1000000);
		st.useGameLimits = ini.GetBool("Stabilization", "bVMUseGameLimits", st.useGameLimits);
		st.backlogCensus = ini.GetBool("Stabilization", "bBacklogCensus", st.backlogCensus);
		st.scriptProfile = ini.GetBool("Stabilization", "bScriptProfile", st.scriptProfile);
		st.errorFloodPerSecond = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iErrorFloodPerSecond", st.errorFloodPerSecond), 1, 1000000);
		st.feedBackpressure = ini.GetBool("Stabilization", "bFeedBackpressure", st.feedBackpressure);
		st.reportIntervalSeconds = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iReportIntervalSeconds", st.reportIntervalSeconds), 0, 86400);
		if (st.reportIntervalSeconds > 0) {
			st.reportIntervalSeconds = std::max<std::uint32_t>(st.reportIntervalSeconds, 10);  // checked every 10 s; 1-9 used to mean never
		}
		st.stormDryRun = ini.GetBool("Stabilization", "bStormDryRun", st.stormDryRun);
		st.stormThreshold = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iStormThreshold", st.stormThreshold), 2, 100000);
		st.magicEffectCoalescing = std::string(Trim(ini.GetString("Stabilization", "sMagicEffectCoalescing", st.magicEffectCoalescing)));
		st.coalesceWindowMs = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iCoalesceWindowMs", st.coalesceWindowMs), 10, 2000);
		st.coalesceExcludeEffects = std::string(Trim(ini.GetString("Stabilization", "sCoalesceExcludeEffects", st.coalesceExcludeEffects)));
		st.hitCoalescing = std::string(Trim(ini.GetString("Stabilization", "sHitCoalescing", st.hitCoalescing)));
		st.hitCoalesceExcludeSources = std::string(Trim(ini.GetString("Stabilization", "sHitCoalesceExcludeSources", st.hitCoalesceExcludeSources)));
		st.animationCoalescing = std::string(Trim(ini.GetString("Stabilization", "sAnimationCoalescing", st.animationCoalescing)));
		st.animationCoalesceExcludeEvents = std::string(Trim(ini.GetString("Stabilization", "sAnimationCoalesceExcludeEvents", st.animationCoalesceExcludeEvents)));
		st.coalesceWhen = std::string(Trim(ini.GetString("Stabilization", "sCoalesceWhen", st.coalesceWhen)));
		st.ignoreErrorScripts = std::string(Trim(ini.GetString("Stabilization", "sIgnoreErrorScripts", st.ignoreErrorScripts)));
		st.backlogRelief = std::string(Trim(ini.GetString("Stabilization", "sBacklogRelief", st.backlogRelief)));
		st.reliefUpdateBudgetMs = std::clamp(static_cast<float>(ini.GetFloat("Stabilization", "fReliefUpdateBudgetMs", st.reliefUpdateBudgetMs)), 0.5f, 16.0f);
		st.reliefTaskletBudgetMs = std::clamp(static_cast<float>(ini.GetFloat("Stabilization", "fReliefTaskletBudgetMs", st.reliefTaskletBudgetMs)), 0.5f, 16.0f);
		st.reliefMaxSeconds = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iReliefMaxSeconds", st.reliefMaxSeconds), 5, 3600);
		st.runawayThrottle = std::string(Trim(ini.GetString("Stabilization", "sRunawayThrottle", st.runawayThrottle)));
		st.runawayErrorsPerSecond = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iRunawayErrorsPerSecond", st.runawayErrorsPerSecond), 1, 100000);
		st.runawaySustainSeconds = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iRunawaySustainSeconds", st.runawaySustainSeconds), 1, 60);
		st.runawayClearSeconds = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iRunawayClearSeconds", st.runawayClearSeconds), 1, 3600);
		st.runawayReflagKnown = ini.GetBool("Stabilization", "bRunawayReflagKnown", st.runawayReflagKnown);
		st.runawayRememberAcrossSessions = ini.GetBool("Stabilization", "bRunawayRememberAcrossSessions", st.runawayRememberAcrossSessions);
		st.runawayRememberDays = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iRunawayRememberDays", st.runawayRememberDays), 1, 365);
		st.writeAnalysisFile = ini.GetBool("Stabilization", "bWriteAnalysisFile", st.writeAnalysisFile);
		st.runawayTargetRate = std::clamp(static_cast<float>(ini.GetFloat("Stabilization", "fRunawayTargetRate", st.runawayTargetRate)), 0.1f, 100.0f);
		st.runawayExcludeScripts = std::string(Trim(ini.GetString("Stabilization", "sRunawayExcludeScripts", st.runawayExcludeScripts)));
		st.maxLogParsePerSecond = Clamped<std::uint32_t>(ini.GetInt("Stabilization", "iMaxLogParsePerSecond", st.maxLogParsePerSecond), 1, 100000);

		CheckChoice("sMagicEffectCoalescing", st.magicEffectCoalescing, { "Off", "DryRun", "Enforce" }, "Off");
		CheckChoice("sHitCoalescing", st.hitCoalescing, { "Off", "DryRun", "Enforce" }, "Off");
		CheckChoice("sAnimationCoalescing", st.animationCoalescing, { "Off", "DryRun", "Enforce" }, "Off");
		CheckChoice("sBacklogRelief", st.backlogRelief, { "Off", "DryRun", "Enforce", "Alternate" }, "Off");
		CheckChoice("sRunawayThrottle", st.runawayThrottle, { "Off", "DryRun", "Enforce", "Alternate" }, "Off");
		CheckChoice("sCoalesceWhen", st.coalesceWhen, { "UnderLoad", "Always" }, "UnderLoad");

		auto& r = c.rules;
		r.directory = ini.GetString("Rules", "sDirectory", r.directory);
		r.autoLoad = ini.GetBool("Rules", "bAutoLoad", r.autoLoad);
		r.enableEventTriggers = ini.GetBool("Rules", "bEnableEventTriggers", r.enableEventTriggers);
		return c;
	}

	Config Config::Load(const std::string& path)
	{
		bool found = false;
		auto ini = IniDocument::LoadFile(path, &found);
		if (!found) {
			log::info("Config: '{}' not found, using defaults", path);
		}
		return FromIni(ini);
	}
}
