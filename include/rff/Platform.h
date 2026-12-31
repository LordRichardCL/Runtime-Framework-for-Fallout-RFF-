#pragma once
// The seam between the engine-agnostic core and the game.
//
// The F4SE adapter (src/f4se) implements these interfaces against CommonLibF4.
// Unit tests implement them with fakes. Nothing in the core includes engine
// headers, which is what lets the whole runtime be built and tested off-game.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rff/BacklogCensus.h"  // WaitingCallSample
#include "rff/Event.h"
#include "rff/ScriptProfile.h"  // ActiveScriptSample
#include "rff/Types.h"

namespace rff
{
	enum class DeliveryKind : std::uint8_t
	{
		Event,         // OnRuntimeEvent(...)
		TaskComplete,  // OnRuntimeTaskComplete(int taskId, int resultHandle)
		Timer,         // OnRuntimeTimer(int timerId)
		Rule,          // OnRuntimeRule(string ruleId, Form subject, Form target)
	};

	struct Delivery
	{
		Receiver receiver;
		DeliveryKind kind{ DeliveryKind::Event };
		std::uint64_t subscription{ 0 };  // 0 for non-event deliveries
		Event event{};                    // Event kind (also carries subject/target for Rule)
		std::int32_t id{ 0 };             // task / timer id
		std::int32_t result{ 0 };         // result handle
		std::string tag;                  // custom event name / rule id
	};

	enum class DeliveryResult : std::uint8_t
	{
		Ok,
		ReceiverGone,  // object no longer exists: subscription is removed
		Skipped,       // receiver exists but isn't bound right now (e.g. unloaded ref): not a failure
		Failed,        // dispatch failed; counts toward quarantine
	};

	// Delivers events into the Papyrus VM. Called on the main thread only.
	class IPapyrusSink
	{
	public:
		virtual ~IPapyrusSink() = default;
		virtual DeliveryResult Deliver(const Delivery& d) = 0;
	};

	// Runs a callable on the game's main thread (F4SE task interface).
	class IMainThreadScheduler
	{
	public:
		virtual ~IMainThreadScheduler() = default;
		virtual void Post(std::function<void()> fn) = 0;
	};

	// Resolves "Plugin.esp|0x000800" style references and load order.
	class IFormResolver
	{
	public:
		virtual ~IFormResolver() = default;
		// localID is the ID inside the plugin (no load-order byte).
		virtual std::optional<FormID> Resolve(std::string_view plugin, std::uint32_t localID) const = 0;
		// Position of the plugin in the load order; nullopt if not loaded.
		// ESLs should sort after full plugins (e.g. 0xFE000 + light index).
		virtual std::optional<std::int32_t> LoadOrderOf(std::string_view plugin) const = 0;
		// Form by EditorID (optional; adapters may return nullopt).
		virtual std::optional<FormID> ResolveEditorID(std::string_view) const { return std::nullopt; }
		// The plugin a FormID comes from ("SS2.esm"; "runtime" for 0xFF forms), for reports.
		virtual std::optional<std::string> PluginNameOf(FormID) const { return std::nullopt; }
	};

	// A light, copyable snapshot of an actor captured on the main thread so that
	// heavy filtering/sorting can run on worker threads without touching the game.
	struct ActorSnapshot
	{
		FormID ref{ 0 };
		FormID base{ 0 };
		FormID race{ 0 };
		FormID cell{ 0 };
		float x{ 0 }, y{ 0 }, z{ 0 };
		float distanceToPlayer{ 0 };
		float healthPct{ 1.0f };
		std::int32_t level{ 1 };
		bool dead{ false };
		bool inCombat{ false };
		bool hostileToPlayer{ false };
		bool isPlayer{ false };
		std::vector<FormID> keywords;  // base + race keywords, sorted
		std::vector<FormID> factions;  // sorted
	};

	// Fact bag used by the rule engine. Multi-valued facts (keywords, factions)
	// hold several values under one key.
	class FactSet
	{
	public:
		void Set(std::string key, Value v);
		void Add(std::string key, Value v);  // append to a multi-valued fact
		[[nodiscard]] const std::vector<Value>* Find(std::string_view key) const;
		[[nodiscard]] Value Get(std::string_view key) const;  // first value or None
		[[nodiscard]] std::size_t Size() const noexcept { return _facts.size(); }
		void Merge(const FactSet& other, std::string_view prefix = {});

		// Standard fact population from an actor snapshot: <prefix>.level, .keywords, ...
		void AddActor(std::string_view prefix, const ActorSnapshot& a);

	private:
		std::vector<std::pair<std::string, std::vector<Value>>> _facts;  // small: linear scan beats hashing
	};

	// Read access to the world. All methods must be called on the main thread;
	// the core only uses them from main-thread contexts (pump, Papyrus natives).
	class IWorldProvider
	{
	public:
		virtual ~IWorldProvider() = default;
		virtual std::vector<ActorSnapshot> CaptureLoadedActors() = 0;
		virtual std::optional<ActorSnapshot> CaptureActor(FormID ref) = 0;
		virtual std::vector<FormID> GetKeywords(FormID form) = 0;  // sorted
		virtual std::vector<std::pair<FormID, std::int32_t>> GetInventory(FormID container) = 0;
		// World-level facts: world.cell, world.location, world.weather, world.hour, player.level ...
		virtual void CaptureWorldFacts(FactSet& out) = 0;
	};

	// Adjusts the game's Papyrus time budget (backlog relief, phase 2d). Main thread only.
	class IVMTuning
	{
	public:
		virtual ~IVMTuning() = default;
		// Raises the budget to at least these values (never lowers). False + reason if unavailable.
		virtual bool RaisePapyrusBudget(float updateMs, float taskletMs, std::string& error) = 0;
		// While raised: raises again if another mod changed a value. True if one had.
		virtual bool HoldPapyrusBudget() = 0;
		// Notes the current values (about once a second), to show whether another mod changes them.
		virtual void SamplePapyrusBudget() = 0;
		// The current values, for reports ("" if unknown). Any thread.
		virtual std::string PapyrusBudget() = 0;
		// Puts back the values from before the raise, or leaves what another mod has
		// written since. No-op if nothing was raised.
		virtual void RestorePapyrusBudget() = 0;
	};

	enum class VMInspectResult : std::uint8_t
	{
		Ok,
		Busy,        // the VM was using its queue; try again later
		Unavailable  // never works here (see the reason)
	};

	// Read-only look inside the Papyrus VM. Called on the VM's thread, from its statistics event.
	class IVMInspector
	{
	public:
		virtual ~IVMInspector() = default;
		// Counts the calls waiting in the VM's queue per script and function, and the
		// suspended stacks per object they wait for.
		virtual VMInspectResult ReadWaitingCalls(WaitingCallSample& out, std::string& error) = 0;
		// Counts the scripts about to get a slice of this frame, per script and function.
		virtual VMInspectResult ReadActiveScripts(ActiveScriptSample&, std::string& error)
		{
			error = "not supported on this platform";
			return VMInspectResult::Unavailable;
		}
	};

	// Everything the runtime needs from its host.
	struct PlatformServices
	{
		IPapyrusSink* papyrus{ nullptr };
		IMainThreadScheduler* scheduler{ nullptr };
		IFormResolver* forms{ nullptr };
		IWorldProvider* world{ nullptr };
		IVMTuning* vmTuning{ nullptr };  // optional
		IVMInspector* vmInspector{ nullptr };  // optional
	};
}
