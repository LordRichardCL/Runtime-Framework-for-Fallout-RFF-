#include "rff/Log.h"

#include <chrono>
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

	bool OpenFile(const std::string& path)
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
		const auto now = std::chrono::system_clock::now();
		const auto line = std::format("[{:%H:%M:%S}] [{}] [tid {}] {}\n",
			std::chrono::floor<std::chrono::milliseconds>(now), LevelName(level),
			std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000, message);
		if (g_file.is_open()) {
			g_file << line;
			if (level >= Level::Warn) {
				g_file.flush();
			}
		} else {
			std::fputs(line.c_str(), stderr);
		}
	}

	void Flush()
	{
		std::lock_guard lock(g_mutex);
		if (g_file.is_open()) {
			g_file.flush();
		}
	}
}
