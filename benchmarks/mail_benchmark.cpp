#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
#include <numeric>
#include <thread>
#include <vector>

#include "mail/client.hpp"
#include "mail/display.hpp"
#include "mail/message.hpp"
#include "mail/strings.hpp"

namespace {
using Clock = std::chrono::steady_clock;

class Barrier {
public:
    explicit Barrier(size_t count) : count_(count) {}
    void wait() {
        std::unique_lock<std::mutex> lock(m_);
        size_t gen = generation_;
        if (++waiting_ == count_) {
            waiting_ = 0;
            ++generation_;
            cv_.notify_all();
        } else {
            cv_.wait(lock, [&] { return gen != generation_; });
        }
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    size_t count_, waiting_ = 0, generation_ = 0;
};

std::string makePayload(size_t bytes) {
    static const char* words[] = {"network", "socket", "packet", "stream", "server", "client", "message",
                                  "folder", "thread", "buffer", "protocol", "session", "storage", "layer"};
    std::string out;
    out.reserve(bytes);
    size_t lineLen = 0, w = 0;
    while (out.size() < bytes) {
        std::string word = words[w++ % 14];
        if (lineLen + word.size() + 1 > 76) {
            out += "\r\n";
            lineLen = 0;
            continue;
        }
        if (lineLen) {
            out += ' ';
            ++lineLen;
        }
        out += word;
        lineLen += word.size();
    }
    out.resize(bytes);
    if (bytes >= 2) {
        out[bytes - 2] = '\r';
        out[bytes - 1] = '\n';
    }
    return out;
}

struct Sample {
    size_t sizeBytes, clients;
    int rep, client;
    bool ok;
    double transferMs, sessionMs;
    size_t messageBytes, wireBytes;
};

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    double idx = p * (v.size() - 1);
    size_t lo = static_cast<size_t>(idx);
    size_t hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (v[hi] - v[lo]) * (idx - lo);
}

std::vector<size_t> parseList(const std::string& s) {
    std::vector<size_t> out;
    for (const std::string& p : mail::split(s, ','))
        if (!mail::trim(p).empty()) out.push_back(std::stoul(mail::trim(p)));
    return out;
}

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv, {"--help"});
    if (args.has("--help")) {
        std::cout << "Usage: mail_benchmark [--host 127.0.0.1] [--port 2525] [--sizes 1000,10000,100000,1000000]\n"
                     "                      [--clients 1,5,10,20] [--reps 5] [--warmup 1]\n"
                     "                      [--raw results/benchmark_raw.csv] [--summary results/benchmark_summary.csv]\n";
        return 0;
    }
    const std::string host = args.get("--host", "127.0.0.1");
    const uint16_t port = static_cast<uint16_t>(std::stoi(args.get("--port", "2525")));
    const std::vector<size_t> sizes = parseList(args.get("--sizes", "1000,10000,100000,1000000"));
    const std::vector<size_t> clientCounts = parseList(args.get("--clients", "1,5,10,20"));
    const int reps = std::stoi(args.get("--reps", "5"));
    const int warmup = std::stoi(args.get("--warmup", "1"));
    const std::string rawPath = args.get("--raw", "results/benchmark_raw.csv");
    const std::string summaryPath = args.get("--summary", "results/benchmark_summary.csv");
    const std::string sender = "bench@external.test";
    const std::string recipient = args.get("--recipient", "test1@mail.local");

    std::ofstream raw(rawPath), summary(summaryPath);
    if (!raw || !summary) {
        std::cerr << "cannot open output files\n";
        return 1;
    }
    raw << "payload_bytes,clients,rep,client,ok,transfer_ms,session_ms,message_bytes,wire_bytes\n";
    summary << "payload_bytes,clients,samples,failures,mean_transfer_ms,median_transfer_ms,p95_transfer_ms,"
               "min_transfer_ms,max_transfer_ms,mean_session_ms,mean_per_message_throughput_MBps,"
               "mean_run_wall_ms,aggregate_throughput_MBps\n";

    for (size_t size : sizes) {
        mail::OutgoingMessage msg;
        msg.from = sender;
        msg.to = {recipient};
        msg.subject = "benchmark payload " + std::to_string(size);
        msg.body = makePayload(size);
        const std::string message = mail::composeMessage(msg);
        const std::string wire = mail::SmtpClient::prepareData(message);

        for (size_t clients : clientCounts) {
            std::vector<Sample> samples;
            std::vector<double> runWallMs;
            for (int rep = -warmup; rep < reps; ++rep) {
                std::vector<Sample> runSamples(clients);
                Barrier barrier(clients + 1);
                std::vector<Clock::time_point> ackTimes(clients);
                std::vector<std::thread> threads;
                for (size_t c = 0; c < clients; ++c) {
                    threads.emplace_back([&, c] {
                        Sample& s = runSamples[c];
                        s = Sample{size, clients, rep, static_cast<int>(c), false, 0, 0, message.size(), wire.size()};
                        barrier.wait();
                        Clock::time_point sessionStart = Clock::now();
                        mail::SmtpClient client;
                        std::string error;
                        if (!client.connect(host, port, error)) return;
                        if (client.hello("bench").code != 250 ||
                            client.command("MAIL FROM:<" + sender + ">").code != 250 ||
                            client.command("RCPT TO:<" + recipient + ">").code != 250 ||
                            client.command("DATA").code != 354)
                            return;
                        Clock::time_point t0 = Clock::now();
                        mail::SmtpReply r = client.sendPreparedData(wire);
                        Clock::time_point t1 = Clock::now();
                        ackTimes[c] = t1;
                        client.quit();
                        s.ok = r.code == 250;
                        s.transferMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
                        s.sessionMs = std::chrono::duration<double, std::milli>(t1 - sessionStart).count();
                    });
                }
                barrier.wait();
                Clock::time_point runStart = Clock::now();
                for (auto& t : threads) t.join();
                Clock::time_point lastAck = runStart;
                for (auto& t : ackTimes) lastAck = std::max(lastAck, t);
                if (rep < 0) continue;
                runWallMs.push_back(std::chrono::duration<double, std::milli>(lastAck - runStart).count());
                for (const Sample& s : runSamples) {
                    samples.push_back(s);
                    raw << s.sizeBytes << ',' << s.clients << ',' << s.rep << ',' << s.client << ',' << (s.ok ? 1 : 0)
                        << ',' << mail::formatDouble(s.transferMs, 4) << ',' << mail::formatDouble(s.sessionMs, 4)
                        << ',' << s.messageBytes << ',' << s.wireBytes << '\n';
                }
            }

            std::vector<double> transfer, session, perMsgThroughput;
            size_t failures = 0;
            for (const Sample& s : samples) {
                if (!s.ok) {
                    ++failures;
                    continue;
                }
                transfer.push_back(s.transferMs);
                session.push_back(s.sessionMs);
                perMsgThroughput.push_back((size / 1e6) / (s.transferMs / 1000.0));
            }
            auto mean = [](const std::vector<double>& v) {
                return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 0.0) / v.size();
            };
            double meanWall = mean(runWallMs);
            double aggregate = meanWall > 0 ? (clients * size / 1e6) / (meanWall / 1000.0) : 0;
            summary << size << ',' << clients << ',' << transfer.size() << ',' << failures << ','
                    << mail::formatDouble(mean(transfer), 4) << ',' << mail::formatDouble(percentile(transfer, 0.5), 4)
                    << ',' << mail::formatDouble(percentile(transfer, 0.95), 4) << ','
                    << mail::formatDouble(transfer.empty() ? 0 : *std::min_element(transfer.begin(), transfer.end()), 4)
                    << ','
                    << mail::formatDouble(transfer.empty() ? 0 : *std::max_element(transfer.begin(), transfer.end()), 4)
                    << ',' << mail::formatDouble(mean(session), 4) << ','
                    << mail::formatDouble(mean(perMsgThroughput), 3) << ',' << mail::formatDouble(meanWall, 4) << ','
                    << mail::formatDouble(aggregate, 3) << '\n';
            summary.flush();
            raw.flush();
            std::printf("size %8zu B  clients %2zu  ok %3zu fail %zu  mean transfer %9.3f ms  p95 %9.3f ms  "
                        "per-msg %8.2f MB/s  aggregate %8.2f MB/s\n",
                        size, clients, transfer.size(), failures, mean(transfer), percentile(transfer, 0.95),
                        mean(perMsgThroughput), aggregate);
        }
    }
    return 0;
}
