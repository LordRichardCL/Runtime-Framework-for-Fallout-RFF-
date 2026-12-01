#include "Test.h"

#include "rff/Log.h"

int main(int argc, char** argv)
{
	// Keep test output clean; failures print themselves.
	rff::log::SetSink([](rff::log::Level, std::string_view) {});
	const std::string filter = argc > 1 ? argv[1] : "";

	int passed = 0, failed = 0;
	for (const auto& c : rfftest::Registry()) {
		if (!filter.empty() && std::string(c.name).find(filter) == std::string::npos) {
			continue;
		}
		try {
			c.fn();
			++passed;
			std::cout << "[ PASS ] " << c.name << "\n";
		} catch (const rfftest::Failure& f) {
			++failed;
			std::cout << "[ FAIL ] " << c.name << "\n         " << f.message << "\n";
		} catch (const std::exception& e) {
			++failed;
			std::cout << "[ FAIL ] " << c.name << "\n         exception: " << e.what() << "\n";
		}
	}
	std::cout << "\n" << passed << " passed, " << failed << " failed, " << rfftest::Checks() << " checks\n";
	return failed == 0 ? 0 : 1;
}
