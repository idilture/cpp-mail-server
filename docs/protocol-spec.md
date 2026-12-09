# Protocol Specification (simplified, educational)

This document defines exactly what the server implements. The protocols are
**inspired by** RFC 5321 (SMTP), RFC 1939 (POP3) and RFC 9051 (IMAP4rev2); they
are deliberately reduced subsets and are **not** claimed to be standards-compliant
or compatible with commercial mail clients.

## 1. Transport and framing (all protocols)

| Item | Value |
|---|---|
| Transport | TCP, IPv4/IPv6 via `getaddrinfo`; default bind `127.0.0.1` |
| Ports | SMTP-like `2525`, POP3-like `2110`, IMAP-like `2143` (configurable) |
| Line terminator | CRLF; a bare LF is also accepted from clients |
| Max command/data line | `max_line_bytes` (default 8192). Longer → error reply, connection closed |
| Max message size | `max_message_bytes` (default 8 MiB). Larger → `552` after the end marker |
| Idle timeout | `idle_timeout_seconds` (default 300) → protocol-specific error, close |
| Max sessions | `max_connections` (default 64). Extra connections receive a busy reply and are closed |
| TLS | STARTTLS upgrade on all three ports when `tls_cert_file`/`tls_key_file` exist (OpenSSL, TLS 1.2 minimum). `require_tls = true` refuses logins and `MAIL` before the upgrade |

TCP is a byte stream: the server buffers received bytes and extracts complete
lines, so one command may arrive in several segments and several (pipelined)
commands may arrive in one segment. Replies are written with a loop until all
bytes are sent. A partial last line before EOF is discarded.

**STARTTLS sequence (same idea in all three protocols).** The client asks for TLS
(`STARTTLS` / `STLS`), the server answers positively in plain text, then both sides
run the TLS handshake on the same TCP connection and continue with the same line
protocol inside TLS. The server:

1. discards any bytes the client sent after the STARTTLS command and before the
   handshake (they were not protected, so they must not be executed);
2. resets the session: SMTP goes back to *Connected* (a new `EHLO` is required),
   POP3 forgets a pending `USER`, IMAP stays *Not authenticated*;
3. stops advertising STARTTLS and refuses a second STARTTLS.

Clients (`--tls`) trust only the certificate given with `--ca` (default
`config/tls/server.crt`) and check that it was issued for the host they connect
to (`localhost` / `127.0.0.1` in the test certificate).

## 2. SMTP-like submission (port 2525)

### States
```
Connected --HELO/EHLO--> Greeted --MAIL FROM--> MailFrom --RCPT TO--> RcptTo
RcptTo --RCPT TO--> RcptTo          RcptTo --DATA (354)--> Data
Data --"." line--> Greeted (after 250 / 4xx / 5xx)
RSET: any (except Data) --> Greeted (or stays Connected)     QUIT: any --> closed (221)
```

### Commands
| Command | Valid in | Success | Errors |
|---|---|---|---|
| `HELO <name>` / `EHLO <name>` | any | `250` (EHLO: multi-line, `SIZE`, `STARTTLS` while available) | `501` missing argument |
| `STARTTLS` | Greeted | `220 2.0.0 Ready to start TLS`, then handshake; state → Connected | `501` with arguments; `503` before EHLO, during a transaction or when TLS is active; `454` TLS not configured |
| `MAIL FROM:<addr>` | Greeted | `250` | `503` before HELO or nested; `501` syntax/invalid address; `530` if `require_tls` and not encrypted |
| `RCPT TO:<addr>` | MailFrom, RcptTo | `250` | `503` without MAIL; `501` syntax; `550` unknown user or foreign domain (no relaying); `452` too many recipients |
| `DATA` | RcptTo | `354` | `503` without RCPT; `501` if arguments are given |
| message lines + `.` | Data | `250 2.0.0 OK queued as <delivery-id> (spam score S/T -> FOLDER)` | `552` too large; `554` validation failed; `451` storage error |
| `RSET` | any | `250` | — |
| `NOOP` | any | `250` | — |
| `QUIT` | any | `221`, close | — |
| `VRFY`, `EXPN`, `AUTH`, `TURN` | — | — | `502` not implemented |
| anything else | — | — | `500` |

* Envelope vs. headers: `MAIL FROM`/`RCPT TO` (envelope) decide delivery; the
  `From:`/`To:` headers are part of the content. `MAIL FROM` is **not**
  authenticated (no SMTP AUTH).
* Recipients must be `<user>@<domain>` with a configured local account. Duplicates
  are ignored.
* **Dot-stuffing:** a content line starting with `.` is sent with an extra `.`;
  the server removes it. The line `.` alone ends the message.
* **Validation:** header block with `Name: value` lines (folding allowed), a valid
  `From:` address, well-formed multipart structure with closing boundary, valid
  Base64 in encoded parts, ≤ 20 attachments.
