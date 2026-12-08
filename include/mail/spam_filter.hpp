#pragma once

#include <string>
#include <vector>

namespace mail {
struct SpamConfig {
    double threshold = 5.0;
    double keywordWeight = 1.5;
    int keywordCap = 6;
    double linkWeight = 1.0;
    int linkCap = 5;
    double uppercaseWeight = 4.0;
    double uppercaseMinRatio = 0.4;
    int uppercaseMinLetters = 20;
    double punctuationWeight = 0.5;
    int punctuationCap = 8;
    std::vector<std::string> keywords = {
        "free",        "winner",     "win",          "prize",       "lottery",   "cash",
        "urgent",      "click here", "act now",      "limited offer", "guaranteed", "risk free",
        "claim",       "congratulations", "million", "bitcoin",     "crypto",    "viagra",
        "verify your account", "bank details", "discount", "cheap", "100 off",  "unsubscribe"};
};

struct SpamRule {
    std::string name;
    double points = 0;
    std::string detail;
};

struct SpamResult {
    double score = 0;
    bool isSpam = false;
    std::vector<SpamRule> rules;
    std::string summary() const;
};

class SpamFilter {
public:
    explicit SpamFilter(SpamConfig config = SpamConfig());

    SpamResult analyze(const std::string& subject, const std::string& body) const;
    double calculateScore(const std::string& subject, const std::string& body) const;
    bool isSpam(const std::string& subject, const std::string& body) const;
    double threshold() const { return config_.threshold; }
    const SpamConfig& config() const { return config_; }

private:
    SpamConfig config_;
    std::vector<std::string> normalizedKeywords_;
};

std::string normalizeForKeywords(const std::string& text);
}
