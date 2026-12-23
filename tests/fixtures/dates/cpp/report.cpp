#include <ctime>
#include <string>

std::tm normalized(std::tm t) {
    t.tm_isdst = -1;
    std::mktime(&t);
    return t;
}

int main(int argc, char** argv) {
    const std::string which = argc > 1 ? argv[1] : "";
    const std::time_t now = std::time(nullptr);
    std::tm today = *std::localtime(&now);
    today.tm_hour = 12, today.tm_min = today.tm_sec = 0;

    std::tm day = today;
    if (which == "next_year") {
        ++day.tm_year;
        day = normalized(day);
        return day.tm_mon == today.tm_mon && day.tm_mday == today.tm_mday ? 0 : 1;
    }
    if (which == "tomorrow") {  // forgets that the year can end tonight
        ++day.tm_mday;
        return normalized(day).tm_year == today.tm_year ? 0 : 1;
    }
    if (which == "start_of_today") {  // the first second that has today's date
        std::time_t noon = std::mktime(&day), first = noon;
        for (int step : {3600, 60, 1})
            for (;;) {
                const std::time_t earlier = first - step;
                if (std::localtime(&earlier)->tm_mday != today.tm_mday) break;
                first = earlier;
            }
        return std::localtime(&first)->tm_hour == 0 ? 0 : 1;
    }
    if (which == "clean") {
        ++day.tm_mday;
        day = normalized(day);
        return std::mktime(&day) > std::mktime(&today) && day.tm_hour == 12 ? 0 : 1;
    }
    return 2;
}
