#pragma once
// F4SE implementations of the core's platform interfaces.

#include "rff/BacklogRelief.h"  // BudgetSlot
#include "rff/Platform.h"

namespace rff::f4se
{
	// Global runtime instance owned by the plugin.
	Runtime& GetRuntime();
	bool HasRuntime();

	class TaskScheduler final : public IMainThreadScheduler
	{
	public:
		void Post(std::function<void()> fn) override;
	};

	class PapyrusSink final : public IPapyrusSink
	{
	public:
		DeliveryResult Deliver(const Delivery& d) override;
	};

	class FormResolver final : public IFormResolver
	{
	public:
		std::optional<FormID> Resolve(std::string_view plugin, std::uint32_t localID) const override;
		std::optional<std::int32_t> LoadOrderOf(std::string_view plugin) const override;
		std::optional<FormID> ResolveEditorID(std::string_view edid) const override;
		std::optional<std::string> PluginNameOf(FormID id) const override;
	};

	// Backlog relief: the game's [Papyrus] fUpdateBudgetMS / fExtraTaskletBudgetMS.
	// Only the main INI collection is used (never Fallout4Prefs.ini), so a raised
	// value is never written back to the user's settings files.
	class VMTuning final : public IVMTuning
	{
	public:
		bool RaisePapyrusBudget(float updateMs, float taskletMs, std::string& error) override;
		bool HoldPapyrusBudget() override;
		void SamplePapyrusBudget() override;
		std::string PapyrusBudget() override;
		void RestorePapyrusBudget() override;

	private:
		void ResolveLocked();

		std::mutex _mutex;  // reports read the values from other threads
		RE::Setting* _update{ nullptr };
		RE::Setting* _tasklet{ nullptr };
		BudgetSlot _updateSlot;
		BudgetSlot _taskletSlot;
		bool _resolved{ false };
		float _lowest{ 0.0f };   // fUpdateBudgetMS seen while RFF wasn't raising it
		float _highest{ 0.0f };
	};

	// Backlog census (VMInspector.cpp).
	class VMInspector final : public IVMInspector
	{
	public:
		VMInspectResult ReadWaitingCalls(WaitingCallSample& out, std::string& error) override;
		VMInspectResult ReadActiveScripts(ActiveScriptSample& out, std::string& error) override;
	};

	class WorldProvider final : public IWorldProvider
	{
	public:
		std::vector<ActorSnapshot> CaptureLoadedActors() override;
		std::optional<ActorSnapshot> CaptureActor(FormID ref) override;
		std::vector<FormID> GetKeywords(FormID form) override;
		std::vector<std::pair<FormID, std::int32_t>> GetInventory(FormID container) override;
		void CaptureWorldFacts(FactSet& out) override;
	};

	// Engine helpers shared by the adapter.
	template <class T = RE::TESForm>
	T* LookupForm(FormID id)
	{
		auto* form = id ? RE::TESForm::GetFormByID(id) : nullptr;
		if constexpr (std::is_same_v<T, RE::TESForm>) {
			return form;
		} else {
			return form ? form->As<T>() : nullptr;
		}
	}

	inline FormID IdOf(const RE::TESForm* f) { return f ? f->GetFormID() : 0; }

	bool FillActorSnapshot(RE::Actor* actor, RE::Actor* player, ActorSnapshot& out);
}
