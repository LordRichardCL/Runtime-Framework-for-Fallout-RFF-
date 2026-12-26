#include "Platform.h"

#include "Compat.h"

namespace rff::f4se
{
	// ================================================================ scheduler

	void TaskScheduler::Post(std::function<void()> fn)
	{
		if (auto* tasks = F4SE::GetTaskInterface()) {
			tasks->AddTask(std::move(fn));  // runs on the main thread next frame
		}
	}

	// ============================================================ Papyrus sink

	namespace
	{
		RE::BSScript::IVirtualMachine* VM()
		{
			auto* game = RE::GameVM::GetSingleton();
			return game ? game->GetVM().get() : nullptr;
		}

		// Papyrus Form argument from a FormID (None if it no longer exists).
		RE::TESForm* F(FormID id) { return LookupForm(id); }

		// Interned script name -> BSFixedString, cached (BSFixedString construction hashes).
		const RE::BSFixedString& ScriptName(std::uint32_t id)
		{
			static std::mutex mutex;
			static std::unordered_map<std::uint32_t, RE::BSFixedString> cache;
			std::lock_guard lock(mutex);
			auto it = cache.find(id);
			if (it == cache.end()) {
				it = cache.emplace(id, RE::BSFixedString(ScriptNames::Name(id))).first;
			}
			return it->second;
		}
	}

	DeliveryResult PapyrusSink::Deliver(const Delivery& d)
	{
		auto* vm = VM();
		if (!vm) {
			return DeliveryResult::Failed;
		}
		auto& policy = vm->GetObjectHandlePolicy();

		// Distinguish "object deleted" from "object exists but is not bound right now".
		// The low 32 bits of a form handle are the FormID.  VERIFY-IN-GAME: unloaded refs must read as Skipped, deleted ones as Gone
		const auto formID = static_cast<FormID>(d.receiver.handle & 0xFFFFFFFFull);
		if (!policy.IsHandleObjectAvailable(d.receiver.handle)) {
			return LookupForm(formID) ? DeliveryResult::Skipped : DeliveryResult::ReceiverGone;
		}

		const auto& script = ScriptName(d.receiver.script);
		bool ok = false;
		switch (d.kind) {
		case DeliveryKind::Event:
			{
				const auto type = d.event.type == EventType::Custom ? d.tag : std::string(EventTypeName(d.event.type));
				ok = vm->DispatchMethodCall(d.receiver.handle, script, "OnRuntimeEvent"sv, nullptr,
					RE::BSFixedString(type), F(d.event.source), F(d.event.target), F(d.event.object),
					d.event.value, d.event.count, static_cast<std::int32_t>(d.event.aux));
				break;
			}
		case DeliveryKind::TaskComplete:
			ok = vm->DispatchMethodCall(d.receiver.handle, script, "OnRuntimeTaskComplete"sv, nullptr, d.id, d.result);
			break;
		case DeliveryKind::Timer:
			ok = vm->DispatchMethodCall(d.receiver.handle, script, "OnRuntimeTimer"sv, nullptr, d.id);
			break;
		case DeliveryKind::Rule:
			ok = vm->DispatchMethodCall(d.receiver.handle, script, "OnRuntimeRule"sv, nullptr,
				RE::BSFixedString(d.tag), F(d.event.source), F(d.event.target), d.event.value, d.event.count);
			break;
		}
		return ok ? DeliveryResult::Ok : DeliveryResult::Failed;
	}

	// =========================================================== form resolver

	namespace
	{
		const RE::TESFile* FindPlugin(std::string_view name)
		{
			auto* dh = RE::TESDataHandler::GetSingleton();
			return dh ? dh->LookupModByName(name) : nullptr;
		}

		bool IsLight(const RE::TESFile* file)
		{
			return file->IsLight();
		}
	}

