#pragma once

#include <string>
#include <utility>
#include <vector>

namespace mail {
struct Attachment {
    std::string filename;
    std::string contentType = "application/octet-stream";
    std::string data;
};

struct ParsedMessage {
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::vector<Attachment> attachments;

    std::string header(const std::string& name) const;
};

struct OutgoingMessage {
    std::string from;
    std::vector<std::string> to;
    std::string subject;
    std::string body;
    std::vector<Attachment> attachments;
};

std::string composeMessage(const OutgoingMessage& message);

bool parseMessage(const std::string& raw, ParsedMessage& out, std::string& error);

std::string headerParameter(const std::string& headerValue, const std::string& name);

std::vector<std::string> splitLines(const std::string& text);

std::string dotStuff(const std::string& raw);
}
