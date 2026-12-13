#pragma once
// Fake platform implementations: stand-ins for the game in unit tests.

#include <algorithm>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rff/Platform.h"
#include "rff/Types.h"

namespace rfftest
{
	class FakeScheduler : public rff::IMainThreadScheduler
	{
	public:
		void Post(std::function<void()> fn) override
		{
			std::lock_guard lock(mutex);
			queue.push_back(std::move(fn));
		}
		// Runs everything posted so far ("one frame"). Returns number run.
		std::size_t RunFrame()
		{
			std::vector<std::function<void()>> work;
			{
				std::lock_guard lock(mutex);
				work.swap(queue);
			}
			for (auto& f : work) {
				f();
			}
			return work.size();
		}
		// Pumps frames until `pred` holds or timeout.
		template <class Pred>
		bool RunUntil(Pred pred, int timeoutMs = 2000)
		{
			for (int i = 0; i < timeoutMs; ++i) {
				RunFrame();
				if (pred()) {
					return true;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return pred();
		}

		std::mutex mutex;
		std::vector<std::function<void()>> queue;
	};

	class FakeSink : public rff::IPapyrusSink
	{
	public:
		rff::DeliveryResult Deliver(const rff::Delivery& d) override
		{
			std::lock_guard lock(mutex);
			if (gone.contains(d.receiver.handle)) {
				return rff::DeliveryResult::ReceiverGone;
			}
			if (failing.contains(d.receiver.handle)) {
				return rff::DeliveryResult::Failed;
			}
			delivered.push_back(d);
			return rff::DeliveryResult::Ok;
		}
		std::size_t Count(rff::DeliveryKind k)
		{
			std::lock_guard lock(mutex);
			return static_cast<std::size_t>(std::count_if(delivered.begin(), delivered.end(), [k](const auto& d) { return d.kind == k; }));
		}
		std::vector<rff::Delivery> Snapshot()
		{
			std::lock_guard lock(mutex);
			return delivered;
		}

		std::mutex mutex;
		std::vector<rff::Delivery> delivered;
		std::set<rff::VMHandle> gone;
		std::set<rff::VMHandle> failing;
	};

	class FakeForms : public rff::IFormResolver
	{
	public:
		FakeForms()
		{
			plugins = { "Fallout4.esm", "DLCRobot.esm", "ModA.esp", "ModB.esp" };
		}
		std::optional<rff::FormID> Resolve(std::string_view plugin, std::uint32_t localID) const override
		{
			const auto lo = LoadOrderOf(plugin);
			if (!lo) {
				return std::nullopt;
			}
			return (static_cast<rff::FormID>(*lo) << 24) | (localID & 0xFFFFFF);
		}
		std::optional<std::int32_t> LoadOrderOf(std::string_view plugin) const override
		{
			for (std::size_t i = 0; i < plugins.size(); ++i) {
				if (rff::IEquals(plugins[i], plugin)) {
					return static_cast<std::int32_t>(i);
				}
			}
			return std::nullopt;
		}
		std::optional<std::string> PluginNameOf(rff::FormID id) const override
		{
			const auto index = id >> 24;
			if (index == 0xFF) {
				return std::string("runtime");
			}
			return index < plugins.size() ? std::optional<std::string>(plugins[index]) : std::nullopt;
		}
		std::optional<rff::FormID> ResolveEditorID(std::string_view edid) const override
		{
			if (rff::IEquals(edid, "ActorTypeRobot")) {
				return 0x0002F00Au;
			}
			return std::nullopt;
		}

		std::vector<std::string> plugins;
	};

	class FakeWorld : public rff::IWorldProvider
	{
	public:
		std::vector<rff::ActorSnapshot> CaptureLoadedActors() override
		{
			++captures;
			return actors;
		}
		std::optional<rff::ActorSnapshot> CaptureActor(rff::FormID ref) override
		{
			for (const auto& a : actors) {
				if (a.ref == ref) {
					return a;
				}
			}
			return std::nullopt;
		}
		std::vector<rff::FormID> GetKeywords(rff::FormID form) override
		{
			++keywordLoads;
			auto it = keywords.find(form);
			return it == keywords.end() ? std::vector<rff::FormID>{} : it->second;
		}
		std::vector<std::pair<rff::FormID, std::int32_t>> GetInventory(rff::FormID container) override
		{
			auto it = inventories.find(container);
			return it == inventories.end() ? std::vector<std::pair<rff::FormID, std::int32_t>>{} : it->second;
		}
		void CaptureWorldFacts(rff::FactSet& out) override
		{
			out.Set("world.hour", 13.5f);
			out.Set("world.cell", rff::FormRef{ cell });
			out.Set("player.level", playerLevel);
		}

		std::vector<rff::ActorSnapshot> actors;
		std::unordered_map<rff::FormID, std::vector<rff::FormID>> keywords;
		std::unordered_map<rff::FormID, std::vector<std::pair<rff::FormID, std::int32_t>>> inventories;
		std::int32_t playerLevel{ 20 };
		rff::FormID cell{ 0x0001F2A3 };  // 0: player not in a cell yet (new game intro)
		int captures{ 0 };
		int keywordLoads{ 0 };
	};

	inline rff::ActorSnapshot MakeActor(rff::FormID ref, float dist, std::int32_t level, bool hostile = false, std::vector<rff::FormID> kws = {})
	{
		rff::ActorSnapshot a;
		a.ref = ref;
		a.base = ref + 0x100000;
		a.distanceToPlayer = dist;
		a.level = level;
		a.hostileToPlayer = hostile;
		std::sort(kws.begin(), kws.end());
		a.keywords = std::move(kws);
		return a;
	}
}