* **Delivery:** spam score `S` is computed; `S ≥ T` → `JUNK`, else `INBOX`. One copy
  per recipient. If the envelope sender is a local account, an additional copy is
  stored in the sender's `SENT` folder (marked read). All copies share a
  `delivery-id` but have distinct message ids.
* **Acknowledgment guarantee:** `250` is sent only after *all* copies have been
  committed (data file + metadata file renamed into place). If any store fails,
  already stored copies are removed and `451` is returned. A client disconnect
  before `.` stores nothing.

## 3. POP3-like retrieval (port 2110)

| State | Commands |
|---|---|
| any | `CAPA` → `USER`, `UIDL`, and `STLS` while it is available |
| AUTHORIZATION | `STLS` (→ `+OK begin TLS negotiation`, then handshake), `USER name`, `PASS password`, `QUIT` |
| TRANSACTION | `STAT`, `LIST [n]`, `UIDL [n]`, `RETR n`, `DELE n`, `RSET`, `NOOP`, `QUIT` |
| UPDATE | entered by `QUIT` in TRANSACTION |

* Replies: `+OK ...` / `-ERR ...`. Multi-line replies (`LIST`, `UIDL`, `RETR`) end
  with a line containing only `.`; lines starting with `.` are byte-stuffed.
* POP3 exposes **only `INBOX`**. At login a snapshot is taken: message numbers
  `1..n` are session-local and fixed for the session; `UIDL` shows the stable
  internal id.
* Three failed logins close the connection. Commands before login → `-ERR`.
  With `require_tls`, `USER`/`PASS` before `STLS` → `-ERR TLS required`.
* `RETR` marks the message as read (visible via IMAP). If the message was moved
  out of `INBOX` by another session, `RETR` returns `-ERR`.
* **Project-specific deletion:** `DELE n` only marks the message in this session
  (it disappears from `LIST`/`STAT` of this session). On `QUIT` all marked
  messages that are still in `INBOX` are moved to **`TRASH`** under the mailbox
  lock, then `+OK k message(s) moved to TRASH` is sent. `RSET` clears marks.
  A disconnect, timeout or server shutdown before `QUIT` discards the marks —
  the mailbox is unchanged. If the storage commit fails, `-ERR` reports how
  many messages were committed (never a premature success).
* Difference from RFC 1939: real POP3 deletes messages permanently and locks the
  maildrop; here deleted messages go to `TRASH` and concurrent sessions are
  allowed (protected by the per-mailbox mutex).

## 4. IMAP-like mailbox access (port 2143)

Every request is `<tag> <COMMAND> [args]`; strings may be `"quoted"` (with `\"`
and `\\` escapes). Responses: zero or more untagged `* ...` lines, then
`<tag> OK|NO|BAD <text>`. `NO` = operation failed, `BAD` = syntax/state error.

| Command | State | Response |
|---|---|---|
| `CAPABILITY`, `NOOP`, `LOGOUT` | any | `NOOP` in Selected re-synchronises and reports `* n EXISTS`; `LOGOUT` → `* BYE` |
| `STARTTLS` | not authenticated | `OK Begin TLS negotiation now`, then handshake; `NO` if TLS is not configured, `BAD` if already active or after LOGIN |
| `LOGIN user password` | not authenticated | `OK` / `NO [AUTHENTICATIONFAILED]`; `NO [PRIVACYREQUIRED]` if `require_tls` and not encrypted (CAPABILITY then shows `LOGINDISABLED`) |
| `LIST [ref pattern]` | authenticated | `* LIST () "/" INBOX` … for the four folders |
| `STATUS folder` | authenticated | `* STATUS F (MESSAGES n UNSEEN u)` |
| `SELECT folder` | authenticated | `* FLAGS (\Seen)`, `* n EXISTS`, `* OK [UNSEEN u]`, `OK [READ-WRITE]` |
| `FETCH set SUMMARY` | selected | `* s FETCH (UID id FLAGS (...) SIZE b FROM "..." SUBJECT "..." DATE "..." SPAM x ATTACHMENTS k FILES "name:size,..." RULES "...")` |
| `FETCH set FLAGS` | selected | `* s FETCH (UID id FLAGS (...))` |
| `FETCH set BODY` (`BODY[]`, `RFC822`) | selected | `* s FETCH (UID id FLAGS (\Seen) BODY[] {N}` CRLF + N raw bytes + `)`; sets `\Seen` |
| `STORE set +FLAGS (\Seen)` / `-FLAGS` / `FLAGS` | selected | `* s FETCH (UID id FLAGS (...))` per message |
| `MOVE set folder` | selected | `* s EXPUNGE` per moved message (highest first), `OK` |
| `SEARCH key...` | selected | `* SEARCH s1 s2 ...` (sequence numbers of matching messages, may be empty) |
| `IDLE` … `DONE` | selected | `+ idling`, then pushed `* n EXISTS` + `* OK New mail from s: "subject"`, `* s EXPUNGE`, `* s FETCH (UID id FLAGS (...))`; after the client sends `DONE`: `OK IDLE terminated` |
| `CLOSE` / `UNSELECT` | selected | back to authenticated |

