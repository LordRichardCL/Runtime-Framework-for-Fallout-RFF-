#include "rff/SelfTest.h"

#include <atomic>
#include <format>
#include <memory>
#include <thread>

#include "rff/Log.h"
#include "rff/Runtime.h"

namespace rff
{
	void SelfTestReport::Add(std::string name, bool ok, std::string detail)
	{
		items.push_back({ std::move(name), ok, std::move(detail) });
	}

	std::size_t SelfTestReport::Passed() const noexcept
	{
		std::size_t n = 0;
		for (const auto& i : items) {
			n += i.ok ? 1 : 0;
		}
		return n;
	}

	std::string SelfTestReport::Summary() const
	{
		return std::format("RFF self-test: {}/{} passed", Passed(), items.size());
	}

	std::string SelfTestReport::Format() const
	{
		std::string out;
		for (const auto& i : items) {
			out += std::format("[{}] {}{}{}\n", i.ok ? "PASS" : "FAIL", i.name, i.detail.empty() ? "" : ": ", i.detail);
		}
		return out + Summary() + "\n";
	}

	namespace
	{
		constexpr const char* kNs = "RFF_SelfTest";
		constexpr const char* kEventName = "RFF_SelfTestPing";
		constexpr FormID kPlayerRef = 0x14;

		struct AsyncState
		{
			SelfTestReport report;
			std::atomic<int> observed{ 0 };
			std::atomic<bool> taskRan{ false };
			std::atomic<bool> taskOffMain{ false };
			std::atomic<bool> timerFired{ false };
			std::uint32_t observerId{ 0 };
			std::thread::id mainThread;
			std::function<void(const SelfTestReport&)> done;
		};
	}