	std::optional<FormID> FormResolver::Resolve(std::string_view plugin, std::uint32_t localID) const
	{
		const auto* file = FindPlugin(plugin);
		if (!file || file->GetCompileIndex() == 0xFF) {
			return std::nullopt;
		}
		FormID id;
		if (IsLight(file)) {
			id = 0xFE000000u | (static_cast<FormID>(file->GetSmallFileCompileIndex()) << 12) | (localID & 0xFFF);
		} else {
			id = (static_cast<FormID>(file->GetCompileIndex()) << 24) | (localID & 0xFFFFFF);
		}
		return LookupForm(id) ? std::optional<FormID>(id) : std::nullopt;
	}

	std::optional<std::int32_t> FormResolver::LoadOrderOf(std::string_view plugin) const
	{
		const auto* file = FindPlugin(plugin);
		if (!file || file->GetCompileIndex() == 0xFF) {
			return std::nullopt;
		}
		// Light plugins sort after every full plugin, in their own order.
		return IsLight(file) ? 0x100 + static_cast<std::int32_t>(file->GetSmallFileCompileIndex())
		                     : static_cast<std::int32_t>(file->GetCompileIndex());
	}

	std::optional<FormID> FormResolver::ResolveEditorID(std::string_view edid) const
	{
		// Fallout 4 only retains editor IDs for some form types at runtime.
		auto* form = RE::TESForm::GetFormByEditorID(RE::BSFixedString(edid));
		return form ? std::optional<FormID>(form->GetFormID()) : std::nullopt;
	}

