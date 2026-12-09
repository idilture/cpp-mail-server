# Requirements Traceability Matrix

Proposal requirement → implementation → verification. Status values: **Done**
(implemented and verified by an automated test or recorded run) or **Partial**
(with the reason).

| # | Requirement (proposal) | Implementation | Verification | Status |
|---|---|---|---|---|
| R1 | Multi-client C++ system, no e-mail libraries | whole repository (C++17, POSIX sockets, std library only) | build + all tests | Done |
| R2 | Separate TCP listening ports for SMTP, POP3, IMAP | `MailServer::start`, `acceptClients` (`src/server/mail_server.cpp`) | every integration test uses three ports | Done |
| R3 | Independent session per connection with `std::thread` | `MailServer::acceptClients`, `ClientSession::processCommands` | `concurrent_clients_same_mailbox` (20 clients) | Done |
| R4 | Per-mailbox `std::mutex` protecting shared data | `MailboxManager::Mailbox::mutex` (`src/storage/mailbox_manager.cpp`) | `concurrent_clients_same_mailbox`, `concurrent_conflicting_move_delete_read` | Done |
| R5 | Persistent INBOX, SENT, JUNK, TRASH | `MailboxStorage`, `kFolders` | `persistence_after_restart`, `mailbox_manager_persists_and_reloads`, Docker verify phase | Done |
| R6 | Stored headers, bodies, ids, states, spam scores, attachment metadata | `.eml` + `.meta` records (`serializeMeta`) | `meta_serialization_round_trip`, `persistence_after_restart` | Done |
| R7 | SMTP HELO, MAIL FROM, RCPT TO, DATA, QUIT state machine; invalid sequences → errors | `SMTPHandler` (`src/protocols/smtp_handler.cpp`) | `smtp_invalid_command_sequences_and_syntax`, `smtp_valid_delivery_...` | Done |
| R8 | Accepted messages validated and stored via mailbox manager | `SMTPHandler::submitMessage` | `smtp_validation_rejects_malformed_messages`, `client_disconnect_during_data_stores_nothing` | Done |
| R9 | POP3 authentication, listing, retrieval, deletion | `POP3Handler` | `pop3_authentication`, `pop3_list_and_retrieve_marks_read` | Done |
| R10 | POP3 deletion moves to TRASH after successful session termination; visible via IMAP | `POP3Handler::quit`, `MailboxManager::commitDeletions` | `pop3_dele_then_quit_moves_to_trash_visible_via_imap`, `pop3_dele_then_rset_or_disconnect_keeps_messages`, `pop3_server_shutdown_before_quit_discards_marks` | Done |
| R11 | IMAP folder selection, listing, status updates, message movement | `IMAPHandler` (SELECT, LIST, STATUS, FETCH, STORE, MOVE) | `imap_login_list_select_fetch_store_move` | Done |
| R12 | POP3 and IMAP share synchronized data | single `MailboxManager` instance | `pop3_retr_after_imap_move_reports_error`, Docker verify (identical bytes) | Done |
| R13 | Authentication with local test accounts | `AccountStore`, `config/accounts.conf` | `pop3_authentication`, `imap_users_cannot_see_other_mailboxes` | Done |
| R14 | Incoming-message validation | `parseMessage` + checks in `submitMessage` | `mime_validation_errors`, `smtp_validation_rejects_malformed_messages`, `smtp_oversize_...` | Done |
| R15 | Rule-based spam filter: keywords, links, uppercase, punctuation; threshold; INBOX/JUNK | `SpamFilter` (`src/common/spam_filter.cpp`), weights in `config/server.conf` | `spam_threshold_below_equal_above`, `spam_links_uppercase_punctuation`, `spam_like_message_is_routed_to_junk` | Done |
| R16 | Attachments: MIME-like format, Base64 | `composeMessage`, `parseMessage`, `base64.cpp` | `base64_*`, `mime_round_trip_...`, `attachment_integrity_end_to_end` | Done |
| R17 | Message states (read/unread) | `isRead`, `STORE`, `RETR`/`FETCH BODY` set read | `imap_login_list_select_fetch_store_move`, `pop3_list_and_retrieve_marks_read` | Done |
| R18 | Logging | `Logger` (`MAIL_LOG`), passwords masked | log output in `results/test_report.txt` | Done |
| R19 | Functional tests: invalid commands, persistence, concurrency, spam routing, attachment integrity | `tests/unit`, `tests/integration` (57 tests) | `results/test_report.txt` | Done |
| R20 | CMake build; Docker only for build/test; server runs without Docker | `CMakeLists.txt`, `docker/` | native runs in all tests/benchmarks | Done |
| R21 | Docker integration tests: client-server, mailbox consistency, persistence after restart | `docker/compose.yaml`, `scripts/docker_integration.sh`, `docker_integration_test.cpp` | `results/docker_integration.log` | Done |
| R22 | Message sizes 1 KB, 10 KB, 100 KB, 1 MB | `mail_benchmark --sizes` | `results/benchmark_summary.csv` | Done |
| R23 | 1, 5, 10, 20 concurrent clients, repeated runs, average response time | `mail_benchmark` (barrier start, 10 reps + warm-up) | `results/benchmark_raw.csv` (1440 samples) | Done |
| R24 | Transfer time: transmission start → server acknowledgment; throughput = size / time | `transfer_ms`, per-message and aggregate throughput | `results/benchmark_summary.csv` | Done |
| R25 | Spam evaluation: FP, FN, precision, recall on labelled data | `spam_eval`, `tests/fixtures/spam/*.txt` | `results/spam_evaluation.txt` | Done |

## Additions beyond the proposal (documented, not required)

`EHLO`, `RSET`, `NOOP` (SMTP); `UIDL`, `NOOP` (POP3); `CAPABILITY`, `CLOSE`,
`NOOP` resynchronisation (IMAP); connection limit; idle timeout; maximum line and
message size; rollback of partially stored deliveries; rule breakdown stored with
each message; IMAP `SEARCH` (`imap_search_by_flag_sender_and_subject`);
STARTTLS/STLS with OpenSSL, certificate checking and `require_tls` — the proposal's
"future work: TLS" (`smtp_starttls_encrypts_and_restarts_the_session`, `pop3_stls_and_capa`,
`imap_starttls_then_login_and_idle_over_tls`, `starttls_discards_commands_injected_before_the_handshake`,
`require_tls_blocks_plain_text_logins`, `tls_client_rejects_untrusted_certificate_and_server_without_tls`,
`tls_certificate_is_created_and_loaded`), `wire_tap` demo tool;
IMAP `IDLE` push notifications (`imap_idle_pushes_new_mail_without_polling`,
`imap_idle_reports_flags_and_pop3_deletions`, `imap_idle_needs_done_to_finish`);
salted SHA-256 password hashes (`sha256_known_vectors`,
`account_store_checks_hashed_and_plain_passwords`); block-wise message id
reservation (`message_ids_are_reserved_in_blocks`,
`results/id_allocation_comparison.txt`).
