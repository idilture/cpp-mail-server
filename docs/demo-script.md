# Live Demonstration Script (offline, native macOS)

Preparation (once):
```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 2
rm -rf data demo-saved           # generated mail data only
printf 'binary\0demo\xff\x00file' > demo.bin
```
Open three terminals in the project directory. Terminal 1 runs the server for
the whole demo.

| Step | Terminal | Command | What to say / show |
|---|---|---|---|
| 1 | T1 | `./build/mail_server` | Three listening ports 2525/2110/2143 on 127.0.0.1; one thread per session |
| 2 | T2 | `./build/smtp_client --from test@mail.local --to test1@mail.local --subject "Project meeting" --body "See you at 10."` | Transcript: 220 → HELO 250 → MAIL 250 → RCPT 250 → DATA 354 → 250 only after storage |
| 3 | T2 | `./build/imap_client --quiet --user test --pass test select:SENT list` and `--user test1 --pass test1 select:INBOX list` | SENT copy for the local sender, INBOX copy for test1, same delivery id |
| 4 | T2 | `./build/smtp_client --quiet --from promo@external.test --to test1@mail.local --subject "WINNER!!! Claim your FREE prize" --body "CLICK HERE http://win.example"` then `imap_client ... select:JUNK list` | Score and rule breakdown, score ≥ 5.0 → JUNK |
| 5 | T2 | `./build/smtp_client --quiet --from test@mail.local --to test1@mail.local --subject "File" --body "attached" --attach demo.bin` then `./build/imap_client --quiet --user test1 --pass test1 --save-dir demo-saved select:INBOX read:2` and `cmp demo.bin demo-saved/demo.bin && echo identical` | Base64 + multipart; FNV-1a hash and `cmp` prove byte equality |
| 6 | T2 | `./build/pop3_client --user test1 --pass test1 list retr:1` | POP3 multi-line response, read flag set |
| 7 | T2 | `./build/pop3_client --user test1 --pass test1 dele:1 quit` then `imap_client ... folders select:TRASH list` | Deferred deletion: committed on QUIT → TRASH, visible via IMAP |
| 8 | T2 | `./build/pop3_client --user test1 --pass test1 dele:1 abort` then `imap_client ... folders` | Disconnect without QUIT: marks discarded, INBOX unchanged |
| 9 | T2 | `./build/imap_client --user test1 --pass test1 select:INBOX unseen:1 seen:1 move:1:JUNK folders` | STORE ±FLAGS (\Seen), MOVE → EXPUNGE |
| 9b | T2 | `./build/imap_client --user test1 --pass test1 select:INBOX search:unseen search:from:test@mail.local search:subject:project` | IMAP SEARCH: server filters by flag, sender, subject and returns sequence numbers |
| 9c | T3+T2 | T3: `./build/imap_client --user test1 --pass test1 select:INBOX idle:120`; then in T2 send a mail with `smtp_client` | IMAP IDLE: the mail appears in T3 at once without any command (server push via `poll()` + pipe) |
| 9d | T3+T2 | T3: `./build/wire_tap --listen 2626 --to 2110`; T2: `./build/pop3_client --port 2626 --user test1 --pass test1 retr:1 quit`, then the same with `--tls` | STARTTLS: without TLS, `PASS test1` and the whole mail are readable on the wire; with TLS only ciphertext after `STLS`. Optional: `sudo tcpdump -i lo0 -A 'tcp port 2110'` shows the same |
| 10 | T2+T3 | run `pop3_client` interactive (no actions) in T3 and `imap_client` in T2 at the same time; or `./build/integration_tests concurrent` | Per-mailbox mutex; one mailbox locked at a time; I/O outside the lock |
| 11 | T1 | Ctrl+C, start `./build/mail_server` again, then `imap_client ... folders` | Persistence: folders, flags, scores, attachments survive restart |
| 12 | — | open `results/benchmark_summary.csv`, `results/spam_evaluation.txt` (or report charts) | Recorded results with limitations (loopback, small synthetic dataset) |

## Backup demo (if time is short)
`ctest --test-dir build --output-on-failure` (57 tests in ~8 s) and show
`results/` (previously recorded evidence, clearly labelled as such).

## Recovery
* Port in use → `lsof -nP -iTCP:2525 -sTCP:LISTEN`, stop the old server, or use
  `--smtp-port 2526 --pop3-port 2111 --imap-port 2144` and the clients' `--port`.
* Stale data → stop the server, `rm -rf data`, restart.
* Docker is not needed for the demo; quit Docker Desktop before measuring.

## Rehearsal checklist
- [ ] Release build is fresh, `ctest` passes
- [ ] `data/` removed, `demo.bin` created
- [ ] Terminals open in the project folder, large font
- [ ] Wi-Fi not required (everything on 127.0.0.1)
- [ ] Report PDF and `results/` open in a viewer as backup
