#include "rff/Analysis.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

#include "rff/BacklogCensus.h"
#include "rff/Event.h"
#include "rff/PapyrusMonitor.h"
#include "rff/RunawayThrottle.h"
#include "rff/Safety.h"
#include "rff/ScriptProfile.h"
#include "rff/StormDetector.h"

namespace rff
{
	namespace
	{
		void FormValue(FormID id, const AnalysisSources& src, std::string_view prefix, json::Object& into)
		{
			into.emplace_back(std::string(prefix), json::Str(std::format("0x{:08X}", id)));
			std::string plugin = src.pluginOf ? src.pluginOf(id) : std::string();
			into.emplace_back(std::string(prefix) + "Plugin", plugin.empty() ? json::Value() : json::Str(std::move(plugin)));
		}

		std::string PluginKey(const AnalysisSources& src, FormID id)
		{
			if (!src.pluginOf) {
				return {};
			}
			return src.pluginOf(id);
		}

		struct PluginRollup
		{
			std::uint64_t scriptErrors{ 0 };
			std::uint64_t scriptWarnings{ 0 };
			std::uint64_t stormEvents{ 0 };
			std::uint64_t stormWouldDeliver{ 0 };
			std::vector<std::string> scripts;
		};
	}

	std::optional<FormID> FormIDInObjectText(std::string_view text) noexcept
	{
		const auto close = text.rfind(')');
		const auto open = text.rfind('(', close);
		if (close == std::string_view::npos || open == std::string_view::npos || close - open != 9) {
			return std::nullopt;
		}
		FormID id{};
		const auto* b = text.data() + open + 1;
		const auto [p, ec] = std::from_chars(b, b + 8, id, 16);
		if (ec != std::errc{} || p != b + 8) {
			return std::nullopt;
		}
		return id;
	}

