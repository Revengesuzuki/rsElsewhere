#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "countries.hpp"
#include "process.hpp"

namespace rse {

enum class Language { java, javascript, python, cpp, other };

std::string_view language_name(Language l);
std::optional<Language> parse_language(std::string_view s);

// Looks at the command first, then at the files next to it.
Language detect_language(const std::vector<std::string>& command, const std::filesystem::path& dir);

// Which half of a country to apply. Running the halves apart names the cause.
struct Parts {
    bool language = true;
    bool zone = true;
};

// Finds system locales and builds missing ones in the temporary folder.
class LocaleStore {
public:
    explicit LocaleStore(std::filesystem::path scratch) : dir_(std::move(scratch)) {}

    struct Entry {
        bool available = false;
        std::string locpath;  // set when we had to build it
    };
    const Entry& get(const std::string& posix_name);

private:
    std::filesystem::path dir_;
    std::map<std::string, Entry> known_;
};

EnvChanges settings_env(Language lang, const Country& country, Parts parts, LocaleStore& locales);

// Starts a small program in the same runtime and asks it what it sees.
// Returns an empty string when the setting took effect, otherwise the reason.
std::string probe(Language lang, const std::vector<std::string>& command, const Country& country, Parts parts,
                  const EnvChanges& env, const std::filesystem::path& scratch);

// Commands that would quietly skip the tests on the second run.
std::string caching_problem(const std::vector<std::string>& command);

// Body of the hidden --self-probe option.
int self_probe();
void set_self_path(std::string path);

}  // namespace rse
