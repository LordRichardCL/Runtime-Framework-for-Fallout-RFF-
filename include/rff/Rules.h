#pragma once
// Runtime Rule Engine: data-driven "when <conditions> then <actions>" rules.
//
// Rules come from three places, all merged at runtime without ESP conflicts:
//   * JSON / CSV files in Data/F4SE/Plugins/RuntimeFramework/Rules
//   * Papyrus (RFF:Rules.RegisterRuleJson)
//   * native plugins such as the Multiplexer (C API)
//
// Merging is load-order aware: rules are keyed by id, and when two sources
// define the same id the one whose plugin loads later wins (ties: later
// registration wins). A rule with "disabled": true is a tombstone that removes
// a lower-priority definition, which is how patches turn rules off.
//
// Evaluation is lock-free against an immutable index snapshot, so it can run on
// worker threads; action execution happens on the main thread.

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "rff/Event.h"
#include "rff/Json.h"
#include "rff/Platform.h"

namespace rff
{
	enum class CompareOp : std::uint8_t
	{
		Eq,
		Ne,
		Lt,
		Le,
		Gt,
		Ge,
		Contains,     // multi-valued fact contains operand
		NotContains,
		In,           // fact value is one of operands
		NotIn,
		Exists,
		Missing
	};

	[[nodiscard]] std::optional<CompareOp> ParseCompareOp(std::string_view s) noexcept;
	[[nodiscard]] std::string_view CompareOpName(CompareOp op) noexcept;

	struct Condition
	{
		enum class Kind : std::uint8_t
		{
			Compare,
			All,
			Any,
			Not,
			Chance
		};

		Kind kind{ Kind::All };
		std::string fact;
		CompareOp op{ CompareOp::Eq };
		std::vector<Value> operands;
		float chance{ 1.0f };
		std::vector<Condition> children;

		[[nodiscard]] bool Evaluate(const FactSet& facts, std::mt19937& rng) const;
		[[nodiscard]] std::string Describe() const;
	};

	struct RuleAction
	{
		std::string name;
		std::vector<std::pair<std::string, Value>> params;

		// Parameter lookup. String values beginning with '$' are fact references:
		// "$subject.ref" resolves against the evaluation's FactSet.
		[[nodiscard]] Value Param(std::string_view key, const FactSet& facts, Value def = {}) const;
		[[nodiscard]] bool Has(std::string_view key) const;
	};

	struct Rule
	{
		std::string id;
		std::string domain;
		std::optional<EventType> trigger;  // auto-evaluated when this event fires
		std::int32_t priority{ 0 };        // higher first
		bool exclusive{ false };           // stop evaluating lower-priority rules in this domain
		bool disabled{ false };            // tombstone
		std::string plugin;                // source plugin for load-order merging
		std::int32_t loadOrder{ 0 };
		std::string origin;                // file name / "papyrus" / "api" (diagnostics)
		Condition when;
		std::vector<RuleAction> then;
		std::uint64_t registration{ 0 };
	};

	using RulePtr = std::shared_ptr<const Rule>;

	struct RuleActionContext
	{
		const Rule& rule;
		const RuleAction& action;
		const FactSet& facts;
		FormID subject{ 0 };
		FormID target{ 0 };
	};

	class ActionRegistry
	{
	public:
		using Handler = std::function<bool(const RuleActionContext&)>;

		void Register(std::string name, Handler h);
		[[nodiscard]] bool Has(std::string_view name) const;
		// Returns false if unknown or the handler failed.
		bool Execute(const RuleActionContext& ctx) const;
		[[nodiscard]] std::vector<std::string> Names() const;

	private:
		mutable std::mutex _mutex;
		std::unordered_map<std::string, Handler> _handlers;  // lower-case names
	};

	class RuleEngine
	{
	public:
		enum class AddResult
		{
			Added,
			Overrode,   // replaced a lower-priority definition
			Shadowed,   // an existing higher-priority definition was kept
			Tombstoned, // disabled a rule
			Invalid
		};

		// While one is open, added and removed rules only take effect when it closes:
		// indexing once per rule makes loading thousands of rules slow.
		class Batch
		{
		public:
			explicit Batch(RuleEngine& engine);
			~Batch();
			Batch(const Batch&) = delete;
			Batch& operator=(const Batch&) = delete;

		private:
			RuleEngine& _engine;
		};

		AddResult Add(Rule rule);
		bool Remove(std::string_view id);
		std::size_t RemoveByOrigin(std::string_view origin);
		void Clear();

