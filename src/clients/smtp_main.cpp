#include <iostream>

#include "mail/client.hpp"
#include "mail/display.hpp"
#include "mail/message.hpp"
#include "mail/strings.hpp"

namespace {
void usage() {
    std::cout << "Usage: smtp_client --from ADDRESS --to ADDRESS [--to ADDRESS ...]\n"
                 "                   --subject TEXT (--body TEXT | --body-file FILE)\n"
                 "                   [--attach FILE ...] [--host 127.0.0.1] [--port 2525] [--quiet]\n"
                 "                   [--tls [--ca config/tls/server.crt]]   (STARTTLS, certificate is verified)\n"
                 "Example:\n"
                 "  smtp_client --from test@mail.local --to test1@mail.local --subject \"Hello\" \\\n"
                 "              --body \"Meeting at 10.\" --attach report.pdf\n";
}

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv, {"--quiet", "--help", "--tls"});
    if (args.has("--help") || !args.has("--from") || !args.has("--to")) {
        usage();
        return args.has("--help") ? 0 : 1;
    }

    mail::OutgoingMessage msg;
    msg.from = mail::toLower(args.get("--from"));
    msg.to = args.all("--to");
    for (std::string& t : msg.to) t = mail::toLower(t);
    msg.subject = args.get("--subject");
    msg.body = args.get("--body");
    if (args.has("--body-file") && !mail::readBinaryFile(args.get("--body-file"), msg.body)) {
        std::cerr << "error: cannot read body file " << args.get("--body-file") << "\n";
        return 1;
    }
    for (const std::string& path : args.all("--attach")) {
        mail::Attachment a;
        if (!mail::readBinaryFile(path, a.data)) {
            std::cerr << "error: cannot read attachment " << path << "\n";
            return 1;
        }
        a.filename = mail::sanitizeFilename(path);
        a.contentType = mail::guessContentType(path);
        std::cout << "Attachment " << a.filename << ": " << a.data.size() << " bytes, FNV-1a "
                  << mail::toHex(mail::fnv1a64(a.data)) << "\n";
        msg.attachments.push_back(std::move(a));
    }
    std::string raw = mail::composeMessage(msg);

    mail::SmtpClient client;
    if (!args.has("--quiet")) client.setTrace([](const std::string& line) { std::cout << line << "\n"; });
    std::string error;
    std::string host = args.get("--host", "127.0.0.1");
    int port = std::stoi(args.get("--port", "2525"));
    if (!client.connect(host, static_cast<uint16_t>(port), error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    bool tls = args.has("--tls");
    mail::SmtpReply hello = tls ? client.ehlo("smtp-client.local") : client.hello("smtp-client.local");
    if (hello.code != 250) {
        std::cerr << "error: HELO rejected: " << hello.code << " " << hello.text << "\n";
        return 1;
    }
    if (tls) {
        if (!client.startTls(args.get("--ca", "config/tls/server.crt"), error)) {
            std::cerr << "error: " << error << "\n";
            return 1;
        }
        hello = client.ehlo("smtp-client.local");
        if (hello.code != 250) {
            std::cerr << "error: EHLO after STARTTLS rejected: " << hello.code << " " << hello.text << "\n";
            return 1;
        }
    }
    mail::SmtpReply result = client.sendMail(msg.from, msg.to, raw);
    client.quit();
    if (result.code == 250) {
        std::cout << "Message accepted: " << result.text << "\n";
        return 0;
    }
    std::cerr << "Message NOT accepted: " << result.code << " " << result.text << "\n";
    return 2;
}
