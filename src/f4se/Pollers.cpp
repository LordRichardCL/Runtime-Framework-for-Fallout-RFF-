// Pollers for state that has no engine event. A low-priority worker timer asks
// the main thread to sample every 100 ms; sampling is a handful of pointer
// reads, and events are only published on change.

#include "EventSinks.h"
#include "Platform.h"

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

		std::mutex g_mutex;
		std::vector<AVWatch> g_avWatches;
		std::vector<GlobalWatch> g_globalWatches;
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

		void PollMainThread()
		{
			g_pollQueued = false;
			auto& rt = GetRuntime();

			if (rt.Events().HasSubscribers(EventType::WeatherChange) || rt.Rules().HasTrigger(EventType::WeatherChange)) {
				if (auto* sky = RE::Sky::GetSingleton()) {  // RE-CHECK
					const FormID w = IdOf(sky->currentWeather);
					if (w != g_lastWeather) {
						Publish(EventType::WeatherChange, g_lastWeather, w, 0, 0.0f);
						g_lastWeather = w;
					}
				}
			}

			if (rt.Events().HasSubscribers(EventType::LocationChange) || rt.Rules().HasTrigger(EventType::LocationChange)) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					const FormID loc = IdOf(player->GetCurrentLocation());  // RE-CHECK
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
				const float v = glob->GetValue();  // RE-CHECK
				if (!g.last) {
					g.last = v;
				} else if (v != *g.last) {
					Publish(EventType::GlobalChanged, 0, 0, g.global, v - *g.last, static_cast<std::int32_t>(std::lround(v)));
					g.last = v;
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