	std::optional<std::string> FormResolver::PluginNameOf(FormID id) const
	{
		// The top byte of a FormID is the plugin's compile index (0xFE = light plugin,
		// whose index sits in bits 12-23; 0xFF = created at runtime). A plain read of
		// the data handler's compiled file list: no relocation, same on both runtimes.
		const auto index = id >> 24;
		if (index == 0xFF) {
			return std::string("created in game");
		}
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			return std::nullopt;
		}
		const auto& files = dh->compiledFileCollection;
		const RE::TESFile* file = nullptr;
		if (index == 0xFE) {
			const auto light = (id >> 12) & 0xFFF;
			if (light < files.smallFiles.size()) {
				file = files.smallFiles[light];
			}
		} else if (index < files.files.size()) {
			file = files.files[index];
		}
		return file ? std::optional<std::string>(std::string(file->GetFilename())) : std::nullopt;
	}

	// ========================================================== world provider

	namespace
	{
		void CollectKeywords(RE::TESForm* form, std::vector<FormID>& out)
		{
			if (!form) {
				return;
			}
			if (auto* kwForm = form->As<RE::BGSKeywordForm>()) {
				for (std::uint32_t i = 0; i < kwForm->numKeywords; ++i) {
					if (auto* kw = kwForm->keywords[i]) {
						out.push_back(kw->GetFormID());
					}
				}
			}
		}

		float Distance(const RE::NiPoint3& a, const RE::NiPoint3& b)
		{
			const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
			return std::sqrt(dx * dx + dy * dy + dz * dz);
		}
	}

	bool FillActorSnapshot(RE::Actor* actor, RE::Actor* player, ActorSnapshot& out)
	{
		if (!actor) {
			return false;
		}
		out.ref = actor->GetFormID();
		auto* base = compat::GetActorBase(actor);
		out.base = IdOf(base);
		out.race = IdOf(actor->race);
		out.cell = IdOf(actor->parentCell);
		const auto pos = actor->GetPosition();
		out.x = pos.x;
		out.y = pos.y;
		out.z = pos.z;
		out.isPlayer = actor == player;
		out.distanceToPlayer = player ? Distance(pos, player->GetPosition()) : 0.0f;
		out.level = actor->GetLevel();
		out.dead = actor->IsDead(true);
		out.inCombat = actor->IsInCombat();
		out.hostileToPlayer = player && actor != player && actor->GetHostileToActor(player);
		if (const auto* avs = RE::ActorValue::GetSingleton(); avs && avs->health) {
			const float base_ = actor->GetPermanentActorValue(*avs->health);
			const float cur = actor->GetActorValue(*avs->health);
			out.healthPct = base_ > 0.0f ? std::clamp(cur / base_, 0.0f, 1.0f) : 0.0f;
		}
		out.keywords.clear();
		CollectKeywords(base, out.keywords);
		CollectKeywords(actor->race, out.keywords);
		std::sort(out.keywords.begin(), out.keywords.end());
		out.keywords.erase(std::unique(out.keywords.begin(), out.keywords.end()), out.keywords.end());
		out.factions.clear();
		if (base) {
			for (const auto& rank : base->factions) {
				if (rank.faction) {
					out.factions.push_back(rank.faction->GetFormID());
				}
			}
			std::sort(out.factions.begin(), out.factions.end());
		}
		return true;
	}

	std::vector<ActorSnapshot> WorldProvider::CaptureLoadedActors()
	{
		std::vector<ActorSnapshot> out;
		auto* lists = RE::ProcessLists::GetSingleton();
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!lists) {
			return out;
		}
		out.reserve(lists->highActorHandles.size() + 1);
		for (auto& handle : lists->highActorHandles) {
			if (auto actor = handle.get()) {
				ActorSnapshot s;
				if (FillActorSnapshot(actor.get(), player, s)) {
					out.push_back(std::move(s));
				}
			}
		}
		return out;
	}

	std::optional<ActorSnapshot> WorldProvider::CaptureActor(FormID ref)
	{
		auto* actor = LookupForm<RE::Actor>(ref);
		ActorSnapshot s;
		if (!FillActorSnapshot(actor, RE::PlayerCharacter::GetSingleton(), s)) {
			return std::nullopt;
		}
		return s;
	}

	std::vector<FormID> WorldProvider::GetKeywords(FormID id)
	{
		std::vector<FormID> out;
		auto* form = LookupForm(id);
		if (auto* ref = form ? form->As<RE::TESObjectREFR>() : nullptr) {
			CollectKeywords(ref->GetObjectReference(), out);
		} else {
			CollectKeywords(form, out);
		}
		return out;
	}

	std::vector<std::pair<FormID, std::int32_t>> WorldProvider::GetInventory(FormID container)
	{
		std::vector<std::pair<FormID, std::int32_t>> out;
		auto* ref = LookupForm<RE::TESObjectREFR>(container);
		if (!ref || !ref->inventoryList) {
			return out;
		}
		const RE::BSAutoReadLock lock{ ref->inventoryList->rwLock };
		for (const auto& item : ref->inventoryList->data) {
			std::int32_t count = 0;
			for (auto* stack = item.stackData.get(); stack; stack = stack->nextStack.get()) {
				count += static_cast<std::int32_t>(stack->count);
			}
			if (item.object && count > 0) {
				out.emplace_back(item.object->GetFormID(), count);
			}
		}
		return out;
	}

	void WorldProvider::CaptureWorldFacts(FactSet& out)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (player) {
			out.Set("player.ref", FormRef{ player->GetFormID() });
			out.Set("player.level", static_cast<std::int32_t>(player->GetLevel()));
			out.Set("world.cell", FormRef{ IdOf(player->parentCell) });
			out.Set("world.interior", player->parentCell && player->parentCell->IsInterior());
			if (auto* loc = player->GetCurrentLocation()) {
				out.Set("world.location", FormRef{ loc->GetFormID() });
				std::vector<FormID> kws;
				CollectKeywords(loc, kws);
				for (auto k : kws) {
					out.Add("world.location.keywords", FormRef{ k });
				}
			}
		}
		if (auto* sky = compat::GetSky()) {
			out.Set("world.weather", FormRef{ IdOf(sky->currentWeather) });
		}
		if (auto* cal = RE::Calendar::GetSingleton()) {
			if (cal->gameHour) {
				out.Set("world.hour", cal->gameHour->GetValue());
			}
			if (cal->gameDaysPassed) {
				out.Set("world.day", static_cast<std::int32_t>(cal->gameDaysPassed->GetValue()));
			}
		}
	}

	// ===================================================== backlog relief (2d)

	namespace
	{
		RE::Setting* FindPapyrusFloat(std::string_view key)
		{
			auto* ini = RE::INISettingCollection::GetSingleton();
			auto* s = ini ? ini->GetSetting(key) : nullptr;
			return s && s->GetType() == RE::Setting::SETTING_TYPE::kFloat ? s : nullptr;
		}
	}

	void VMTuning::ResolveLocked()
	{
		if (_resolved) {
			return;
		}
		_resolved = true;
		_update = FindPapyrusFloat("fUpdateBudgetMS:Papyrus");
		_tasklet = FindPapyrusFloat("fExtraTaskletBudgetMS:Papyrus");
	}

	void VMTuning::SamplePapyrusBudget()
	{
		std::lock_guard lock(_mutex);
		ResolveLocked();
		if (!_update || _updateSlot.Active()) {
			return;
		}
		const float v = _update->GetFloat();
		_lowest = _highest == 0.0f ? v : std::min(_lowest, v);
		_highest = std::max(_highest, v);
	}

	std::string VMTuning::PapyrusBudget()
	{
		std::lock_guard lock(_mutex);
		ResolveLocked();
		const auto show = [](const RE::Setting* s) { return s ? std::format("{:.2f}", s->GetFloat()) : std::string("not found"); };
		return std::format("fUpdateBudgetMS={} fExtraTaskletBudgetMS={}{}{}", show(_update), show(_tasklet),
			_updateSlot.Active() || _taskletSlot.Active() ? " (raised by backlog relief)" : "",
			_highest > _lowest ? std::format(" | without RFF's raise, fUpdateBudgetMS moved between {:.2f} and {:.2f} this session: another mod changes it", _lowest, _highest) : std::string());
	}

	bool VMTuning::RaisePapyrusBudget(float updateMs, float taskletMs, std::string& error)
	{
		std::lock_guard lock(_mutex);
		ResolveLocked();
		if (!_update && !_tasklet) {
			error = "fUpdateBudgetMS:Papyrus / fExtraTaskletBudgetMS:Papyrus not found";
			return false;
		}
		const float update = _update ? _update->GetFloat() : 0.0f;
		const float tasklet = _tasklet ? _tasklet->GetFloat() : 0.0f;
		// Never lower what is set now. If it already meets the relief values, there is
		// nothing to do: say so instead of claiming a raise.
		if (!(_update && updateMs > update) && !(_tasklet && taskletMs > tasklet)) {
			error = std::format("your [Papyrus] budget is already {:.1f}/{:.1f} ms, at or above the relief values {:.1f}/{:.1f} ms; nothing to raise",
				update, tasklet, updateMs, taskletMs);
			return false;
		}
		log::info("Stabilization: Papyrus budget before the raise: {:.2f}/{:.2f} ms", update, tasklet);
		if (_update) {
			_update->SetFloat(_updateSlot.Raise(update, updateMs));
		}
		if (_tasklet) {
			_tasklet->SetFloat(_taskletSlot.Raise(tasklet, taskletMs));
		}
		return true;
	}

	bool VMTuning::HoldPapyrusBudget()
	{
		std::lock_guard lock(_mutex);
		bool changed = false;
		const auto hold = [&](RE::Setting* s, BudgetSlot& slot) {
			if (const auto v = s ? slot.Hold(s->GetFloat()) : std::nullopt) {
				s->SetFloat(*v);
				changed = true;
			}
		};
		hold(_update, _updateSlot);
		hold(_tasklet, _taskletSlot);
		return changed;
	}

	void VMTuning::RestorePapyrusBudget()
	{
		std::lock_guard lock(_mutex);
		const auto restore = [](RE::Setting* s, BudgetSlot& slot) {
			if (const auto v = s ? slot.Restore(s->GetFloat()) : std::nullopt) {
				s->SetFloat(*v);
			}
		};
		restore(_update, _updateSlot);
		restore(_tasklet, _taskletSlot);
	}
}
