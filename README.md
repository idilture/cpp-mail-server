# Multi-Client E-mail System Based on SMTP, POP3, and IMAP Concepts

**Author:** İdil Türe (230303020) — Computer Engineering, Istanbul Arel University
**Course:** BLM431 Computer Networks — final project

A local, educational e-mail system written entirely in C++17 with POSIX TCP sockets.
One concurrent server exposes three separate ports for simplified SMTP-, POP3- and
IMAP-like protocols. Messages are stored persistently in per-user `INBOX`, `SENT`,
`JUNK` and `TRASH` folders, filtered by a transparent rule-based spam filter and may
carry Base64-encoded attachments in a simplified MIME-like format.

> This is **not** an RFC-compliant mail server and is not meant for the Internet: no
> DNS/MX relay and no SMTP AUTH. Sessions can be encrypted with STARTTLS (OpenSSL);
> without it, passwords travel in plain text over the socket. See *Limitations*.

## Quick start (macOS, Apple Silicon, no Docker needed)

```sh
brew install openssl@3                            # only dependency (TLS); found by CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure        # unit + integration + spam evaluation
./build/mail_server --make-cert                   # once: self-signed test certificate in config/tls/
./build/mail_server --config config/server.conf   # Ctrl+C to stop
```

The certificate and its private key are **not** in the repository (`config/tls/` is
git-ignored), so after every fresh clone run `./build/mail_server --make-cert` once.
Without it the server still starts, prints `TLS=off` and a warning, and `--tls` clients
get `STARTTLS refused ... TLS not available`.

### Running it on another computer

The server and clients use POSIX sockets, so they build natively on **macOS and Linux**.
Requirements: a C++17 compiler, CMake ≥ 3.16 and OpenSSL ≥ 3 (development headers).

| System | Install once | Then |
|---|---|---|
| macOS | `xcode-select --install` and `brew install cmake openssl@3` | the commands above |
| Ubuntu 22.04+ / Debian 12+ | `sudo apt install g++ cmake make libssl-dev` | the commands above |
| Windows 10/11 | WSL2 with Ubuntu (`wsl --install`), then the Ubuntu line inside WSL | the commands above, inside WSL |
| Any system with Docker | Docker Desktop only | `docker compose -f docker/compose.yaml build` |

The Docker command compiles the project on Debian and runs all tests during the image
build (no local compiler needed); `./scripts/docker_integration.sh` (macOS, Linux or
WSL) additionally runs the client–server restart test in containers. A downloaded ZIP
contains no build output, no mail data and no TLS certificate, so start with the
commands above, including `--make-cert`. If CMake reports that OpenSSL was not found,
install it as shown or pass `-DOPENSSL_ROOT_DIR=/path/to/openssl`. OpenSSL 3.x and 4.x
both work.

Default ports (bound to `127.0.0.1`): **SMTP 2525**, **POP3 2110**, **IMAP 2143**.
Test accounts (fictional): `test/test`, `test1/test1`, `test2/test2`, `test3/test3`
in domain `mail.local`. `config/accounts.conf` stores only a salted SHA-256 hash of
each password; a new line is created with `./build/mail_server --hash-password USER PASSWORD`.

In a second terminal:

```sh
# Send a message with an attachment (SMTP)
./build/smtp_client --from test@mail.local --to test1@mail.local \
    --subject "Project meeting" --body "See you at 10." --attach README.md

# Spam-like message -> routed to JUNK
./build/smtp_client --from promo@external.test --to test1@mail.local \
    --subject "WINNER!!! Claim your FREE prize" --body "CLICK HERE http://win.example"

# IMAP: folders, list, read, mark, move (script mode; omit actions for a menu)
./build/imap_client --user test1 --pass test1 folders select:INBOX list read:1 seen:1
./build/imap_client --user test1 --pass test1 select:JUNK list move:1:INBOX
./build/imap_client --user test1 --pass test1 select:INBOX search:unseen search:from:test@mail.local

# IMAP IDLE: wait for new mail; send a mail from another terminal and it appears at once
./build/imap_client --user test1 --pass test1 select:INBOX idle:60

# POP3: list, retrieve (save attachments), delete, commit with QUIT
./build/pop3_client --user test1 --pass test1 --save-dir saved list retr:1 dele:1 quit
cmp README.md saved/README.md && echo "attachment identical"

# STARTTLS: any client with --tls upgrades the connection and verifies the server
# certificate against config/tls/server.crt (or --ca FILE)
./build/pop3_client --tls --user test1 --pass test1 list quit

# See what the network sees: wire_tap relays port 2626 -> 2110 and prints every byte
./build/wire_tap --listen 2626 --to 2110
./build/pop3_client --port 2626 --user test1 --pass test1 retr:1 quit         # password and mail readable
./build/pop3_client --port 2626 --tls --user test1 --pass test1 retr:1 quit   # only ciphertext after STLS
```