	json::Value BuildAnalysis(const AnalysisSources& src)
	{
		json::Object root;
		root.emplace_back("schema", json::Num(kAnalysisSchema));
		root.emplace_back("origin", json::Str(src.origin));
		root.emplace_back("writtenUnix", json::Num(static_cast<double>(src.nowUnix)));
		root.emplace_back("sessionStartUnix", json::Num(static_cast<double>(src.sessionStartUnix)));
		std::map<std::string, PluginRollup> plugins;

		if (src.monitor) {
			const auto st = src.monitor->Stats();
			json::Object vm;
			vm.emplace_back("level", json::Str(std::string(LoadLevelName(st.level))));
			vm.emplace_back("running", json::Num(st.running));
			vm.emplace_back("suspended", json::Num(st.suspended));
			vm.emplace_back("avgSuspended", json::Num(st.avgSuspended));
			vm.emplace_back("peakSuspended", json::Num(st.peakSuspended));
			vm.emplace_back("peakRunning", json::Num(st.peakRunning));
			vm.emplace_back("overGameLimit", json::Value(st.overGameLimit));
			vm.emplace_back("gameLimitEpisodes", json::Num(static_cast<double>(st.gameLimitEpisodes)));
			vm.emplace_back("overGameLimitSeconds", json::Num(st.overGameLimitSeconds));
			vm.emplace_back("longestOverGameLimitSeconds", json::Num(st.longestOverGameLimitSeconds));
			vm.emplace_back("pendingMessages", json::Num(st.pendingMessages));
			vm.emplace_back("stackDumps", json::Num(static_cast<double>(st.stackDumps)));
			vm.emplace_back("lastDumpMessage", json::Str(st.lastDumpMessage));
			vm.emplace_back("errors", json::Num(static_cast<double>(st.errors)));
			vm.emplace_back("warnings", json::Num(static_cast<double>(st.warnings)));
			vm.emplace_back("messages", json::Num(static_cast<double>(st.messages)));
			vm.emplace_back("analysedMessages", json::Num(static_cast<double>(st.parsed)));
			vm.emplace_back("ignoredErrors", json::Num(static_cast<double>(st.ignoredErrors)));
			vm.emplace_back("errorsPerSecond", json::Num(st.errorsPerSecond));
			vm.emplace_back("peakErrorsPerSecond", json::Num(st.peakErrorsPerSecond));
			vm.emplace_back("errorFlood", json::Value(st.errorFlood));
			root.emplace_back("vm", json::Value(std::move(vm)));

			json::Array scripts;
			for (const auto& s : src.monitor->TopScripts(src.topScripts)) {
				json::Object o;
				o.emplace_back("script", json::Str(s.script));
				o.emplace_back("errors", json::Num(static_cast<double>(s.errors)));
				o.emplace_back("warnings", json::Num(static_cast<double>(s.warnings)));
				o.emplace_back("inStackDumps", json::Num(static_cast<double>(s.inStackDumps)));
				o.emplace_back("lastFunction", json::Str(s.function));
				o.emplace_back("lastMessage", json::Str(s.lastMessage));
				o.emplace_back("lastObject", json::Str(s.lastObject));
				o.emplace_back("ignored", json::Value(s.ignored));
				std::string plugin;
				if (const auto id = FormIDInObjectText(s.lastObject)) {
					FormValue(*id, src, "objectForm", o);
					plugin = PluginKey(src, *id);
				}
				if (!plugin.empty()) {
					auto& p = plugins[plugin];
					p.scriptErrors += s.errors;
					p.scriptWarnings += s.warnings;
					if (p.scripts.size() < 8) {
						p.scripts.push_back(s.script);
					}
				}
				scripts.emplace_back(std::move(o));
			}
			root.emplace_back("scripts", json::Value(std::move(scripts)));
		}

		if (src.storms) {
			json::Array storms;
			for (const auto& r : src.storms->Top(src.topStorms)) {
				json::Object o;
				o.emplace_back("event", json::Str(std::string(EventTypeName(r.type))));
				FormValue(r.target, src, "target", o);
				FormValue(r.topObject, src, "topObject", o);
				FormValue(r.topSource, src, "topSource", o);
				o.emplace_back("stormSeconds", json::Num(static_cast<double>(r.windows)));
				o.emplace_back("events", json::Num(static_cast<double>(r.events)));
				o.emplace_back("wouldDeliver", json::Num(static_cast<double>(r.wouldDeliver)));
				o.emplace_back("peakPerSecond", json::Num(r.peakPerSecond));
				o.emplace_back("reduction", json::Num(r.Reduction()));
				// The source is the plugin to look at (the caster's effect), the target only where it lands.
				if (const auto plugin = PluginKey(src, r.topObject); !plugin.empty()) {
					plugins[plugin].stormEvents += r.events;
					plugins[plugin].stormWouldDeliver += r.wouldDeliver;
				}
				storms.emplace_back(std::move(o));
			}
			json::Object s;
			s.emplace_back("stormSeconds", json::Num(static_cast<double>(src.storms->StormWindows())));
			s.emplace_back("top", json::Value(std::move(storms)));
			root.emplace_back("storms", json::Value(std::move(s)));
		}

		if (src.census) {
			if (const auto st = src.census->Stats(); st.samples > 0) {
				json::Object b;
				b.emplace_back("samples", json::Num(static_cast<double>(st.samples)));
				b.emplace_back("waiting", json::Num(static_cast<double>(st.waiting)));
				b.emplace_back("returns", json::Num(static_cast<double>(st.returns)));
				b.emplace_back("unnamed", json::Num(static_cast<double>(st.unnamed)));
				b.emplace_back("peakWaiting", json::Num(st.peakTotal));
				b.emplace_back("peakOverflow", json::Num(st.peakOverflow));
				b.emplace_back("samplesWithOverflow", json::Num(static_cast<double>(st.samplesWithOverflow)));
				b.emplace_back("maxLockedMs", json::Num(st.maxLockedMs));
				json::Array functions;
				for (const auto& e : src.census->TopFunctions(src.topScripts)) {
					json::Object o;
					o.emplace_back("function", json::Str(e.function));
					o.emplace_back("waiting", json::Num(static_cast<double>(e.waiting)));
					functions.emplace_back(std::move(o));
				}
				b.emplace_back("functions", json::Value(std::move(functions)));
				json::Array calls;
				for (const auto& e : src.census->Top(src.topScripts)) {
					json::Object o;
					o.emplace_back("script", json::Str(e.script));
					o.emplace_back("function", json::Str(e.function));
					o.emplace_back("waiting", json::Num(static_cast<double>(e.waiting)));
					o.emplace_back("peak", json::Num(e.peak));
					o.emplace_back("samples", json::Num(e.samples));
					calls.emplace_back(std::move(o));
				}
				b.emplace_back("calls", json::Value(std::move(calls)));
				b.emplace_back("suspended", json::Num(static_cast<double>(st.suspended)));
				b.emplace_back("suspendedOnMemory", json::Num(static_cast<double>(st.suspendedOnMemory)));
				b.emplace_back("peakSuspended", json::Num(st.peakSuspended));
				json::Array busy;
				for (const auto& e : src.census->TopBusyObjects(src.topScripts)) {
					json::Object o;
					o.emplace_back("object", json::Str(e.object));
					if (const auto id = FormIDInObjectText(e.object)) {
						FormValue(*id, src, "objectForm", o);
					}
					o.emplace_back("script", json::Str(e.script));
					o.emplace_back("function", json::Str(e.function));
					o.emplace_back("waiting", json::Num(static_cast<double>(e.waiting)));
					o.emplace_back("peak", json::Num(e.peak));
					o.emplace_back("samples", json::Num(e.samples));
					busy.emplace_back(std::move(o));
				}
				b.emplace_back("busyObjects", json::Value(std::move(busy)));
				root.emplace_back("backlog", json::Value(std::move(b)));
			}
		}

		if (src.updateTimer) {
			const auto st = src.updateTimer->Stats();
			const auto times = [](const UpdateTimes& t) {
				json::Object o;
				o.emplace_back("frames", json::Num(static_cast<double>(t.frames)));
				o.emplace_back("averageMs", json::Num(t.Average()));
				o.emplace_back("within95Ms", json::Num(t.Within(0.95)));
				o.emplace_back("maxMs", json::Num(t.maxMs));
				return json::Value(std::move(o));
			};
			const auto registrations = [](const VMRegistrations& v) {
				json::Object o;
				o.emplace_back("timers", json::Num(v.timers));
				o.emplace_back("distance", json::Num(v.distance));
				o.emplace_back("lineOfSight", json::Num(v.lineOfSight));
				o.emplace_back("stackMemoryBytes", json::Num(v.stackMemory));
				return json::Value(std::move(o));
			};
			if (st.longUpdates + st.Of(UpdateKind::Normal).frames + st.Of(UpdateKind::BackedUp).frames + st.Of(UpdateKind::Raised).frames > 0) {
				json::Object u;
				u.emplace_back("normal", times(st.Of(UpdateKind::Normal)));
				u.emplace_back("backedUp", times(st.Of(UpdateKind::BackedUp)));
				u.emplace_back("budgetRaised", times(st.Of(UpdateKind::Raised)));
				u.emplace_back("longUpdates", json::Num(static_cast<double>(st.longUpdates)));
				u.emplace_back("longestMs", json::Num(st.longestMs));
				u.emplace_back("registrations", registrations(st.now));
				u.emplace_back("peakRegistrations", registrations(st.peak));
				u.emplace_back("stackMemoryLimitBytes", st.now.stackMemoryLimit ? json::Num(st.now.stackMemoryLimit) : json::Value());
				root.emplace_back("vmUpdate", json::Value(std::move(u)));
			}
		}

		if (src.scriptTime) {
			if (const auto st = src.scriptTime->Stats(); st.slices > 0) {
				json::Object p;
				p.emplace_back("looks", json::Num(static_cast<double>(st.looks)));
				p.emplace_back("slices", json::Num(static_cast<double>(st.slices)));
				p.emplace_back("cutOff", json::Num(static_cast<double>(st.cutOff)));
				p.emplace_back("slicesBackedUp", json::Num(static_cast<double>(st.backedUp)));
				p.emplace_back("unnamed", json::Num(static_cast<double>(st.unnamed)));
				p.emplace_back("averagePerFrame", json::Num(st.Average()));
				p.emplace_back("peak", json::Num(st.peak));
				p.emplace_back("maxLockedMs", json::Num(st.maxLockedMs));
				json::Array top;
				for (const auto& e : src.scriptTime->Top(src.topScripts)) {
					json::Object o;
					o.emplace_back("script", json::Str(e.script));
					o.emplace_back("function", json::Str(e.function));
					o.emplace_back("slices", json::Num(static_cast<double>(e.slices)));
					o.emplace_back("cutOff", json::Num(static_cast<double>(e.cutOff)));
					o.emplace_back("slicesBackedUp", json::Num(static_cast<double>(e.backedUp)));
					o.emplace_back("peak", json::Num(e.peak));
					o.emplace_back("looks", json::Num(e.looks));
					top.emplace_back(std::move(o));
				}
				p.emplace_back("top", json::Value(std::move(top)));
				root.emplace_back("scriptTime", json::Value(std::move(p)));
			}
		}

		if (src.throttle && src.throttle->Mode() != CoalesceMode::Off) {
			const auto sum = src.throttle->Summary();
			json::Object t;
			t.emplace_back("mode", json::Str(std::string(CoalesceModeName(sum.mode))));
			t.emplace_back("alternate", json::Value(sum.alternating));
			t.emplace_back("errorsPerSecond", json::Num(sum.errorsPerSecond));
			t.emplace_back("windowSeconds", json::Num(sum.windowSeconds));
			t.emplace_back("minBusySeconds", json::Num(sum.minBusySeconds));
			t.emplace_back("flags", json::Num(static_cast<double>(sum.stats.flags)));
			t.emplace_back("episodes", json::Num(sum.episodes));
			json::Array byMode;
			for (const auto& m : sum.byMode) {
				json::Object o;
				o.emplace_back("mode", json::Str(std::string(CoalesceModeName(m.mode))));
				o.emplace_back("episodes", json::Num(m.episodes));
				o.emplace_back("errors", json::Num(static_cast<double>(m.errors)));
				o.emplace_back("flaggedSeconds", json::Num(static_cast<double>(m.flaggedSeconds)));
				o.emplace_back("hits", json::Num(static_cast<double>(m.hits)));
				o.emplace_back("heldBack", json::Num(static_cast<double>(m.heldBack)));
				o.emplace_back("errorsPerHit", m.hits ? json::Num(static_cast<double>(m.errors) / static_cast<double>(m.hits)) : json::Value());
				byMode.emplace_back(std::move(o));
			}
			t.emplace_back("byMode", json::Value(std::move(byMode)));
			if (const auto ab = src.throttle->ABTotals(); !ab.Empty()) {
				const auto side = [](const RunawayModeTotals& m) {
					json::Object o;
					o.emplace_back("episodes", json::Num(m.episodes));
					o.emplace_back("errors", json::Num(static_cast<double>(m.errors)));
					o.emplace_back("hits", json::Num(static_cast<double>(m.hits)));
					o.emplace_back("heldBack", json::Num(static_cast<double>(m.heldBack)));
					o.emplace_back("errorsPerHit", m.hits ? json::Num(static_cast<double>(m.errors) / static_cast<double>(m.hits)) : json::Value());
					return json::Value(std::move(o));
				};
				json::Object o;
				o.emplace_back("sessions", json::Num(ab.sessions));
				o.emplace_back("settings", json::Str(ab.settings));
				o.emplace_back("dryRun", side(ab.dryRun));
				o.emplace_back("enforce", side(ab.enforce));
				const auto change = ab.Change();
				o.emplace_back("change", change ? json::Num(*change) : json::Value());
				o.emplace_back("verdict", json::Str(std::string(ABVerdictName(ab.Verdict()))));
				t.emplace_back("abAllSessions", json::Value(std::move(o)));
			}
			json::Array flags;
			const auto now = Clock::now();
			for (const auto& f : src.throttle->Flags()) {
				json::Object o;
				o.emplace_back("script", json::Str(f.script));
				o.emplace_back("event", json::Str(std::string(GatedEventName(f.event))));
				o.emplace_back("active", json::Value(f.active));
				o.emplace_back("seconds", json::Num(std::chrono::duration<double>((f.active ? now : f.end) - f.start).count()));
				o.emplace_back("peakErrorsPerSecond", json::Num(f.peakErrorsPerSecond));
				o.emplace_back("errorsWhileFlagged", json::Num(static_cast<double>(f.errorsWhileFlagged)));
				flags.emplace_back(std::move(o));
			}
			t.emplace_back("recentFlags", json::Value(std::move(flags)));
			if (sum.closest) {
				json::Object o;
				o.emplace_back("script", json::Str(sum.closest->script));
				o.emplace_back("event", json::Str(std::string(GatedEventName(sum.closest->event))));
				o.emplace_back("avgErrorsPerSecond", json::Num(sum.closest->avgErrorsPerSecond));
				o.emplace_back("busySeconds", json::Num(sum.closest->busySeconds));
				t.emplace_back("closestUnflagged", json::Value(std::move(o)));
			}
			json::Array known;
			for (const auto& k : src.throttle->Known()) {
				json::Object o;
				o.emplace_back("script", json::Str(k.script));
				o.emplace_back("event", json::Str(std::string(GatedEventName(k.event))));
				o.emplace_back("flags", json::Num(k.flags));
				o.emplace_back("lastFlaggedUnix", json::Num(static_cast<double>(k.lastFlagged)));
				o.emplace_back("seenThisSession", json::Value(!k.fromEarlierSession));
				known.emplace_back(std::move(o));
			}
			t.emplace_back("known", json::Value(std::move(known)));
			root.emplace_back("runaway", json::Value(std::move(t)));
		}

		// Per source plugin: the Multiplexer feed. Script errors are charged to the
		// plugin of the object the failing script ran on; storms to the plugin of
		// the effect that stormed.
		json::Array perPlugin;
		std::vector<std::pair<std::string, PluginRollup>> sorted(plugins.begin(), plugins.end());
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
			return a.second.scriptErrors + a.second.stormEvents / 100 > b.second.scriptErrors + b.second.stormEvents / 100;
		});
		for (auto& [name, p] : sorted) {
			json::Object o;
			o.emplace_back("plugin", json::Str(name));
			o.emplace_back("scriptErrors", json::Num(static_cast<double>(p.scriptErrors)));
			o.emplace_back("scriptWarnings", json::Num(static_cast<double>(p.scriptWarnings)));
			o.emplace_back("stormEvents", json::Num(static_cast<double>(p.stormEvents)));
			o.emplace_back("stormWouldDeliver", json::Num(static_cast<double>(p.stormWouldDeliver)));
			json::Array scripts;
			for (auto& s : p.scripts) {
				scripts.emplace_back(json::Str(std::move(s)));
			}
			o.emplace_back("scripts", json::Value(std::move(scripts)));
			perPlugin.emplace_back(std::move(o));
		}
		root.emplace_back("plugins", json::Value(std::move(perPlugin)));
		return json::Value(std::move(root));
	}

	bool WriteTextFileAtomic(const std::filesystem::path& path, std::string_view text)
	{
		std::error_code ec;
		auto tmp = path;
		tmp += ".tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out) {
				return false;
			}
			out.write(text.data(), static_cast<std::streamsize>(text.size()));
			if (!out) {
				return false;
			}
		}
		std::filesystem::rename(tmp, path, ec);  // replaces an existing file
		if (ec) {
			std::filesystem::remove(tmp, ec);
			return false;
		}
		return true;
	}

	std::optional<std::string> ReadTextFile(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) {
			return std::nullopt;
		}
		std::ostringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	std::int64_t UnixNow() noexcept
	{
		return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	}
}
