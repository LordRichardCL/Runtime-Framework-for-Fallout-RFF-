// Pollers for state that has no usable engine event. A low-priority worker timer
// asks the main thread to sample every 100 ms; sampling is a handful of pointer
// reads, and events are only published on change.
//
//   * combat state of loaded ("high") actors -> EnterCombat / LeaveCombat
//   * player location and sky weather        -> LocationChange / WeatherChange
//   * watched actor values, globals, quests  -> ActorValueChange / GlobalChanged / QuestStageSet

#include "EventSinks.h"
#include "Platform.h"

#include "Compat.h"

namespace rff::f4se
{
	namespace
	{
		constexpr auto kPollInterval = std::chrono::milliseconds(100);

		struct AVWatch
		{
			FormID actor;
			FormID av;
			float threshold;
			std::optional<float> last;
		};

		struct GlobalWatch
		{
			FormID global;
			std::optional<float> last;
		};

		struct QuestWatch
		{
			FormID quest;
			std::optional<std::uint16_t> last;
		};

		struct CombatState
		{
			bool inCombat{ false };
			FormID target{ 0 };
			bool seen{ false };
		};

		std::mutex g_mutex;
		std::vector<AVWatch> g_avWatches;
		std::vector<GlobalWatch> g_globalWatches;
		std::vector<QuestWatch> g_questWatches;
		std::unordered_map<FormID, CombatState> g_combat;  // main thread only
		FormID g_lastWeather = 0;
		FormID g_lastLocation = 0;
		TaskId g_pollTask = 0;
		std::atomic<bool> g_pollQueued{ false };

		void Publish(EventType type, FormID source, FormID target, FormID object, float value, std::int32_t count = 0)
		{
			Event e;
			e.type = type;
			e.source = source;
			e.target = target;
			e.object = object;
			e.value = value;
			e.count = count;
			GetRuntime().Events().Publish(e);
		}

		void PollCombat()
		{
			// Mark-and-sweep over the loaded actors: a state change publishes
			// EnterCombat/LeaveCombat; an actor that left the high process list
			// while in combat gets a final LeaveCombat.
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			for (auto& [id, st] : g_combat) {
				st.seen = false;
			}
			auto sample = [](RE::Actor* actor) {
				if (!actor) {
					return;
				}
				const FormID id = actor->GetFormID();
				const bool inCombat = actor->IsInCombat() && !actor->IsDead(true);
				FormID target = 0;
				if (inCombat) {
					if (auto t = actor->currentCombatTarget.get()) {
						target = t->GetFormID();
					}
				}
				auto [it, inserted] = g_combat.try_emplace(id);
				auto& st = it->second;
				st.seen = true;
				if (inCombat && (!st.inCombat || st.target != target)) {
					Publish(EventType::EnterCombat, id, target, 0, 0.0f, 1);
				} else if (!inCombat && st.inCombat) {
					Publish(EventType::LeaveCombat, id, st.target, 0, 0.0f, 0);
				}
				st.inCombat = inCombat;
				st.target = target;
			};
			for (auto& handle : lists->highActorHandles) {
				if (auto actor = handle.get()) {
					sample(actor.get());
				}
			}
			sample(RE::PlayerCharacter::GetSingleton());
			for (auto it = g_combat.begin(); it != g_combat.end();) {
				if (!it->second.seen) {
					if (it->second.inCombat) {
						Publish(EventType::LeaveCombat, it->first, it->second.target, 0, 0.0f, 0);
					}
					it = g_combat.erase(it);
				} else {
					++it;
				}
			}
		}

		void PollMainThread()
		{
			g_pollQueued = false;
			auto& rt = GetRuntime();

			// Combat feeds RFF:Cache even without direct subscribers, so it always runs.
			PollCombat();

			if (rt.Events().HasSubscribers(EventType::WeatherChange) || rt.Rules().HasTrigger(EventType::WeatherChange)) {
				if (auto* sky = compat::GetSky()) {
					const FormID w = IdOf(sky->currentWeather);
					if (w != g_lastWeather) {
						Publish(EventType::WeatherChange, g_lastWeather, w, 0, 0.0f);
						g_lastWeather = w;
					}
				}
			}

			if (rt.Events().HasSubscribers(EventType::LocationChange) || rt.Rules().HasTrigger(EventType::LocationChange)) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					const FormID loc = IdOf(player->GetCurrentLocation());
					if (loc != g_lastLocation) {
						Publish(EventType::LocationChange, g_lastLocation, loc, player->GetFormID(), 0.0f);
						g_lastLocation = loc;
					}
				}
			}