Every client prints the protocol transcript (`C:` / `S:` lines); `--quiet` hides it.
The server can also be tested by hand with `nc 127.0.0.1 2525`.

## Repository layout

| Path | Contents |
|---|---|
| `include/mail/` | Public headers of the core library (`mailcore`) |
| `src/common/` | Strings, Base64, SHA-256, MIME-like messages, sockets/framing, TLS (OpenSSL), logger, config, spam filter |
| `src/storage/` | `MailboxStorage` (files) and `MailboxManager` (per-mailbox mutex + index) |
| `src/protocols/` | `SMTPHandler`, `POP3Handler`, `IMAPHandler` state machines |
| `src/server/` | `MailServer` (3 listeners, thread per session), `ClientSession`, `main` |
| `src/clients/` | Reusable `SmtpClient`/`Pop3Client`/`ImapClient` + three CLI programs |
| `tests/unit/`, `tests/integration/` | C++ tests run by CTest; Docker test client |
| `tests/fixtures/spam/` | Labelled synthetic spam/ham datasets (tuning, evaluation) |
| `benchmarks/` | `mail_benchmark` (performance) and `spam_eval` (precision/recall) |
| `tools/` | `wire_tap`: a relay that prints the bytes on the wire (plain text vs TLS demo) |
| `config/` | `server.conf` (native), `docker.conf`, `bench.conf`, `accounts.conf` |
| `docker/`, `scripts/` | Dockerfile, compose file, orchestration scripts (no test logic) |
| `docs/` | Protocol specification, traceability matrix, demo script, Q&A guide |
| `results/` | Recorded evidence: test report, benchmark CSVs, spam evaluation, Docker log |
| `report/` | Final LaTeX report (`230303020_TURE_final.tex`) and its PDF |

## Building blocks

- **Server and concurrency.** `MailServer` binds three listening sockets and runs one
  accept thread per port. Each accepted connection gets its own `ClientSession` in a
  `std::thread` with its own protocol handler (state machine). Threads are tracked and
  joined (no detached threads); `stop()` wakes blocked sessions with `shutdown()`.
- **Framing.** `LineReader` assembles CRLF lines from an arbitrary sequence of `recv()`
  calls (split and coalesced commands) with a maximum line length; `sendAll()` loops over
  partial `send()`s. `SIGPIPE` is disabled (`SO_NOSIGPIPE` / `MSG_NOSIGNAL`).
- **Mailboxes.** A mailbox is one user's set of folders. Each mailbox has its own
  `std::mutex`; an operation locks exactly one mailbox, so there is no lock-ordering
  deadlock. Socket I/O and large file writes happen outside the lock.
- **Persistence.** `data/users/<user>/<id>.eml` (raw bytes, written once) and
  `<id>.meta` (length-prefixed record: folder, read flag, spam score, rule breakdown,
  attachment metadata …). Every write uses *temp file + rename*. The `.meta` file is
  the commit point; ids come from a persisted counter and are never reused. The counter
  reserves ids in blocks of 64, so `data/next_id` is written once per block instead of
  once per message.
- **SMTP** `HELO/EHLO, MAIL FROM, RCPT TO, DATA, RSET, NOOP, QUIT`; wrong order → `503`.
  `250` after `DATA` is sent only after every recipient copy (and the sender's `SENT`
  copy) has been committed; otherwise stored copies are rolled back and `451` is sent.
- **POP3** `USER, PASS, STAT, LIST, UIDL, RETR, DELE, RSET, NOOP, QUIT` over `INBOX`.
  `DELE` only marks; a successful `QUIT` moves the marked messages to `TRASH`, which
  IMAP can see immediately. `RSET` or a disconnect discards the marks.
