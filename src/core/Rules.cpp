#include "rff/Rules.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>

#include "rff/Log.h"

namespace rff
{
	// ================================================================ FactSet

	void FactSet::Set(std::string key, Value v)
	{
		for (auto& [k, vals] : _facts) {
			if (IEquals(k, key)) {
				vals.assign(1, std::move(v));
				return;
			}
		}
		_facts.emplace_back(std::move(key), std::vector<Value>{ std::move(v) });
	}

	void FactSet::Add(std::string key, Value v)
	{
		for (auto& [k, vals] : _facts) {
			if (IEquals(k, key)) {
				vals.push_back(std::move(v));
				return;
			}
		}
		_facts.emplace_back(std::move(key), std::vector<Value>{ std::move(v) });
	}

	const std::vector<Value>* FactSet::Find(std::string_view key) const
	{
		for (const auto& [k, vals] : _facts) {
			if (IEquals(k, key)) {
				return &vals;
			}
		}
		return nullptr;
	}

	Value FactSet::Get(std::string_view key) const
	{
		const auto* v = Find(key);
		return v && !v->empty() ? v->front() : Value{};
	}

	void FactSet::Merge(const FactSet& other, std::string_view prefix)
	{
		for (const auto& [k, vals] : other._facts) {
			const auto key = prefix.empty() ? k : std::string(prefix) + "." + k;
			for (const auto& v : vals) {
				Add(key, v);
			}
		}
	}

	void FactSet::AddActor(std::string_view prefix, const ActorSnapshot& a)
	{
		const std::string p(prefix);
		Set(p + ".ref", FormRef{ a.ref });
		Set(p + ".base", FormRef{ a.base });
		Set(p + ".race", FormRef{ a.race });
		Set(p + ".cell", FormRef{ a.cell });
		Set(p + ".level", a.level);
		Set(p + ".healthPct", a.healthPct);
		Set(p + ".dead", a.dead);
		Set(p + ".inCombat", a.inCombat);
		Set(p + ".hostile", a.hostileToPlayer);
		Set(p + ".isPlayer", a.isPlayer);
		Set(p + ".distance", a.distanceToPlayer);
		for (auto k : a.keywords) {
			Add(p + ".keywords", FormRef{ k });
		}
		for (auto f : a.factions) {
			Add(p + ".factions", FormRef{ f });
		}
	}

	// ============================================================== Condition

	std::optional<CompareOp> ParseCompareOp(std::string_view s) noexcept
	{
		static constexpr std::pair<std::string_view, CompareOp> table[] = {
			{ "==", CompareOp::Eq }, { "=", CompareOp::Eq }, { "eq", CompareOp::Eq },
			{ "!=", CompareOp::Ne }, { "<>", CompareOp::Ne }, { "ne", CompareOp::Ne },
			{ "<", CompareOp::Lt }, { "lt", CompareOp::Lt },
			{ "<=", CompareOp::Le }, { "le", CompareOp::Le },
			{ ">", CompareOp::Gt }, { "gt", CompareOp::Gt },
			{ ">=", CompareOp::Ge }, { "ge", CompareOp::Ge },
			{ "contains", CompareOp::Contains }, { "has", CompareOp::Contains },
			{ "notcontains", CompareOp::NotContains }, { "!contains", CompareOp::NotContains }, { "lacks", CompareOp::NotContains },
			{ "in", CompareOp::In }, { "notin", CompareOp::NotIn }, { "!in", CompareOp::NotIn },
			{ "exists", CompareOp::Exists }, { "missing", CompareOp::Missing },
		};
		s = Trim(s);
		for (const auto& [name, op] : table) {
			if (IEquals(name, s)) {
				return op;
			}
		}
		return std::nullopt;
	}

	std::string_view CompareOpName(CompareOp op) noexcept
	{
		switch (op) {
		case CompareOp::Eq:
			return "==";
		case CompareOp::Ne:
			return "!=";
		case CompareOp::Lt:
			return "<";
		case CompareOp::Le:
			return "<=";
		case CompareOp::Gt:
			return ">";
		case CompareOp::Ge:
			return ">=";
		case CompareOp::Contains:
			return "contains";
		case CompareOp::NotContains:
			return "notContains";
		case CompareOp::In:
			return "in";
		case CompareOp::NotIn:
			return "notIn";
		case CompareOp::Exists:
			return "exists";
		case CompareOp::Missing:
			return "missing";
		}
		return "?";
	}