			std::lock_guard lock(g_mutex);
			for (auto& w : g_avWatches) {
				auto* actor = LookupForm<RE::Actor>(w.actor);
				auto* info = LookupForm<RE::ActorValueInfo>(w.av);
				if (!actor || !info) {
					continue;
				}
				const float v = actor->GetActorValue(*info);
				if (!w.last) {
					w.last = v;
				} else if (std::fabs(v - *w.last) >= w.threshold) {
					// value = delta; count = new value rounded (Papyrus convenience)
					Publish(EventType::ActorValueChange, w.actor, 0, w.av, v - *w.last, static_cast<std::int32_t>(std::lround(v)));
					w.last = v;
				}
			}
			for (auto& g : g_globalWatches) {
				auto* glob = LookupForm<RE::TESGlobal>(g.global);
				if (!glob) {
					continue;
				}
				const float v = glob->GetValue();
				if (!g.last) {
					g.last = v;
				} else if (v != *g.last) {
					Publish(EventType::GlobalChanged, 0, 0, g.global, v - *g.last, static_cast<std::int32_t>(std::lround(v)));
					g.last = v;
				}
			}
			for (auto& q : g_questWatches) {
				auto* quest = LookupForm<RE::TESQuest>(q.quest);
				if (!quest) {
					continue;
				}
				const auto stage = quest->currentStage;
				if (!q.last) {
					q.last = stage;
				} else if (stage != *q.last) {
					Publish(EventType::QuestStageSet, 0, 0, q.quest, 0.0f, static_cast<std::int32_t>(stage));
					q.last = stage;
				}
			}
		}
	}

	void StartPollers()
	{
		if (g_pollTask) {
			return;
		}
		auto& rt = GetRuntime();
		g_pollTask = rt.Tasks().SchedulePeriodic(kPollInterval, [&rt](TaskContext&) {
			// Never queue more than one poll; if the main thread is slow we just sample less often.
			if (!g_pollQueued.exchange(true)) {
				rt.RunOnMainThread(PollMainThread);
			}
		}, TaskPriority::Low);
	}

	void StopPollers()
	{
		if (g_pollTask && HasRuntime()) {
			GetRuntime().Tasks().Cancel(g_pollTask);
		}
		g_pollTask = 0;
	}

	void ResetPollers()
	{
		std::lock_guard lock(g_mutex);
		g_avWatches.clear();
		g_globalWatches.clear();
		g_questWatches.clear();
		g_combat.clear();
		g_lastWeather = 0;
		g_lastLocation = 0;
	}

	bool WatchActorValue(FormID actor, FormID av, float threshold)
	{
		if (!actor || !av) {
			return false;
		}
		std::lock_guard lock(g_mutex);
		for (auto& w : g_avWatches) {
			if (w.actor == actor && w.av == av) {
				w.threshold = std::max(threshold, 0.0001f);
				return true;
			}
		}
		if (g_avWatches.size() >= 512) {
			log::warn("Pollers: actor value watch limit reached");
			return false;
		}
		g_avWatches.push_back({ actor, av, std::max(threshold, 0.0001f), std::nullopt });
		return true;
	}

	bool UnwatchActorValue(FormID actor, FormID av)
	{
		std::lock_guard lock(g_mutex);
		return std::erase_if(g_avWatches, [&](const AVWatch& w) { return w.actor == actor && w.av == av; }) != 0;
	}

	bool WatchGlobal(FormID global)
	{
		if (!global) {
			return false;
		}
		std::lock_guard lock(g_mutex);
		if (std::none_of(g_globalWatches.begin(), g_globalWatches.end(), [&](const GlobalWatch& g) { return g.global == global; })) {
			g_globalWatches.push_back({ global, std::nullopt });
		}
		return true;
	}

	bool UnwatchGlobal(FormID global)
	{
		std::lock_guard lock(g_mutex);
		return std::erase_if(g_globalWatches, [&](const GlobalWatch& g) { return g.global == global; }) != 0;
	}
}

namespace rff::f4se
{
	bool WatchQuest(FormID quest)
	{
		if (!quest) {
			return false;
		}
		std::lock_guard lock(g_mutex);
		if (std::none_of(g_questWatches.begin(), g_questWatches.end(), [&](const QuestWatch& q) { return q.quest == quest; })) {
			g_questWatches.push_back({ quest, std::nullopt });
		}
		return true;
	}

	bool UnwatchQuest(FormID quest)
	{
		std::lock_guard lock(g_mutex);
		return std::erase_if(g_questWatches, [&](const QuestWatch& q) { return q.quest == quest; }) != 0;
	}
}
