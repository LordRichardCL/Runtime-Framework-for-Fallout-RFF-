#include "rff/PapyrusLog.h"

#include <charconv>

namespace rff
{
	namespace
	{
		bool Digits(std::string_view s, std::size_t pos, std::size_t n, int& out)
		{
			if (pos + n > s.size()) {
				return false;
			}
			const auto* b = s.data() + pos;
			const auto [p, ec] = std::from_chars(b, b + n, out);
			return ec == std::errc{} && p == b + n;
		}

		// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's algorithm).
		std::int64_t DaysFromCivil(int y, unsigned m, unsigned d)
		{
			y -= m <= 2;
			const int era = (y >= 0 ? y : y - 399) / 400;
			const unsigned yoe = static_cast<unsigned>(y - era * 400);
			const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
			const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
			return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
		}
	}

	std::optional<std::int64_t> ParsePapyrusTimestamp(std::string_view line, std::size_t* textStart)
	{
		// [12/20/2026 - 10:45:41PM]
		// 0         1         2
		// 0123456789012345678901234
		if (line.size() < 25 || line[0] != '[' || line[3] != '/' || line[6] != '/' || line.substr(11, 3) != " - " || line[16] != ':' ||
			line[19] != ':' || line[24] != ']') {
			return std::nullopt;
		}
		int mo{}, d{}, y{}, h{}, mi{}, s{};
		if (!Digits(line, 1, 2, mo) || !Digits(line, 4, 2, d) || !Digits(line, 7, 4, y) || !Digits(line, 14, 2, h) || !Digits(line, 17, 2, mi) ||
			!Digits(line, 20, 2, s)) {
			return std::nullopt;
		}
		const auto ampm = line.substr(22, 2);
		if (mo < 1 || mo > 12 || d < 1 || d > 31 || h < 1 || h > 12 || mi > 59 || s > 60 || (ampm != "AM" && ampm != "PM")) {
			return std::nullopt;
		}
		h = h % 12 + (ampm == "PM" ? 12 : 0);
		if (textStart) {
			*textStart = line.size() > 25 && line[25] == ' ' ? 26 : 25;
		}
		return DaysFromCivil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400 + h * 3600 + mi * 60 + s;
	}

	LogSeverity SeverityOf(std::string_view text) noexcept
	{
		if (text.starts_with("error:")) {
			return LogSeverity::Error;
		}
		if (text.starts_with("warning:")) {
			return LogSeverity::Warning;
		}
		return LogSeverity::Info;
	}

	bool PapyrusLogReader::Next(PapyrusLogMessage& out)
	{
		std::string line;
		while (std::getline(_in, line)) {
			++_lines;
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			std::size_t start = 0;
			if (const auto ts = ParsePapyrusTimestamp(line, &start)) {
				PapyrusLogMessage next;
				next.secondsSinceEpoch = *ts;
				next.indexInSecond = (*ts == _lastSecond) ? ++_index : (_index = 0);
				_lastSecond = *ts;
				next.text = line.substr(start);
				next.severity = SeverityOf(next.text);
				if (_pending) {
					out = std::move(*_pending);
					_pending = std::move(next);
					return true;
				}
				_pending = std::move(next);
			} else if (_pending) {
				// Continuation: "stack:" and the indented frames below it.
				_pending->text += '\n';
				_pending->text += line;
			}
		}
		if (_pending) {
			out = std::move(*_pending);
			_pending.reset();
			return true;
		}
		return false;
	}
}
