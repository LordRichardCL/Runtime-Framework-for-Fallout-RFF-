#pragma once
// The analysis file: everything the stabilization layer has measured, as JSON
// (RuntimeFramework_Analysis.json next to the log; schema in docs/ANALYSIS.md).
//
// The text reports in RuntimeFramework.log are for people; this is for tools:
// the planned MCM page, the Multiplexer feed (which source plugins misbehave),
// the replay tool (tools/replay), and future detectors that need a baseline.
// Built from components, not from Runtime, so the replay tool produces the same
// file from an archived Papyrus.0.log.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "rff/Json.h"
#include "rff/Types.h"

namespace rff
{
	class BacklogCensus;
	class PapyrusMonitor;
	class StormDetector;
	class RunawayThrottle;
	class ScriptProfile;
	class VMUpdateTimer;

	inline constexpr int kAnalysisSchema = 1;

	struct AnalysisSources
	{
		std::string origin;  // "game" or "replay"
		const PapyrusMonitor* monitor{ nullptr };
		const StormDetector* storms{ nullptr };
		const RunawayThrottle* throttle{ nullptr };  // nullptr or Off: section omitted
		const BacklogCensus* census{ nullptr };      // nullptr or no samples: section omitted
		const ScriptProfile* scriptTime{ nullptr };  // same
		const VMUpdateTimer* updateTimer{ nullptr };  // same
		std::function<std::string(FormID)> pluginOf;  // FormID -> plugin file ("" if unknown)
		std::int64_t sessionStartUnix{ 0 };
		std::int64_t nowUnix{ 0 };
		std::size_t topScripts{ 25 };
		std::size_t topStorms{ 25 };
	};

	[[nodiscard]] json::Value BuildAnalysis(const AnalysisSources& src);

	// "SS2_FollowerManager (110A541D)" -> 0x110A541D; nullopt if no "(hex)" at the end.
	[[nodiscard]] std::optional<FormID> FormIDInObjectText(std::string_view text) noexcept;

	// Write via a temporary file and rename, so a crash mid-write never leaves a
	// half-written file for the next session to read.
	bool WriteTextFileAtomic(const std::filesystem::path& path, std::string_view text);
	[[nodiscard]] std::optional<std::string> ReadTextFile(const std::filesystem::path& path);
	[[nodiscard]] std::int64_t UnixNow() noexcept;
}
