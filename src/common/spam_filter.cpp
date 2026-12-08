#include "mail/spam_filter.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "mail/strings.hpp"

namespace mail {
std::string normalizeForKeywords(const std::string& text) {
    std::string out = " ";
    for (unsigned char c : text) {
        if (std::isalnum(c)) {
            out += static_cast<char>(std::tolower(c));
        } else if (out.back() != ' ') {
            out += ' ';
        }
    }
    if (out.back() != ' ') out += ' ';
    return out;
}

std::string SpamResult::summary() const {
    std::vector<std::string> parts;
    for (const SpamRule& r : rules) parts.push_back(r.name + "=" + formatDouble(r.points) + " (" + r.detail + ")");
    return join(parts, "; ");
}

SpamFilter::SpamFilter(SpamConfig config) : config_(std::move(config)) {
    for (const std::string& k : config_.keywords) {
        std::string n = trim(normalizeForKeywords(k));
        if (!n.empty()) normalizedKeywords_.push_back(n);
    }

}

SpamResult SpamFilter::analyze(const std::string& subject, const std::string& body) const {
    const std::string text = subject + "\n" + body;
    SpamResult result;

    const std::string normalized = normalizeForKeywords(text);
    int keywordHits = 0;
    std::vector<std::string> matched;
    for (const std::string& kw : normalizedKeywords_) {
        const std::string needle = " " + kw + " ";
        int count = 0;
        size_t pos = 0;
        while ((pos = normalized.find(needle, pos)) != std::string::npos) {
            ++count;
            pos += needle.size() - 1;
        }
        if (count > 0) {
            keywordHits += count;
            matched.push_back(kw + " x" + std::to_string(count));
        }
    }
    double keywordPoints = config_.keywordWeight * std::min(keywordHits, config_.keywordCap);
    result.rules.push_back({"keywords", keywordPoints,
                            keywordHits ? std::to_string(keywordHits) + " hit(s): " + join(matched, ", ") : "none"});

    int links = 0;
    {
        std::istringstream in(toLower(text));
        std::string token;
        while (in >> token) {
            if (token.find("http://") != std::string::npos || token.find("https://") != std::string::npos ||
                token.find("www.") != std::string::npos)
                ++links;
        }
    }
    double linkPoints = config_.linkWeight * std::min(links, config_.linkCap);
    result.rules.push_back({"links", linkPoints, std::to_string(links) + " link(s)"});

    int letters = 0, upper = 0;
    for (unsigned char c : text) {
        if (std::isalpha(c)) {
            ++letters;
            if (std::isupper(c)) ++upper;
        }
    }
    double ratio = letters ? static_cast<double>(upper) / letters : 0.0;
    double upperPoints = 0;
    if (letters >= config_.uppercaseMinLetters && ratio >= config_.uppercaseMinRatio)
        upperPoints = config_.uppercaseWeight * ratio;
    result.rules.push_back({"uppercase", upperPoints,
                            "ratio " + formatDouble(ratio) + " of " + std::to_string(letters) + " letters"});

    int exclamations = 0, questionRuns = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '!') ++exclamations;
        if (text[i] == '?') {
            size_t j = i;
            while (j < text.size() && text[j] == '?') ++j;
            if (j - i >= 2) ++questionRuns;
            i = j - 1;
        }
    }
    int punctuationHits = exclamations + questionRuns;
    double punctuationPoints = config_.punctuationWeight * std::min(punctuationHits, config_.punctuationCap);
    result.rules.push_back({"punctuation", punctuationPoints,
                            std::to_string(exclamations) + " '!', " + std::to_string(questionRuns) + " '?\?' run(s)"});

    result.score = keywordPoints + linkPoints + upperPoints + punctuationPoints;

    result.isSpam = result.score + 1e-9 >= config_.threshold;
    return result;
}

double SpamFilter::calculateScore(const std::string& subject, const std::string& body) const {
    return analyze(subject, body).score;
}

bool SpamFilter::isSpam(const std::string& subject, const std::string& body) const {
    return analyze(subject, body).isSpam;
}

}
