#pragma once
// Reads a Papyrus.0.log back into the messages the VM logged: the offline
// counterpart of the in-game LogEvent feed. Used by the replay tool
// (tools/replay) to run RFF's detectors against archived sessions, and by tests.
//
// A message is a timestamped line ("[12/20/2026 - 10:45:41PM] error: ...")
// plus the indented "stack:" lines that follow it.

#include <cstdint>
#include <istream>
#include <optional>
#include <string>
#include <string_view>

#include "rff/PapyrusMonitor.h"  // LogSeverity

namespace rff
{
	struct PapyrusLogMessage
	{
		std::int64_t secondsSinceEpoch{ 0 };  // the log's local wall time, as if UTC (1 s resolution)
		std::uint32_t indexInSecond{ 0 };     // order among messages with the same timestamp
		LogSeverity severity{ LogSeverity::Info };
		std::string text;                     // "error: ...\nstack:\n\t[...]" as the VM logged it
	};

	// "[MM/DD/YYYY - HH:MM:SSAM] " -> seconds; nullopt if the line has no timestamp.
	[[nodiscard]] std::optional<std::int64_t> ParsePapyrusTimestamp(std::string_view line, std::size_t* textStart = nullptr);
	[[nodiscard]] LogSeverity SeverityOf(std::string_view text) noexcept;

	class PapyrusLogReader
	{
	public:
		explicit PapyrusLogReader(std::istream& in) : _in(in) {}
		// Next complete message; false at end of input.
		bool Next(PapyrusLogMessage& out);
		[[nodiscard]] std::uint64_t Lines() const noexcept { return _lines; }

	private:
		std::istream& _in;
		std::optional<PapyrusLogMessage> _pending;
		std::int64_t _lastSecond{ -1 };
		std::uint32_t _index{ 0 };
		std::uint64_t _lines{ 0 };
	};
}