	bool Condition::Evaluate(const FactSet& facts, std::mt19937& rng) const
	{
		switch (kind) {
		case Kind::All:
			return std::all_of(children.begin(), children.end(), [&](const Condition& c) { return c.Evaluate(facts, rng); });
		case Kind::Any:
			return std::any_of(children.begin(), children.end(), [&](const Condition& c) { return c.Evaluate(facts, rng); });
		case Kind::Not:
			return !children.empty() && !children.front().Evaluate(facts, rng);
		case Kind::Chance:
			return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < chance;
		case Kind::Compare:
			break;
		}

		const auto* vals = facts.Find(fact);
		const bool present = vals && !vals->empty();
		switch (op) {
		case CompareOp::Exists:
			return present;
		case CompareOp::Missing:
			return !present;
		case CompareOp::Contains:
			return present && std::all_of(operands.begin(), operands.end(), [&](const Value& o) {
				return std::find(vals->begin(), vals->end(), o) != vals->end();
			});
		case CompareOp::NotContains:
			return !present || std::none_of(operands.begin(), operands.end(), [&](const Value& o) {
				return std::find(vals->begin(), vals->end(), o) != vals->end();
			});
		case CompareOp::In:
			return present && std::find(operands.begin(), operands.end(), vals->front()) != operands.end();
		case CompareOp::NotIn:
			return !present || std::find(operands.begin(), operands.end(), vals->front()) == operands.end();
		default:
			break;
		}

		if (operands.empty()) {
			return false;
		}
		if (!present) {
			return op == CompareOp::Ne;
		}
		const int c = vals->front().Compare(operands.front());
		switch (op) {
		case CompareOp::Eq:
			return c == 0;
		case CompareOp::Ne:
			return c != 0;
		case CompareOp::Lt:
			return c < 0;
		case CompareOp::Le:
			return c <= 0;
		case CompareOp::Gt:
			return c > 0;
		case CompareOp::Ge:
			return c >= 0;
		default:
			return false;
		}
	}

	std::string Condition::Describe() const
	{
		auto join = [&](std::string_view sep) {
			std::string s = "(";
			for (std::size_t i = 0; i < children.size(); ++i) {
				if (i) {
					s += sep;
				}
				s += children[i].Describe();
			}
			return s + ")";
		};
		switch (kind) {
		case Kind::All:
			return children.empty() ? "true" : join(" && ");
		case Kind::Any:
			return join(" || ");
		case Kind::Not:
			return "!" + (children.empty() ? std::string("?") : children.front().Describe());
		case Kind::Chance:
			return std::format("chance({})", chance);
		case Kind::Compare:
			{
				std::string s = std::format("{} {}", fact, CompareOpName(op));
				for (const auto& o : operands) {
					s += " " + o.AsString();
				}
				return s;
			}
		}
		return "?";
	}

	// ============================================================= RuleAction

	Value RuleAction::Param(std::string_view key, const FactSet& facts, Value def) const
	{
		for (const auto& [k, v] : params) {
			if (!IEquals(k, key)) {
				continue;
			}
			if (v.GetKind() == Value::Kind::String) {
				const auto s = v.AsString();
				if (s.size() > 1 && s.front() == '$') {
					auto resolved = facts.Get(std::string_view(s).substr(1));
					return resolved.IsNone() ? def : resolved;
				}
			}
			return v;
		}
		return def;
	}

	bool RuleAction::Has(std::string_view key) const
	{
		return std::any_of(params.begin(), params.end(), [&](const auto& kv) { return IEquals(kv.first, key); });
	}

	// ========================================================= ActionRegistry

	void ActionRegistry::Register(std::string name, Handler h)
	{
		std::lock_guard lock(_mutex);
		_handlers[ToLower(name)] = std::move(h);
	}

	bool ActionRegistry::Has(std::string_view name) const
	{
		std::lock_guard lock(_mutex);
		return _handlers.contains(ToLower(name));
	}

	bool ActionRegistry::Execute(const RuleActionContext& ctx) const
	{
		Handler h;
		{
			std::lock_guard lock(_mutex);
			const auto it = _handlers.find(ToLower(ctx.action.name));
			if (it == _handlers.end()) {
				log::warn("Rules: rule '{}' uses unknown action '{}'", ctx.rule.id, ctx.action.name);
				return false;
			}
			h = it->second;
		}
		try {
			return h(ctx);
		} catch (const std::exception& ex) {
			log::error("Rules: action '{}' of rule '{}' threw: {}", ctx.action.name, ctx.rule.id, ex.what());
			return false;
		}
	}