* Sequence sets: `n`, `a:b`, `a:*`, `*`, comma lists. Numbers refer to the
  snapshot taken at `SELECT`/`NOOP`; after `MOVE` the remaining messages are
  renumbered (as signalled by `EXPUNGE`).
* `UID` is the persistent internal id — stable across restarts, but this is not a
  full implementation of IMAP UID semantics (no `UIDVALIDITY`, no `UID` commands).
* `SEARCH` keys: `ALL`, `SEEN`, `UNSEEN`, `FROM text`, `SUBJECT text`. Several keys
  are combined with AND; text matching is a case-insensitive substring match on
  the envelope sender and the subject. Example: `a1 SEARCH FROM test@mail.local UNSEEN` (a substring match, so `FROM test` would also match `test1@...`).
* `IDLE` (RFC 2177 idea): after `+ idling` the client sends nothing until it sends
  the untagged line `DONE`. Meanwhile any change to the user's selected folder (new
  delivery, POP3 `QUIT`, `STORE` or `MOVE` from another session) is pushed at once.
  Any other line than `DONE` ends IDLE with `BAD`. The normal idle timeout still applies.
* Only the `\Seen` flag exists. Folders are fixed: `INBOX`, `SENT`, `JUNK`,
  `TRASH` (case-insensitive names). A user can only access their own mailbox.
* If a message in the snapshot was moved by another session, `FETCH` reports
  `* OK [EXPIRED] ...` and `STORE`/`MOVE` fail with `NO`.

## 5. Message format (simplified MIME-like)

```
From: test@mail.local
To: test1@mail.local
Subject: Report
Date: Thu, 05 Nov 2026 10:00:00 +0000
MIME-Version: 1.0
Content-Type: multipart/mixed; boundary="=_mailsys_<random hex>"

This is a multi-part message in a simplified MIME-like format.
--=_mailsys_<random hex>
Content-Type: text/plain; charset=utf-8
Content-Transfer-Encoding: 8bit

<text body>
--=_mailsys_<random hex>
Content-Type: application/pdf; name="report.pdf"
Content-Transfer-Encoding: base64
Content-Disposition: attachment; filename="report.pdf"

<Base64, 76 characters per line>
--=_mailsys_<random hex>--
```

* Without attachments: `Content-Type: text/plain`, body directly after the blank line.
* The boundary is random and checked not to occur in the body.
* Base64 (RFC 4648 alphabet, `=` padding) turns every 3 bytes into 4 characters:
  ~33 % expansion plus CRLF every 76 characters (~36.8 % on the wire). It is an
  encoding, **not** encryption.
* File names are reduced to their base name and `[A-Za-z0-9._-]` (no path traversal).

## 6. Spam scoring

Scored text: `Subject + "\n" + text body` (attachments are not scored).

| Rule | Points (default weights) |
|---|---|
| keywords (whole words/phrases, case-insensitive, list in config) | 1.5 × min(hits, 6) |
| links (tokens with `http://`, `https://`, `www.`) | 1.0 × min(links, 5) |
| uppercase (ASCII letters ≥ 20 and upper/letters ≥ 0.4) | 4.0 × ratio |
| punctuation (`!` count + runs of ≥2 `?`) | 0.5 × min(hits, 8) |

`score ≥ threshold (5.0)` → `JUNK` (equality goes to `JUNK`). The score, the
decision and the rule breakdown are stored with the message and shown by
`imap_client ... list` and in the SMTP `250` reply.

## 7. Storage

```
data/next_id                  end of the reserved id block (ids below it may be in use)
data/users/<user>/<id>.eml    raw message (immutable once written)
data/users/<user>/<id>.meta   "MAILMETA/1\n" then repeated "<key> <length>\n<value>\n"
```
Write order for a new message: `.eml` (temp + rename, outside the lock) → `.meta`
(temp + rename, under the mailbox lock) = commit point. On startup, `.eml` files
without `.meta`, corrupt records and temp files are reported and ignored.
Moves and flag changes rewrite only the `.meta` atomically.
Message ids are reserved in blocks of 64: `data/next_id` is advanced by 64 before
the first id of a block is handed out, so a restart may skip unused ids but never
reuses one. A multi-recipient
delivery is *not* a cross-file transaction: it is made all-or-nothing by rollback
in the SMTP handler, but a crash in the middle may leave some copies stored
(the client then never received `250`). Files are not `fsync`ed.

## 8. Accounts file

```
test:sha256:<16 hex salt>:<64 hex SHA-256 of "salt:password">
```
`mail_server --hash-password USER PASSWORD` prints such a line with a fresh random
salt. Plain `user:password` lines are still accepted for quick tests, but the
server logs a warning for them. Login hashes the given password with the stored
salt and compares the result in constant time.