		// Matching rules for a domain in priority order (exclusive rules cut the list).
		[[nodiscard]] std::vector<RulePtr> Evaluate(std::string_view domain, const FactSet& facts, std::mt19937& rng) const;
		[[nodiscard]] std::vector<RulePtr> Evaluate(std::string_view domain, const FactSet& facts) const;
		[[nodiscard]] std::vector<RulePtr> EvaluateTrigger(EventType trigger, const FactSet& facts, std::mt19937& rng) const;

		// Evaluate + execute all actions of matched rules. Main thread.
		struct ExecResult
		{
			std::size_t matched{ 0 };
			std::size_t actionsRun{ 0 };
			std::size_t actionsFailed{ 0 };
		};
		ExecResult Execute(const std::vector<RulePtr>& matched, const FactSet& facts, const ActionRegistry& actions, FormID subject, FormID target) const;

		[[nodiscard]] bool HasTrigger(EventType t) const noexcept;
		[[nodiscard]] RulePtr Find(std::string_view id) const;
		[[nodiscard]] std::size_t Count() const;
		[[nodiscard]] std::vector<RulePtr> All() const;
		[[nodiscard]] std::uint64_t OverrideCount() const noexcept { return _overrides; }

	private:
		struct Index
		{
			std::unordered_map<std::string, std::vector<RulePtr>> byDomain;   // lower-case domain
			std::array<std::vector<RulePtr>, kEventTypeCount> byTrigger;
		};

		void Rebuild();  // caller holds _mutex; put off while a Batch is open
		[[nodiscard]] std::shared_ptr<const Index> Snapshot() const;
		static std::vector<RulePtr> Match(const std::vector<RulePtr>& rules, const FactSet& facts, std::mt19937& rng);

		mutable std::mutex _mutex;
		std::unordered_map<std::string, RulePtr> _byId;  // lower-case id -> winning definition (may be tombstone)
		std::shared_ptr<const Index> _index{ std::make_shared<Index>() };
		std::array<std::atomic<bool>, kEventTypeCount> _hasTrigger{};
		std::uint64_t _registrations{ 0 };
		std::uint64_t _overrides{ 0 };
		int _batches{ 0 };      // open Batch objects
		bool _stale{ false };   // changed while a Batch was open
	};

	// ----------------------------------------------------------------- loading

	struct RuleLoadReport
	{
		std::size_t added{ 0 };
		std::size_t overrode{ 0 };
		std::size_t shadowed{ 0 };
		std::size_t tombstoned{ 0 };
		std::size_t skipped{ 0 };  // invalid or referencing missing plugins
		std::vector<std::string> errors;

		void Merge(const RuleLoadReport& o);
		[[nodiscard]] std::string Summary() const;
	};

	class RuleLoader
	{
	public:
		RuleLoader(RuleEngine& engine, const IFormResolver* forms) : _engine(engine), _forms(forms) {}

		// `origin` is used for diagnostics and RemoveByOrigin (hot reload).
		RuleLoadReport LoadJson(std::string_view text, std::string_view origin, std::string_view defaultPlugin = {});
		RuleLoadReport LoadCsv(std::string_view text, std::string_view origin, std::string_view defaultPlugin = {});
		RuleLoadReport LoadFile(const std::filesystem::path& path);
		RuleLoadReport LoadDirectory(const std::filesystem::path& dir);  // *.json and *.csv, sorted by name

		// Value parsing shared with Papyrus/C API: "Plugin.esp|0x800", "@EditorID",
		// numbers, true/false, quoted strings. Returns nullopt for unresolved forms.
		std::optional<Value> ParseScalar(std::string_view text, std::string* error = nullptr) const;
		std::optional<Value> FromJson(const json::Value& v, std::string* error = nullptr) const;

	private:
		bool BuildRule(const json::Value& obj, std::string_view origin, std::string_view plugin, Rule& out, std::string& error) const;
		bool BuildCondition(const json::Value& v, Condition& out, std::string& error) const;
		bool ParseCsvCondition(std::string_view text, Condition& out, std::string& error) const;
		bool ParseCsvActions(std::string_view text, std::vector<RuleAction>& out, std::string& error) const;
		void Apply(Rule rule, RuleLoadReport& report);

		RuleEngine& _engine;
		const IFormResolver* _forms;
	};

	// Parses one CSV line honoring quotes ("a,b" and "" escapes).
	[[nodiscard]] std::vector<std::string> ParseCsvLine(std::string_view line);
}
