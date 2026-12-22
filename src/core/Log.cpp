#include "rff/Log.h"

#include <chrono>
#include <ctime>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <thread>

namespace rff::log
{
	namespace
	{
		std::atomic<Level> g_level{ Level::Info };
		std::mutex g_mutex;
		std::ofstream g_file;
		Sink g_sink;

		const char* LevelName(Level l) noexcept
		{
			switch (l) {
			case Level::Trace:
				return "trace";
			case Level::Debug:
				return "debug";
			case Level::Info:
				return "info";
			case Level::Warn:
				return "warn";
			case Level::Error:
				return "error";
			default:
				return "?";
			}
		}
	}

	void SetLevel(Level level) noexcept { g_level.store(level, std::memory_order_relaxed); }
	Level GetLevel() noexcept { return g_level.load(std::memory_order_relaxed); }

	Level ParseLevel(std::string_view s, Level def) noexcept
	{
		static constexpr std::pair<std::string_view, Level> table[] = {
			{ "trace", Level::Trace }, { "debug", Level::Debug }, { "info", Level::Info },
			{ "warn", Level::Warn }, { "warning", Level::Warn }, { "error", Level::Error }, { "off", Level::Off },
		};
		for (const auto& [name, lvl] : table) {
			if (s.size() == name.size()) {
				bool eq = true;
				for (std::size_t i = 0; i < s.size(); ++i) {
					if ((s[i] | 0x20) != name[i]) {
						eq = false;
						break;
					}
				}
				if (eq) {
					return lvl;
				}
			}
		}
		return def;
	}

	bool OpenFile(const std::filesystem::path& path)
	{
		std::lock_guard lock(g_mutex);
		g_file.close();
		g_file.open(path, std::ios::out | std::ios::trunc);
		return g_file.is_open();
	}

	void SetSink(Sink sink)
	{
		std::lock_guard lock(g_mutex);
		g_sink = std::move(sink);
	}

	void Write(Level level, std::string_view message)
	{
		std::lock_guard lock(g_mutex);
		if (g_sink) {
			g_sink(level, message);
			return;
		}
		// Local time, to line up with Papyrus.0.log and f4se.log (both local).
		const auto now = std::chrono::system_clock::now();
		const auto secs = std::chrono::system_clock::to_time_t(now);
		std::tm tm{};
#if defined(_WIN32)
		localtime_s(&tm, &secs);
#else
		localtime_r(&secs, &tm);
#endif
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
		const auto line = std::format("[{:02}:{:02}:{:02}.{:03}] [{}] [tid {}] {}\n", tm.tm_hour, tm.tm_min, tm.tm_sec, ms, LevelName(level),
			std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000, message);
		if (g_file.is_open()) {
			g_file << line;
			// Flush warnings at once and everything else at least every 5 s, so a log
			// copied while the game is running is complete up to the last few seconds.
			static auto lastFlush = std::chrono::steady_clock::now();
			const auto steady = std::chrono::steady_clock::now();
			if (level >= Level::Warn || steady - lastFlush >= std::chrono::seconds(5)) {
				g_file.flush();
				lastFlush = steady;
			}
		} else {
			std::fputs(line.c_str(), stderr);
		}
	}

	void CloseFile()
	{
		std::lock_guard lock(g_mutex);
		g_file.close();
	}

	void Flush()
	{
		std::lock_guard lock(g_mutex);
		if (g_file.is_open()) {
			g_file.flush();
		}
	}
}
