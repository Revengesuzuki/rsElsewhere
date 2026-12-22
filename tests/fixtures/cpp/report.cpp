#include <cstdlib>
#include <ctime>
#include <string>

int main(int argc, char** argv) {
    const std::string which = argc > 1 ? argv[1] : "";
    std::time_t epoch = 0;
    if (which == "decimal") return std::strtod("1.5", nullptr) == 1.5 ? 0 : 1;
    if (which == "minute") return std::localtime(&epoch)->tm_min == 0 ? 0 : 1;
    return 0;
}
