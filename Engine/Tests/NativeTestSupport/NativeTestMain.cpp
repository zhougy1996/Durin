#include "NativeTestSupport.h"

#include <exception>
#include <filesystem>
#include <iostream>

auto main(int ArgumentCount, char** Arguments) -> int
{
	try
	{
		return Durin::Testing::RunNativeTests(
			ArgumentCount,
			Arguments,
			std::filesystem::path(DURIN_TEST_WORK_DIR));
	}
	catch (const std::exception& Exception)
	{
		std::cerr << "[ DURIN   ] Native test harness failed: "
			<< Exception.what() << '\n';
		return 2;
	}
}