	std::vector<std::string> ActionRegistry::Names() const
	{
		std::lock_guard lock(_mutex);
		std::vector<std::string> out;
		for (const auto& [k, v] : _handlers) {
			out.push_back(k);
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	// ============================================================= RuleEngine

	namespace
	{
		bool Beats(const Rule& incoming, const Rule& existing)
		{
			if (incoming.loadOrder != existing.loadOrder) {
				return incoming.loadOrder > existing.loadOrder;
			}
			return incoming.registration > existing.registration;
		}

		thread_local std::mt19937 t_rng{ std::random_device{}() };
	}

	RuleEngine::AddResult RuleEngine::Add(Rule rule)
	{
		if (rule.id.empty() || (rule.domain.empty() && !rule.trigger && !rule.disabled)) {
			return AddResult::Invalid;
		}
		std::lock_guard lock(_mutex);
		rule.registration = ++_registrations;
		const auto key = ToLower(rule.id);
		auto it = _byId.find(key);
		AddResult result;
		if (it == _byId.end()) {
			result = rule.disabled ? AddResult::Tombstoned : AddResult::Added;
			_byId.emplace(key, std::make_shared<const Rule>(std::move(rule)));
		} else if (Beats(rule, *it->second)) {
			++_overrides;
			log::debug("Rules: '{}' from {} overrides definition from {}", rule.id, rule.origin, it->second->origin);
			result = rule.disabled ? AddResult::Tombstoned : AddResult::Overrode;
			it->second = std::make_shared<const Rule>(std::move(rule));
		} else {
			log::debug("Rules: '{}' from {} shadowed by {}", rule.id, rule.origin, it->second->origin);
			return AddResult::Shadowed;
		}
		Rebuild();
		return result;
	}

	bool RuleEngine::Remove(std::string_view id)
	{
		std::lock_guard lock(_mutex);
		if (_byId.erase(ToLower(id)) == 0) {
			return false;
		}
		Rebuild();
		return true;
	}

	std::size_t RuleEngine::RemoveByOrigin(std::string_view origin)
	{
		std::lock_guard lock(_mutex);
		const auto n = std::erase_if(_byId, [&](const auto& kv) { return IEquals(kv.second->origin, origin); });
		if (n) {
			Rebuild();
		}
		return n;
	}

	void RuleEngine::Clear()
	{
		std::lock_guard lock(_mutex);
		_byId.clear();
		Rebuild();
	}

	RuleEngine::Batch::Batch(RuleEngine& engine) :
		_engine(engine)
	{
		std::lock_guard lock(_engine._mutex);
		++_engine._batches;
	}

	RuleEngine::Batch::~Batch()
	{
		std::lock_guard lock(_engine._mutex);
		if (--_engine._batches == 0 && _engine._stale) {
			_engine.Rebuild();
		}
	}

	void RuleEngine::Rebuild()
	{
		_stale = _batches > 0;
		if (_stale) {
			return;
		}
		auto idx = std::make_shared<Index>();
		for (const auto& [id, r] : _byId) {
			if (r->disabled) {
				continue;
			}
			if (!r->domain.empty()) {
				idx->byDomain[ToLower(r->domain)].push_back(r);
			}
			if (r->trigger) {
				idx->byTrigger[static_cast<std::size_t>(*r->trigger)].push_back(r);
			}
		}
		auto order = [](const RulePtr& a, const RulePtr& b) {
			if (a->priority != b->priority) {
				return a->priority > b->priority;
			}
			if (a->loadOrder != b->loadOrder) {
				return a->loadOrder > b->loadOrder;
			}
			return a->id < b->id;
		};
		for (auto& [d, v] : idx->byDomain) {
			std::sort(v.begin(), v.end(), order);
		}
		for (std::size_t i = 0; i < kEventTypeCount; ++i) {
			std::sort(idx->byTrigger[i].begin(), idx->byTrigger[i].end(), order);
			_hasTrigger[i].store(!idx->byTrigger[i].empty(), std::memory_order_relaxed);
		}
		_index = std::move(idx);
	}

	std::shared_ptr<const RuleEngine::Index> RuleEngine::Snapshot() const
	{
		std::lock_guard lock(_mutex);
		return _index;
	}

	std::vector<RulePtr> RuleEngine::Match(const std::vector<RulePtr>& rules, const FactSet& facts, std::mt19937& rng)
	{
		std::vector<RulePtr> out;
		for (const auto& r : rules) {
			if (r->when.Evaluate(facts, rng)) {
				out.push_back(r);
				if (r->exclusive) {
					break;
				}
			}
		}
		return out;
	}

	std::vector<RulePtr> RuleEngine::Evaluate(std::string_view domain, const FactSet& facts, std::mt19937& rng) const
	{
		const auto idx = Snapshot();
		const auto it = idx->byDomain.find(ToLower(domain));
		return it == idx->byDomain.end() ? std::vector<RulePtr>{} : Match(it->second, facts, rng);
	}

	std::vector<RulePtr> RuleEngine::Evaluate(std::string_view domain, const FactSet& facts) const
	{
		return Evaluate(domain, facts, t_rng);
	}

	std::vector<RulePtr> RuleEngine::EvaluateTrigger(EventType trigger, const FactSet& facts, std::mt19937& rng) const
	{
		const auto idx = Snapshot();
		return Match(idx->byTrigger[static_cast<std::size_t>(trigger)], facts, rng);
	}

	RuleEngine::ExecResult RuleEngine::Execute(const std::vector<RulePtr>& matched, const FactSet& facts, const ActionRegistry& actions,
		FormID subject, FormID target) const
	{
		ExecResult r;
		r.matched = matched.size();
		for (const auto& rule : matched) {
			for (const auto& a : rule->then) {
				RuleActionContext ctx{ *rule, a, facts, subject, target };
				if (actions.Execute(ctx)) {
					++r.actionsRun;
				} else {
					++r.actionsFailed;
				}
			}
		}
		return r;
	}

	bool RuleEngine::HasTrigger(EventType t) const noexcept
	{
		return t < EventType::kCount && _hasTrigger[static_cast<std::size_t>(t)].load(std::memory_order_relaxed);
	}

	RulePtr RuleEngine::Find(std::string_view id) const
	{
		std::lock_guard lock(_mutex);
		const auto it = _byId.find(ToLower(id));
		return it == _byId.end() ? nullptr : it->second;
	}

	std::size_t RuleEngine::Count() const
	{
		std::lock_guard lock(_mutex);
		return static_cast<std::size_t>(std::count_if(_byId.begin(), _byId.end(), [](const auto& kv) { return !kv.second->disabled; }));
	}

	std::vector<RulePtr> RuleEngine::All() const
	{
		std::lock_guard lock(_mutex);
		std::vector<RulePtr> out;
		for (const auto& [k, v] : _byId) {
			out.push_back(v);
		}
		std::sort(out.begin(), out.end(), [](const RulePtr& a, const RulePtr& b) { return a->id < b->id; });
		return out;
	}

	// ============================================================== Loading

	void RuleLoadReport::Merge(const RuleLoadReport& o)
	{
		added += o.added;
		overrode += o.overrode;
		shadowed += o.shadowed;
		tombstoned += o.tombstoned;
		skipped += o.skipped;
		errors.insert(errors.end(), o.errors.begin(), o.errors.end());
	}

	std::string RuleLoadReport::Summary() const
	{
		return std::format("{} added, {} overrides, {} shadowed, {} disabled, {} skipped", added, overrode, shadowed, tombstoned, skipped);
	}

	namespace
	{
		bool LooksLikePlugin(std::string_view s)
		{
			if (s.size() < 5) {
				return false;
			}
			const auto ext = ToLower(s.substr(s.size() - 4));
			return ext == ".esm" || ext == ".esp" || ext == ".esl";
		}

		constexpr std::int32_t kUnattributedLoadOrder = -1;
	}

	std::optional<Value> RuleLoader::ParseScalar(std::string_view text, std::string* error) const
	{
		auto s = Trim(text);
		if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
			return Value(s.substr(1, s.size() - 2));
		}
		if (IEquals(s, "true")) {
			return Value(1);
		}
		if (IEquals(s, "false")) {
			return Value(0);
		}
		// Form reference: "Plugin.esp|0x000800" or "0x000800|Plugin.esp"
		if (const auto bar = s.find('|'); bar != std::string_view::npos) {
			auto a = Trim(s.substr(0, bar));
			auto b = Trim(s.substr(bar + 1));
			if (!LooksLikePlugin(a) && LooksLikePlugin(b)) {
				std::swap(a, b);
			}
			const auto local = ParseInt(b.starts_with("0x") || b.starts_with("0X") ? b : std::string("0x") + std::string(b));
			if (LooksLikePlugin(a) && local) {
				if (!_forms) {
					if (error) {
						*error = std::format("no form resolver for '{}'", s);
					}
					return std::nullopt;
				}
				if (auto id = _forms->Resolve(a, static_cast<std::uint32_t>(*local) & 0xFFFFFF)) {
					return Value(FormRef{ *id });
				}
				if (error) {
					*error = std::format("form '{}' not found (plugin not loaded?)", s);
				}
				return std::nullopt;
			}
		}
		if (s.size() > 1 && s.front() == '@') {
			if (_forms) {
				if (auto id = _forms->ResolveEditorID(s.substr(1))) {
					return Value(FormRef{ *id });
				}
			}
			if (error) {
				*error = std::format("editor id '{}' not found", s);
			}
			return std::nullopt;
		}
		if (s.size() > 1 && s.front() == '$') {
			return Value(s);  // fact reference, resolved at execution time
		}
		if (auto i = ParseInt(s); i && *i >= INT32_MIN && *i <= INT32_MAX) {
			return Value(static_cast<std::int32_t>(*i));
		}
		if (auto f = ParseFloat(s)) {
			return Value(*f);
		}
		return Value(s);
	}

	std::optional<Value> RuleLoader::FromJson(const json::Value& v, std::string* error) const
	{
		switch (v.GetType()) {
		case json::Value::Type::Bool:
			return Value(v.AsBool() ? 1 : 0);
		case json::Value::Type::Number:
			{
				const double d = v.AsNumber();
				if (d >= -2147483648.0 && d <= 2147483647.0 && d == static_cast<double>(static_cast<std::int32_t>(d))) {
					return Value(static_cast<std::int32_t>(d));
				}
				return Value(d);
			}
		case json::Value::Type::String:
			{
				const auto& s = v.AsString();
				if (s.find('|') != std::string::npos || (!s.empty() && (s.front() == '@' || s.front() == '$'))) {
					return ParseScalar(s, error);
				}
				return Value(s);
			}
		case json::Value::Type::Null:
			return Value{};
		default:
			if (error) {
				*error = "arrays/objects are not valid scalar values";
			}
			return std::nullopt;
		}
	}

	bool RuleLoader::BuildCondition(const json::Value& v, Condition& out, std::string& error) const
	{
		if (v.IsArray()) {
			out.kind = Condition::Kind::All;
			for (const auto& c : v.AsArray()) {
				Condition child;
				if (!BuildCondition(c, child, error)) {
					return false;
				}
				out.children.push_back(std::move(child));
			}
			return true;
		}
		if (!v.IsObject()) {
			error = "condition must be an object or array";
			return false;
		}
		auto group = [&](const char* key, Condition::Kind kind) -> std::optional<bool> {
			if (!v.Has(key)) {
				return std::nullopt;
			}
			out.kind = kind;
			const auto& list = v[key];
			if (kind == Condition::Kind::Not) {
				Condition child;
				if (!BuildCondition(list, child, error)) {
					return false;
				}
				out.children.push_back(std::move(child));
				return true;
			}
			for (const auto& c : list.AsArray()) {
				Condition child;
				if (!BuildCondition(c, child, error)) {
					return false;
				}
				out.children.push_back(std::move(child));
			}
			return true;
		};
		if (auto r = group("all", Condition::Kind::All)) {
			return *r;
		}
		if (auto r = group("any", Condition::Kind::Any)) {
			return *r;
		}
		if (auto r = group("not", Condition::Kind::Not)) {
			return *r;
		}
		if (v.Has("chance")) {
			out.kind = Condition::Kind::Chance;
			out.chance = static_cast<float>(v["chance"].AsNumber(1.0));
			return true;
		}
		if (!v.Has("fact")) {
			error = "condition needs 'fact' (or all/any/not/chance)";
			return false;
		}
		out.kind = Condition::Kind::Compare;
		out.fact = v["fact"].AsString();
		const auto opText = v.Has("op") ? v["op"].AsString() : std::string("==");
		const auto op = ParseCompareOp(opText);
		if (!op) {
			error = std::format("unknown operator '{}'", opText);
			return false;
		}
		out.op = *op;
		const auto& operand = v.Has("value") ? v["value"] : v["values"];
		auto addOperand = [&](const json::Value& j) {
			std::string e;
			if (auto val = FromJson(j, &e)) {
				out.operands.push_back(std::move(*val));
				return true;
			}
			error = e;
			return false;
		};
		if (operand.IsArray()) {
			for (const auto& j : operand.AsArray()) {
				if (!addOperand(j)) {
					return false;
				}
			}
		} else if (!operand.IsNull()) {
			if (!addOperand(operand)) {
				return false;
			}
		}
		if (out.operands.empty() && out.op != CompareOp::Exists && out.op != CompareOp::Missing) {
			error = std::format("condition on '{}' has no value", out.fact);
			return false;
		}
		return true;
	}

	bool RuleLoader::BuildRule(const json::Value& obj, std::string_view origin, std::string_view plugin, Rule& out, std::string& error) const
	{
		if (!obj.IsObject()) {
			error = "rule must be an object";
			return false;
		}
		out.id = obj["id"].AsString();
		if (out.id.empty()) {
			error = "rule without 'id'";
			return false;
		}
		out.origin = std::string(origin);
		out.plugin = obj.Has("plugin") ? obj["plugin"].AsString() : std::string(plugin);
		out.domain = obj["domain"].AsString();
		out.priority = static_cast<std::int32_t>(std::clamp(obj["priority"].AsNumber(0), -2147483648.0, 2147483647.0));
		out.exclusive = obj["exclusive"].AsBool(false);
		out.disabled = obj["disabled"].AsBool(false);
		if (obj.Has("trigger")) {
			const auto& t = obj["trigger"].AsString();
			out.trigger = ParseEventType(t);
			if (!out.trigger) {
				error = std::format("unknown trigger event '{}'", t);
				return false;
			}
			if (out.domain.empty()) {
				out.domain = std::string(EventTypeName(*out.trigger));
			}
		}
		if (out.domain.empty() && !out.disabled) {
			error = "rule needs 'domain' or 'trigger'";
			return false;
		}

		// Load order: rules from a plugin that isn't active are skipped entirely.
		if (!out.plugin.empty()) {
			const auto lo = _forms ? _forms->LoadOrderOf(out.plugin) : std::nullopt;
			if (!lo) {
				error = std::format("plugin '{}' is not loaded", out.plugin);
				return false;
			}
			out.loadOrder = *lo;
		} else {
			out.loadOrder = kUnattributedLoadOrder;
		}

		if (out.disabled) {
			return true;
		}

		out.when.kind = Condition::Kind::All;
		if (obj.Has("when") && !BuildCondition(obj["when"], out.when, error)) {
			error = std::format("rule '{}': {}", out.id, error);
			return false;
		}
		if (obj.Has("chance")) {
			Condition c;
			c.kind = Condition::Kind::Chance;
			c.chance = static_cast<float>(obj["chance"].AsNumber(1.0));
			if (out.when.kind == Condition::Kind::All) {
				out.when.children.push_back(std::move(c));
			} else {
				Condition all;
				all.kind = Condition::Kind::All;
				all.children.push_back(std::move(out.when));
				all.children.push_back(std::move(c));
				out.when = std::move(all);
			}
		}
		for (const auto& a : obj["then"].AsArray()) {
			RuleAction action;
			action.name = a["action"].AsString();
			if (action.name.empty()) {
				error = std::format("rule '{}': action without 'action' name", out.id);
				return false;
			}
			for (const auto& [k, v] : a.AsObject()) {
				if (IEquals(k, "action")) {
					continue;
				}
				std::string e;
				auto val = FromJson(v, &e);
				if (!val) {
					error = std::format("rule '{}': action '{}' param '{}': {}", out.id, action.name, k, e);
					return false;
				}
				action.params.emplace_back(k, std::move(*val));
			}
			out.then.push_back(std::move(action));
		}
		if (out.then.empty()) {
			error = std::format("rule '{}' has no actions", out.id);
			return false;
		}
		return true;
	}

	void RuleLoader::Apply(Rule rule, RuleLoadReport& report)
	{
		switch (_engine.Add(std::move(rule))) {
		case RuleEngine::AddResult::Added:
			++report.added;
			break;
		case RuleEngine::AddResult::Overrode:
			++report.overrode;
			break;
		case RuleEngine::AddResult::Shadowed:
			++report.shadowed;
			break;
		case RuleEngine::AddResult::Tombstoned:
			++report.tombstoned;
			break;
		case RuleEngine::AddResult::Invalid:
			++report.skipped;
			break;
		}
	}

	RuleLoadReport RuleLoader::LoadJson(std::string_view text, std::string_view origin, std::string_view defaultPlugin)
	{
		RuleLoadReport report;
		const RuleEngine::Batch batch(_engine);
		json::Value doc;
		json::ParseError perr;
		if (!json::Parse(text, doc, perr)) {
			report.errors.push_back(std::format("{}:{}:{}: {}", origin, perr.line, perr.column, perr.message));
			++report.skipped;
			return report;
		}
		std::string plugin(defaultPlugin);
		const json::Value* rules = &doc;
		if (doc.IsObject()) {
			if (doc.Has("plugin")) {
				plugin = doc["plugin"].AsString();
			}
			if (doc.Has("rules")) {
				rules = &doc["rules"];
			}
		}
		auto one = [&](const json::Value& r) {
			Rule rule;
			std::string err;
			if (BuildRule(r, origin, plugin, rule, err)) {
				Apply(std::move(rule), report);
			} else {
				++report.skipped;
				report.errors.push_back(std::format("{}: {}", origin, err));
			}
		};
		if (rules->IsArray()) {
			for (const auto& r : rules->AsArray()) {
				one(r);
			}
		} else {
			one(*rules);
		}
		return report;
	}

	// CSV ------------------------------------------------------------------

	std::vector<std::string> ParseCsvLine(std::string_view line)
	{
		std::vector<std::string> out;
		std::string cur;
		bool quoted = false;
		for (std::size_t i = 0; i < line.size(); ++i) {
			const char c = line[i];
			if (quoted) {
				if (c == '"') {
					if (i + 1 < line.size() && line[i + 1] == '"') {
						cur.push_back('"');
						++i;
					} else {
						quoted = false;
					}
				} else {
					cur.push_back(c);
				}
			} else if (c == '"') {
				quoted = true;
			} else if (c == ',') {
				out.push_back(std::string(Trim(cur)));
				cur.clear();
			} else if (c != '\r') {
				cur.push_back(c);
			}
		}
		out.push_back(std::string(Trim(cur)));
		return out;
	}

	bool RuleLoader::ParseCsvCondition(std::string_view text, Condition& out, std::string& error) const
	{
		// "subject.level >= 10 && subject.keywords contains Fallout4.esm|0x13794 && chance 0.25"
		out.kind = Condition::Kind::All;
		text = Trim(text);
		if (text.empty() || IEquals(text, "true") || text == "*") {
			return true;
		}
		std::size_t start = 0;
		while (start <= text.size()) {
			auto end = text.find("&&", start);
			auto term = Trim(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
			start = end == std::string_view::npos ? text.size() + 1 : end + 2;
			if (term.empty()) {
				continue;
			}
			Condition c;
			bool negate = false;
			if (term.front() == '!') {
				negate = true;
				term = Trim(term.substr(1));
			}
			const auto sp1 = term.find(' ');
			if (sp1 == std::string_view::npos) {
				error = std::format("bad condition '{}'", term);
				return false;
			}
			const auto lhs = term.substr(0, sp1);
			auto rest = Trim(term.substr(sp1 + 1));
			if (IEquals(lhs, "chance")) {
				c.kind = Condition::Kind::Chance;
				c.chance = static_cast<float>(ParseFloat(rest).value_or(1.0));
			} else {
				c.kind = Condition::Kind::Compare;
				c.fact = std::string(lhs);
				const auto sp2 = rest.find(' ');
				const auto opText = rest.substr(0, sp2);
				const auto op = ParseCompareOp(opText);
				if (!op) {
					error = std::format("unknown operator '{}'", opText);
					return false;
				}
				c.op = *op;
				if (sp2 != std::string_view::npos) {
					// Multiple operands for in/contains: "a | b" would clash with form refs, so use ';'
					for (auto part : Split(Trim(rest.substr(sp2 + 1)), ';')) {
						if (Trim(part).empty()) {
							continue;
						}
						std::string e;
						auto v = ParseScalar(part, &e);
						if (!v) {
							error = e;
							return false;
						}
						c.operands.push_back(std::move(*v));
					}
				}
			}
			if (negate) {
				Condition n;
				n.kind = Condition::Kind::Not;
				n.children.push_back(std::move(c));
				out.children.push_back(std::move(n));
			} else {
				out.children.push_back(std::move(c));
			}
		}
		return true;
	}

	bool RuleLoader::ParseCsvActions(std::string_view text, std::vector<RuleAction>& out, std::string& error) const
	{
		// "AddItem(form=Fallout4.esm|0x1F276; count=30) && Notify(text='Bonus ammo')"
		std::size_t pos = 0;
		text = Trim(text);
		while (pos < text.size()) {
			const auto open = text.find('(', pos);
			auto nameEnd = open == std::string_view::npos ? text.find("&&", pos) : open;
			RuleAction a;
			a.name = std::string(Trim(text.substr(pos, nameEnd == std::string_view::npos ? std::string_view::npos : nameEnd - pos)));
			if (a.name.empty()) {
				error = "empty action name";
				return false;
			}
			if (open != std::string_view::npos && (text.find("&&", pos) == std::string_view::npos || open < text.find("&&", pos))) {
				const auto close = text.find(')', open);
				if (close == std::string_view::npos) {
					error = std::format("missing ')' in action '{}'", a.name);
					return false;
				}
				for (auto part : Split(text.substr(open + 1, close - open - 1), ';')) {
					part = Trim(part);
					if (part.empty()) {
						continue;
					}
					const auto eq = part.find('=');
					if (eq == std::string_view::npos) {
						error = std::format("action param '{}' needs key=value", part);
						return false;
					}
					std::string e;
					auto v = ParseScalar(part.substr(eq + 1), &e);
					if (!v) {
						error = e;
						return false;
					}
					a.params.emplace_back(std::string(Trim(part.substr(0, eq))), std::move(*v));
				}
				pos = close + 1;
			} else {
				pos = nameEnd == std::string_view::npos ? text.size() : nameEnd;
			}
			out.push_back(std::move(a));
			const auto amp = text.find("&&", pos);
			if (amp == std::string_view::npos) {
				break;
			}
			pos = amp + 2;
		}
		return !out.empty() || (error = "no actions", false);
	}

	RuleLoadReport RuleLoader::LoadCsv(std::string_view text, std::string_view origin, std::string_view defaultPlugin)
	{
		// Header (required, case-insensitive, any order):
		//   id, domain, trigger, priority, exclusive, plugin, when, then, disabled
		RuleLoadReport report;
		const RuleEngine::Batch batch(_engine);
		auto lines = Split(text, '\n');
		std::vector<std::string> header;
		std::size_t lineNo = 0;
		for (auto raw : lines) {
			++lineNo;
			const auto line = Trim(raw);
			if (line.empty() || line.front() == '#') {
				continue;
			}
			auto cells = ParseCsvLine(line);
			if (header.empty()) {
				for (auto& h : cells) {
					header.push_back(ToLower(h));
				}
				continue;
			}
			auto cell = [&](std::string_view name) -> std::string {
				for (std::size_t i = 0; i < header.size() && i < cells.size(); ++i) {
					if (header[i] == name) {
						return cells[i];
					}
				}
				return {};
			};
			Rule rule;
			std::string err;
			rule.id = cell("id");
			rule.domain = cell("domain");
			rule.origin = std::string(origin);
			rule.plugin = cell("plugin").empty() ? std::string(defaultPlugin) : cell("plugin");
			rule.priority = static_cast<std::int32_t>(std::clamp<std::int64_t>(ParseInt(cell("priority")).value_or(0), INT32_MIN, INT32_MAX));
			rule.exclusive = ParseInt(cell("exclusive")).value_or(0) != 0 || IEquals(cell("exclusive"), "true");
			rule.disabled = ParseInt(cell("disabled")).value_or(0) != 0 || IEquals(cell("disabled"), "true");
			bool ok = !rule.id.empty();
			if (!ok) {
				err = "missing id";
			}
			if (ok && !cell("trigger").empty()) {
				rule.trigger = ParseEventType(cell("trigger"));
				if (!rule.trigger) {
					ok = false;
					err = std::format("unknown trigger '{}'", cell("trigger"));
				} else if (rule.domain.empty()) {
					rule.domain = std::string(EventTypeName(*rule.trigger));
				}
			}
			if (ok && !rule.plugin.empty()) {
				const auto lo = _forms ? _forms->LoadOrderOf(rule.plugin) : std::nullopt;
				if (!lo) {
					ok = false;
					err = std::format("plugin '{}' is not loaded", rule.plugin);
				} else {
					rule.loadOrder = *lo;
				}
			} else if (ok) {
				rule.loadOrder = kUnattributedLoadOrder;
			}
			if (ok && !rule.disabled) {
				ok = ParseCsvCondition(cell("when"), rule.when, err) && ParseCsvActions(cell("then"), rule.then, err);
			}
			if (ok) {
				Apply(std::move(rule), report);
			} else {
				++report.skipped;
				report.errors.push_back(std::format("{}:{}: {}", origin, lineNo, err));
			}
		}
		return report;
	}

	namespace
	{
		// path::string() throws on Windows for names outside the ANSI code page.
		std::string Utf8(const std::filesystem::path& p)
		{
			const auto u = p.u8string();
			return { u.begin(), u.end() };
		}
	}

	RuleLoadReport RuleLoader::LoadFile(const std::filesystem::path& path)
	{
		RuleLoadReport report;
		const RuleEngine::Batch batch(_engine);
		std::ifstream f(path, std::ios::binary);
		if (!f) {
			report.errors.push_back(std::format("cannot open '{}'", Utf8(path)));
			return report;
		}
		std::stringstream ss;
		ss << f.rdbuf();
		const auto origin = Utf8(path.filename());
		const auto ext = ToLower(Utf8(path.extension()));
		_engine.RemoveByOrigin(origin);  // hot reload replaces the file's previous rules
		if (ext == ".csv") {
			return LoadCsv(ss.str(), origin);
		}
		return LoadJson(ss.str(), origin);
	}

	RuleLoadReport RuleLoader::LoadDirectory(const std::filesystem::path& dir)
	{
		RuleLoadReport report;
		const RuleEngine::Batch batch(_engine);  // many files: index them once
		std::error_code ec;
		if (!std::filesystem::is_directory(dir, ec)) {
			log::info("Rules: directory '{}' not found, no file rules loaded", Utf8(dir));
			return report;
		}
		std::vector<std::filesystem::path> files;
		for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
			const auto& entry = *it;
			const auto ext = ToLower(Utf8(entry.path().extension()));
			std::error_code fileError;
			if (entry.is_regular_file(fileError) && (ext == ".json" || ext == ".csv")) {
				files.push_back(entry.path());
			}
		}
		if (ec) {
			log::warn("Rules: listing '{}' stopped early: {}", Utf8(dir), ec.message());
		}
		std::sort(files.begin(), files.end());
		for (const auto& p : files) {
			auto r = LoadFile(p);
			log::info("Rules: {} -> {}", Utf8(p.filename()), r.Summary());
			for (const auto& e : r.errors) {
				log::warn("Rules: {}", e);
			}
			report.Merge(r);
		}
		return report;
	}
}