	void RunSelfTest(Runtime& rt, std::vector<SelfTestCheck> extra, std::function<void(const SelfTestReport&)> done)
	{
		auto st = std::make_shared<AsyncState>();
		st->done = std::move(done);
		st->mainThread = std::this_thread::get_id();
		auto& r = st->report;
		const auto& svc = rt.Services();

		// --- runtime basics
		r.Add("runtime ready", rt.IsReady(), std::format("version {}, API {}", kVersionString, kApiVersion));
		r.Add("worker threads", rt.Tasks().WorkerCount() > 0, std::format("{} workers", rt.Tasks().WorkerCount()));
		r.Add("platform services", svc.papyrus && svc.scheduler && svc.forms && svc.world,
			std::format("papyrus={} scheduler={} forms={} world={}", svc.papyrus != nullptr, svc.scheduler != nullptr, svc.forms != nullptr,
				svc.world != nullptr));

		// --- forms & load order
		if (svc.forms) {
			const auto lo = svc.forms->LoadOrderOf("Fallout4.esm");
			r.Add("load order lookup", lo.has_value() && *lo == 0, lo ? std::format("Fallout4.esm at {}", *lo) : "Fallout4.esm not found");
			const auto player = svc.forms->Resolve("Fallout4.esm", kPlayerRef);
			r.Add("form resolution", player && *player == kPlayerRef, player ? std::format("{:#010x}", *player) : "PlayerRef unresolved");
		}

		// --- world snapshots
		if (svc.world) {
			const auto p = svc.world->CaptureActor(kPlayerRef);
			r.Add("player snapshot", p && p->isPlayer && p->level > 0,
				p ? std::format("level {}, health {:.0f}%, {} keywords, race {:#x}", p->level, p->healthPct * 100.0f, p->keywords.size(), p->race)
				  : "CaptureActor(player) failed");
			FactSet facts;
			svc.world->CaptureWorldFacts(facts);
			const auto actors = svc.world->CaptureLoadedActors();
			// A new game's intro runs before the player is in any cell: nothing to scan yet.
			const bool noCell = facts.Find("world.cell") && facts.Get("world.cell").AsForm(0) == 0;
			r.Add("loaded actor scan", !actors.empty() || noCell,
				actors.empty() && noCell ? std::string("0 loaded actors (player not in a cell yet; new game intro)")
										 : std::format("{} loaded actors", actors.size()));
			r.Add("world facts", facts.Find("world.cell") && facts.Find("player.level"),
				std::format("cell {}, hour {:.1f}", facts.Get("world.cell").AsString(), facts.Get("world.hour").AsFloat(-1.0f)));
			const auto inv = svc.world->GetInventory(kPlayerRef);
			r.Add("inventory read", true, std::format("player carries {} distinct items", inv.size()));
		}

		// --- data layer
		{
			auto& d = rt.Data();
			d.Delete(kNs, "Map");
			d.MapSet(kNs, "Map", "k", Value(41));
			const auto v = d.MapAdd(kNs, "Map", "K", Value(1));
			d.SetTransient(kNs, "Map", true);
			r.Add("data store", v == Value(42) && d.MapGet(kNs, "Map", "k") == Value(42), std::format("value {}", v.AsString()));
		}

		// --- rules against real facts
		{
			const auto rep = rt.LoadRulesJson(std::format(R"([{{ "id": "rff.selftest", "domain": "rff_selftest",
				"when": [ {{ "fact": "subject.isPlayer", "op": "==", "value": true }}, {{ "fact": "player.level", "op": ">=", "value": 1 }} ],
				"then": [ {{ "action": "AddData", "namespace": "{}", "map": "Map", "key": "rule" }} ] }}])", kNs),
				"selftest");
			const auto matched = rt.EvaluateRulesNow("rff_selftest", kPlayerRef, 0, true);
			const auto hits = rt.Data().MapGet(kNs, "Map", "rule").AsInt();
			r.Add("rule engine", rep.added + rep.overrode == 1 && matched == 1 && hits == 1,
				std::format("loaded {}, matched {}, action ran {}x", rep.added + rep.overrode, matched, hits));
			rt.Rules().RemoveByOrigin("selftest");
			r.Add("rule files", true, std::format("{} active rules", rt.Rules().Count()));
		}

		// --- host-specific checks
		for (auto& c : extra) {
			std::string detail;
			bool ok = false;
			try {
				ok = c.run(detail);
			} catch (const std::exception& ex) {
				detail = std::string("threw: ") + ex.what();
			}
			r.Add(c.name, ok, detail);
		}

		// --- async: event bus round trip, worker thread, timer path
		st->observerId = rt.Events().AddObserver([w = std::weak_ptr<AsyncState>(st), &rt](const Event& e) {
			if (auto s = w.lock(); s && e.type == EventType::Custom && rt.Events().CustomName(e.custom) == kEventName) {
				s->observed.fetch_add(1);
			}
		});
		for (int i = 0; i < 3; ++i) {
			rt.PostCustomEvent(kEventName, kPlayerRef, 0, 0, 0.0f, i);
		}
		rt.Tasks().Submit([st](TaskContext&) {
			st->taskOffMain = std::this_thread::get_id() != st->mainThread;
			st->taskRan = true;
		});
		rt.Tasks().Schedule(std::chrono::milliseconds(100), [st](TaskContext&) { st->timerFired = true; }, TaskPriority::High);

		rt.Tasks().Schedule(std::chrono::milliseconds(500), [st, &rt](TaskContext&) {
			rt.RunOnMainThread([st, &rt] {
				rt.Events().RemoveObserver(st->observerId);
				auto& rep = st->report;
				rep.Add("event bus round trip", st->observed.load() == 3, std::format("{}/3 events observed", st->observed.load()));
				rep.Add("worker thread", st->taskRan.load() && st->taskOffMain.load(), st->taskRan ? "ran off the main thread" : "did not run");
				rep.Add("delayed task", st->timerFired.load());
				rep.Add("load", true,
					std::format("frame {} ({:.1f} ms pump latency), Papyrus VM {}{}", LoadLevelName(rt.Backpressure().LatencyLevel()),
						rt.Backpressure().SmoothedLatencyMs(), LoadLevelName(rt.Monitor().Level()),
						rt.GetConfig().stabilization.enableMonitor ? "" : " (monitor off)"));
				const auto text = rep.Format();  // keep alive: Split returns views into it
				for (auto line : Split(text, '\n')) {
					if (!line.empty()) {
						log::Log(line.starts_with("[FAIL]") ? log::Level::Warn : log::Level::Info, "SelfTest: {}", line);
					}
				}
				rt.RecordSelfTest(static_cast<std::uint32_t>(rep.Passed()), static_cast<std::uint32_t>(rep.items.size()));
				if (st->done) {
					st->done(rep);
				}
			});
		}, TaskPriority::Low);
	}
}
