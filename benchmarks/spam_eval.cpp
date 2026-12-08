#include <fstream>
#include <iostream>

#include "mail/config.hpp"
#include "mail/display.hpp"
#include "mail/spam_filter.hpp"
#include "mail/strings.hpp"

namespace {
struct Sample {
    std::string id;
    bool spam = false;
    std::string subject, body;
};

bool loadDataset(const std::string& path, std::vector<Sample>& out, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open dataset " + path;
        return false;
    }
    std::string line;
    Sample* cur = nullptr;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("### ", 0) == 0) {
            out.push_back(Sample{});
            cur = &out.back();
            for (const std::string& kv : mail::split(line.substr(4), ' ')) {
                if (kv.rfind("id=", 0) == 0) cur->id = kv.substr(3);
                if (kv.rfind("label=", 0) == 0) cur->spam = kv.substr(6) == "spam";
            }
            continue;
        }
        if (!cur) continue;
        if (cur->subject.empty() && cur->body.empty() && line.rfind("Subject:", 0) == 0) {
            cur->subject = mail::trim(line.substr(8));
            continue;
        }
        cur->body += line + "\n";
    }
    return true;
}

std::string ratio(int num, int den) {
    return den == 0 ? std::string("undefined") : mail::formatDouble(static_cast<double>(num) / den, 3);
}

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv);
    std::string configPath = args.get("--config", "config/server.conf");
    std::string datasetPath = args.get("--dataset", "tests/fixtures/spam/evaluation.txt");
    std::string csvPath = args.get("--csv");

    mail::ServerConfig config;
    std::string error;
    if (!mail::loadConfig(configPath, config, error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    std::vector<Sample> samples;
    if (!loadDataset(datasetPath, samples, error) || samples.empty()) {
        std::cerr << "error: " << (error.empty() ? "empty dataset" : error) << "\n";
        return 1;
    }
    mail::SpamFilter filter(config.spam);

    std::ofstream csv;
    if (!csvPath.empty()) {
        csv.open(csvPath);
        csv << "id,label,score,predicted,outcome,rules\n";
    }

    int tp = 0, fp = 0, tn = 0, fn = 0;
    std::cout << "Dataset: " << datasetPath << " (" << samples.size() << " messages), threshold "
              << mail::formatDouble(filter.threshold()) << "\n\n";
    for (const Sample& s : samples) {
        mail::SpamResult r = filter.analyze(s.subject, s.body);
        std::string outcome;
        if (s.spam && r.isSpam) outcome = "TP", ++tp;
        else if (!s.spam && r.isSpam) outcome = "FP", ++fp;
        else if (!s.spam && !r.isSpam) outcome = "TN", ++tn;
        else outcome = "FN", ++fn;
        std::printf("%-5s %-4s score %6.2f -> %-5s %s  %s\n", s.id.c_str(), s.spam ? "spam" : "ham", r.score,
                    r.isSpam ? "JUNK" : "INBOX", outcome.c_str(), (outcome == "FP" || outcome == "FN") ? "<-- error" : "");
        if (csv) {
            std::string rules = r.summary();
            for (char& c : rules)
                if (c == ',' || c == '"') c = ' ';
            csv << s.id << ',' << (s.spam ? "spam" : "ham") << ',' << mail::formatDouble(r.score, 3) << ','
                << (r.isSpam ? "spam" : "ham") << ',' << outcome << ',' << rules << '\n';
        }
    }
    std::cout << "\nConfusion matrix (positive = spam)\n"
              << "  TP " << tp << "   FP " << fp << "\n"
              << "  FN " << fn << "   TN " << tn << "\n"
              << "Precision = TP/(TP+FP) = " << ratio(tp, tp + fp) << "\n"
              << "Recall    = TP/(TP+FN) = " << ratio(tp, tp + fn) << "\n"
              << "Accuracy  = " << ratio(tp + tn, tp + tn + fp + fn) << "\n"
              << "False positives: " << fp << ", false negatives: " << fn << "\n";
    return 0;
}
