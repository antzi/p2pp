#include "ai_assist.h"
#include "json.h"

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <locale>
#include <sstream>
#include <string>

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {

class CommaNumpunct : public std::numpunct<char> {
protected:
    char do_decimal_point() const override { return ','; }
    char do_thousands_sep() const override { return '.'; }
    std::string do_grouping() const override { return "\3"; }
};

bool activate_comma_c_locale()
{
    static const char *const candidates[] = {
        "de_DE.UTF-8", "de_DE.utf8", "bg_BG.UTF-8", "bg_BG.utf8",
        "fr_FR.UTF-8", "fr_FR.utf8", "ru_RU.UTF-8", "ru_RU.utf8",
    };
    for (const char *name : candidates) {
        if (std::setlocale(LC_NUMERIC, name) &&
            std::localeconv() && std::localeconv()->decimal_point &&
            std::strcmp(std::localeconv()->decimal_point, ",") == 0)
            return true;
    }
    std::setlocale(LC_NUMERIC, "C");
    return false;
}

} // namespace

int main()
{
    using namespace peeria;

    /* Force a C++ global locale whose decimal separator is a comma. Any
       stream or JSON serializer that forgets to use the classic locale will
       emit invalid JSON (commas instead of decimal points). */
    const std::locale previous =
        std::locale::global(std::locale(std::locale::classic(),
                                        new CommaNumpunct()));
    {
        std::ostringstream probe;
        probe << 1.5;
        CHECK(probe.str() == "1,5",
              "test harness comma-decimal C++ global locale is active");
    }

    json::Value root;
    root.type = json::Type::Object;
    json::Value number;
    number.type = json::Type::Number;
    number.number = 0.25;
    root.object["temperature"] = number;
    root.object["top_p"] = number;
    root.object["whole"] = json::Value();
    root.object["whole"].type = json::Type::Number;
    root.object["whole"].number = 2;
    const std::string serialized = json::serialize(root);
    CHECK(serialized.find("\"temperature\":0.25") != std::string::npos &&
              serialized.find("\"top_p\":0.25") != std::string::npos &&
              serialized.find("\"whole\":2") != std::string::npos &&
              serialized.find("0,25") == std::string::npos,
          "json::serialize uses a locale-independent decimal point");
    json::Value parsed;
    std::string parse_error;
    CHECK(json::parse(serialized, parsed, &parse_error) &&
              parsed.get("temperature") &&
              parsed.get("temperature")->number == 0.25 &&
              parsed.get("whole") && parsed.get("whole")->number == 2.0,
          "json::parse parses fractional numbers independently of locale");
    CHECK(json::parse("{\"n\":0.25}", parsed, &parse_error) &&
              parsed.get("n") && parsed.get("n")->number == 0.25,
          "json::parse fractional number value is exact");

    const bool comma_c_locale = activate_comma_c_locale();
    const char *require_comma = std::getenv("PEERIA_REQUIRE_COMMA_LOCALE");
    if (require_comma && *require_comma && std::strcmp(require_comma, "0") != 0)
        CHECK(comma_c_locale,
              "a comma-decimal C locale is available for locale regression tests");
    if (comma_c_locale) {
        json::Value locale_root;
        CHECK(json::parse("{\"temperature\":0.25,\"top_p\":0.75}",
                          locale_root, &parse_error) &&
                  locale_root.get("temperature") &&
                  locale_root.get("temperature")->number == 0.25 &&
                  locale_root.get("top_p") &&
                  locale_root.get("top_p")->number == 0.75,
              "json::parse ignores a comma-decimal LC_NUMERIC locale");
        CHECK(json::parse("{\"temperature\":0,25}", locale_root,
                          &parse_error) == false,
              "json::parse rejects comma decimal JSON under a comma locale");
    }

    ai::AiConfig cfg = ai::defaultAiConfig();
    cfg.enabled = true;
    cfg.endpoint = "http://127.0.0.1:11434/v1";
    cfg.model = "locale-test-model";
    cfg.temperature = 0.25;
    cfg.top_p = 0.75;
    std::string err;
    CHECK(ai::validateAiConfig(cfg, err), "locale AI config validates");

    const std::string storage = ai::aiConfigToStorageJson(cfg);
    CHECK(storage.find("\"temperature\":0.25") != std::string::npos &&
              storage.find("\"top_p\":0.75") != std::string::npos &&
              storage.find("0,25") == std::string::npos &&
              ai::parseAiConfigJson(storage, cfg, err),
          "AI config storage JSON is locale-independent and parseable");
    const std::string status = ai::aiConfigStatusJson(cfg);
    json::Value status_obj;
    CHECK(json::parse(status, status_obj, &parse_error) &&
              status.find("0,25") == std::string::npos,
          "AI config status JSON is valid under a comma-decimal locale");

    ai::AiPromptInput input;
    input.task = ai::AiTask::Chat;
    input.history.push_back(
        {"user", "Summarize the explicitly attached context"});
    ai::AiPrompt prompt;
    CHECK(ai::buildAiPrompt(input, cfg, prompt, err),
          "AI prompt builds under a comma-decimal locale");
    const std::string request = ai::buildAiChatRequestJson(cfg, prompt);
    json::Value request_obj;
    CHECK(json::parse(request, request_obj, &parse_error) &&
              request.find("\"temperature\":0.25") != std::string::npos &&
              request.find("\"top_p\":0.75") != std::string::npos &&
              request.find("0,25") == std::string::npos &&
              request_obj.get("temperature") &&
              request_obj.get("temperature")->number == 0.25 &&
              request_obj.get("top_p") &&
              request_obj.get("top_p")->number == 0.75,
          "AI chat request JSON uses locale-independent numbers");

    std::locale::global(previous);
    std::setlocale(LC_NUMERIC, "C");
    if (g_failures) {
        std::fprintf(stderr, "test_locale_json: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_locale_json: all checks passed%s\n",
                comma_c_locale ? " (comma C locale exercised)"
                               : " (custom C++ locale exercised)");
    return 0;
}
