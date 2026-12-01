#pragma once
// Dual-runtime replacements for CommonLibF4 accessors whose upstream
// relocation only carries the OG (1.10.163) address. Calling those on
// Next-Gen would jump into unrelated code, so every such call goes through here.
//
// NG IDs come from libxse/commonlibf4 (NG-only fork); they share the Address
// Library lineage with alandtse's dual IDs (e.g. TESDeathEvent 2201833,
// Actor::GetLevel 2229734 match in both), which is how they were cross-checked.

namespace rff::f4se::compat
{
	// RE::Sky::GetSingleton() upstream: REL::ID(484694) only.
	inline RE::Sky* GetSky()
	{
		using func_t = RE::Sky* (*)();
		static REL::Relocation<func_t> func{ REL::RelocationID(484694, 2192448) };
		return func();
	}

	// RE::Actor::GetNPC() upstream: REL::ID(1482717) only. The base object is a
	// plain member read, so no relocation is needed at all.
	inline RE::TESNPC* GetActorBase(const RE::Actor* actor)
	{
		auto* base = actor ? actor->GetObjectReference() : nullptr;
		return base ? base->As<RE::TESNPC>() : nullptr;
	}
}