- **IMAP-like** tagged commands `LOGIN, LIST, STATUS, SELECT, FETCH (SUMMARY|FLAGS|BODY),
  STORE ±FLAGS (\Seen), MOVE, SEARCH (ALL|SEEN|UNSEEN|FROM|SUBJECT), IDLE, NOOP, CLOSE, LOGOUT`.
  `IDLE` keeps the connection open and the server pushes `EXISTS`, `EXPUNGE` and flag
  changes as they happen, so the client does not have to poll.
- **STARTTLS.** `STARTTLS` (SMTP, IMAP) and `STLS` (POP3) upgrade the open TCP
  connection to TLS 1.2+ with OpenSSL; the server then restarts the protocol state
  (SMTP needs a new `EHLO`). Bytes the client sent before the handshake are discarded,
  so plain-text commands cannot be injected into the encrypted session. Clients verify
  the server certificate and host name. `require_tls = true` refuses logins and `MAIL`
  on unencrypted connections. `mail_server --make-cert` creates a self-signed P-256
  certificate for `localhost`/`127.0.0.1`.
- **Accounts.** Passwords are checked against a salted SHA-256 hash (own implementation,
  tested with the official test vectors) using a constant-time comparison.
- **Spam filter.** Weighted keywords, links, uppercase ratio and punctuation; score ≥
  threshold → `JUNK`. Weights and threshold are in `config/server.conf`.
- **Attachments.** `multipart/mixed` with Base64 parts; binary-safe, verified byte for
  byte in tests (null bytes, empty file, all padding cases).

Details: [`docs/protocol-spec.md`](docs/protocol-spec.md).

## Tests and evidence

```sh
ctest --test-dir build --output-on-failure      # 25 unit + 32 integration tests
./scripts/run_benchmark.sh --reps 10 --warmup 1  # Release build, native, writes results/
./build/spam_eval --dataset tests/fixtures/spam/evaluation.txt --csv results/spam_evaluation.csv
./scripts/docker_integration.sh                  # needs Docker Desktop running
```

Recorded results (Apple M3, 8 GB, macOS 27.2, Apple clang 21, Release, loopback) are in
`results/` and discussed in the final report. Summary: all 16 benchmark configurations
(1 KB–1 MB × 1–20 clients, 10 repetitions each) completed with 0 failures; mean transfer
time for 1 MB grew from 34 ms (1 client) to 125 ms (20 clients) while aggregate throughput
rose to ≈150 MB/s. Reserving message ids in blocks raised small-message throughput by
about 9–28 % (`results/id_allocation_comparison.txt`). On the 40-message evaluation set the spam filter reached precision
0.929 and recall 0.650.

## Troubleshooting

- *`TLS=off` at startup or `TLS not available`*: no certificate yet (for example after a
  fresh clone) — run `./build/mail_server --make-cert` and restart the server.
- *`server certificate rejected`*: the client trusts a different certificate than the
  server uses (e.g. the certificate was re-created) — pass the current one with
  `--ca config/tls/server.crt` or restart the server after `--make-cert`.
- *Address already in use*: another process uses the port —
  `lsof -nP -iTCP:2525 -sTCP:LISTEN`, or start with `--smtp-port 2526` etc.
- *Reset the demo data*: stop the server and delete the `data/` directory of this project
  (it only contains generated mail).
- Bind address vs destination: the server binds `127.0.0.1` (local only); clients connect
  to `127.0.0.1`. In Docker the server binds `0.0.0.0` and the tester uses the service name
  `mailserver`.

## Limitations (honest scope)

Simplified subsets of SMTP/POP3/IMAP only; TLS only via STARTTLS with a self-signed test
certificate (no implicit-TLS ports, no client certificates), no SMTP AUTH (`MAIL FROM` is
not authenticated), passwords are sent unencrypted unless the client uses STARTTLS (or
`require_tls` is set), no relay/DNS, fixed four folders, no full IMAP
UID semantics, writes are not `fsync`ed (survive process restarts, not necessarily power
loss), rule-based spam filter evaluated on a small synthetic dataset.
