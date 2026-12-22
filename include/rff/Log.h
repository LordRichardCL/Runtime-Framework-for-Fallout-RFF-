#pragma once
// Minimal thread-safe logger. The F4SE adapter points it at
// "My Games/Fallout4/F4SE/RuntimeFramework.log"; tests capture it in memory.

#include <atomic>
#include <filesystem>
#include <format>
#include <functional>
#include <string>
#include <string_view>

namespace rff::log
{
	enum class Level : int
	{
		Trace = 0,
		Debug,
		Info,
		Warn,
		Error,
		Off
	};

	using Sink = std::function<void(Level, std::string_view)>;

	void SetLevel(Level level) noexcept;
	[[nodiscard]] Level GetLevel() noexcept;
	[[nodiscard]] Level ParseLevel(std::string_view s, Level def = Level::Info) noexcept;

	// Opens (truncates) a log file. Returns false if the file could not be opened.
	// A path, not a string: a user name outside the ANSI code page can't be converted.
	bool OpenFile(const std::filesystem::path& path);
	void SetSink(Sink sink);  // replaces the file sink (used by tests)
	void Write(Level level, std::string_view message);
	void Flush();
	// Flushes and closes the log file (later messages go to stderr until reopened).
	void CloseFile();

	template <class... Args>
	void Log(Level level, std::format_string<Args...> fmt, Args&&... args)
	{
		if (level < GetLevel()) {
			return;
		}
		Write(level, std::format(fmt, std::forward<Args>(args)...));
	}

	template <class... Args>
	void trace(std::format_string<Args...> fmt, Args&&... args) { Log(Level::Trace, fmt, std::forward<Args>(args)...); }
	template <class... Args>
	void debug(std::format_string<Args...> fmt, Args&&... args) { Log(Level::Debug, fmt, std::forward<Args>(args)...); }
	template <class... Args>
	void info(std::format_string<Args...> fmt, Args&&... args) { Log(Level::Info, fmt, std::forward<Args>(args)...); }
	template <class... Args>
	void warn(std::format_string<Args...> fmt, Args&&... args) { Log(Level::Warn, fmt, std::forward<Args>(args)...); }
	template <class... Args>
	void error(std::format_string<Args...> fmt, Args&&... args) { Log(Level::Error, fmt, std::forward<Args>(args)...); }
}
