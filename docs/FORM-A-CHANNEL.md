# Form A Control Channel Protocol (`qt-host.presentation.2`)

Normative wire protocol over the Unix stream socket pair (`AF_UNIX`, `SOCK_STREAM`) opened by
`logos-core-nim` Runtime (`host_channels`, channel name `"surface"`, `[DECISIONS G1129–G1131, G1186]`)
between a Form A Linux view host (`bin/lcn-qt-view-host`) and an embedder (`LcnQt::embed` inside
`bin/lcn-qt-host`).

References: `docs/PRESENTATION-PROFILE.md` §4, §6, §8; `logos-ui-contracts/docs/CONSENT-PROMPT.md` §2.2;
RFC 8949 §4.2.1 (`spec-cbor-deterministic-encoding.md`).

---

## 1. Transport Framing & `SCM_RIGHTS` Rules (`Q3-C2`)

1. **Frame layout:**
   - 4-byte big-endian unsigned integer `L` with `1 <= L <= 65536` (64 KiB maximum, `PRESENTATION-PROFILE.md §4`).
     `L == 0` or `L > 65536` is a fatal protocol error; the receiver closes the channel immediately.
   - `L` bytes of RFC 8949 §4.2.1 deterministic CBOR encoding a single CBOR map with text-string keys
     sorted strictly by **raw encoded CBOR key byte slice** (shorter keys sort before longer keys;
     equal-length keys sort bytewise lexicographically). Duplicate keys, non-minimal integers/lengths,
     indefinite-length items, non-UTF-8 strings, unknown keys, or trailing bytes are fatal protocol errors.

2. **`SCM_RIGHTS` descriptor rules:**
   - **Direction:** Embedder -> View **only**. The Embedder permits **zero** descriptors from a view
     (`PRESENTATION-PROFILE.md §4`). If ANY `SCM_RIGHTS` control message arrives on the Embedder's
     socket, the Embedder MUST iterate every `cmsghdr` and every `int` descriptor inside it, close every
     extracted descriptor immediately, and close the channel.
   - **Permitted frames (Embedder -> View, exactly 1 fd each):**
     - `welcome`: Wayland client socket end of an anonymous `socketpair(AF_UNIX, SOCK_STREAM)`.
     - `pick_ok`: open read-only (`O_RDONLY`) descriptor of a regular file.
     - `save_ok`: write end of a pipe (`pipe2`).
   - All other frames carry **0** descriptors. A missing fd on those three, or an unexpected fd on any
     other frame, is a fatal protocol error -> close extracted fd(s) and close channel.
   - **Exact-slice `SOCK_STREAM` framing:**
     - **Sender:** Before sending an fd-bearing frame, all bytes of every prior frame MUST be flushed.
       `SCM_RIGHTS` is attached ONLY to the `sendmsg(..., MSG_NOSIGNAL)` call writing byte offset 0 of
       the frame's 4-byte length header; any remainder of that frame is written with `msg_control = NULL`.
     - **Receiver:** Uses two-step exact-slice `recvmsg(..., MSG_CMSG_CLOEXEC)` with zero cross-frame
       read-ahead (`4 - hdrHave` bytes for header, then `L - bodyHave` bytes for body) and a control
       buffer sized for at least 16 `int` descriptors (`CMSG_SPACE(sizeof(int) * 16)`).
       - If `msg_flags & MSG_CTRUNC` is set -> close any extracted fds and drop the channel.
       - If any fd arrives while `hdrHave > 0` or during body reading -> close all extracted fds and
         drop the channel.
       - If `totalFds > 1` -> close all extracted fds and drop the channel.

3. **Non-blocking I/O & Write Bounds:**
   - Both ends set `O_NONBLOCK | FD_CLOEXEC`.
   - The Embedder NEVER blocks its GUI thread waiting for a view to read: outbound frames use a bounded
     queue (at most 64 pending frames and 256 KiB total payload). Overflowing the queue closes the
     channel and closes any queued descriptors.

---

## 2. Handshake & Lifecycle State Machine

1. **Identity:** Both sides learn the peer's authenticated `(module_name, instance_id)` exclusively from
   `logos-core-nim` Runtime via `on_channel`. No message in this protocol carries a self-declared identity.
2. **State `AwaitHello` -> `Open` (`PRESENTATION-PROFILE.md §4`):**
   - Immediately upon channel delivery, the View sends `hello`.
   - The Embedder enforces a **10 s** handshake timeout (`AwaitHello`). Any message other than `hello`
     before `welcome`, or timeout expiry, causes the Embedder to send `refused` (on bad `hello`) and
     close the channel.
   - The Embedder picks the highest common supported version (v1: `1`):
     - Match: Embedder creates `socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC)`, attaches `sv[0]` to
       `FormACompositor` via `wl_client_create`, sends `welcome` with `SCM_RIGHTS(sv[1])`, closes
       `sv[1]`, and transitions to `Open`.
     - No common version or invalid `hello`: Embedder sends `refused` (no fd) and closes the channel.
       The View continues running without a surface (`PRESENTATION-PROFILE.md §2.4, §4`).
3. **Withdrawal (`PRESENTATION-PROFILE.md §6`):**
   - Before `_MODULE_destroy` destroys the view's QML objects, the View sends `withdraw` and waits up to
     **500 ms** wall-clock (`CLOCK_MONOTONIC`, across send flush and receive, without re-entering a Qt
     event loop) for `withdraw_ack` or channel EOF.
   - Upon receiving `withdraw`, the Embedder withdraws the view's compositor surface, cancels any
     in-flight file dialog/save, sends `withdraw_ack`, and closes the channel.
4. **Embedder disconnect/crash:**
   - If the channel or Wayland socket closes while the view is running, the View detaches and destroys
     its Wayland presenter and stays alive without a surface (`PRESENTATION-PROFILE.md §4`).

---

## 3. Message Definitions & Exact RFC 8949 §4.2.1 Wire Key Order (`Q3-C7`)

In RFC 8949 §4.2.1 deterministic CBOR, text-string keys are ordered by **encoded length first**, then
bytewise lexicographically within equal lengths:

- Length 2: `"id"`
- Length 3: `"seq"`
- Length 4: `"code"` < `"kind"` < `"name"` < `"size"`
- Length 5: `"bytes"` < `"nonce"` < `"title"`
- Length 6: `"active"` < `"reason"`
- Length 7: `"density"` < `"filters"` < `"message"` < `"version"`
- Length 8: `"patterns"` < `"versions"`
- Length 9: `"max_bytes"`

Every message below lists its keys in their **exact required wire order**:

### 3.1 Handshake Messages
- **`hello` (View -> Embedder, 0 fds):**
  `{ "kind": "hello", "versions": [+ uint32] }` (`1..8` distinct positive versions; a host sends `[2]`).
- **`welcome` (Embedder -> View, 1 fd = Wayland display socket):**
  `{ "kind": "welcome", "version": 2 }`
- **`refused` (Embedder -> View, 0 fds):**
  `{ "kind": "refused", "reason": tstr .size (1..256) }` (one-line UTF-8 text).

### 3.2 Post-`welcome` Messages (Embedder -> View)
- **`active` (0 fds):** `{ "kind": "active", "active": bool }`
- **`density` (0 fds):** `{ "kind": "density", "density": "" / "compact" / "comfortable" / "touch" }`
- **`ping` (0 fds):** `{ "seq": uint64, "kind": "ping", "nonce": uint64 }` (at most 1 in flight per view; 2 s deadline).
- **`pick_ok` (1 fd = read-only regular file):** `{ "id": uint64, "seq": uint64, "kind": "pick_ok", "name": tstr(1..255), "size": uint64 }`
- **`pick_err` (0 fds):** `{ "seq": uint64, "code": err_code, "kind": "pick_err", "message": tstr(1..256) }`
- **`save_ok` (1 fd = pipe write end):** `{ "id": uint64, "seq": uint64, "kind": "save_ok", "name": tstr(1..255), "max_bytes": uint64 }`
- **`save_err` (0 fds):** `{ "seq": uint64, "code": err_code, "kind": "save_err", "message": tstr(1..256) }`
- **`save_commit_ok` (0 fds):** `{ "id": uint64, "seq": uint64, "kind": "save_commit_ok" }`
- **`save_commit_err` (0 fds):** `{ "id": uint64, "seq": uint64, "code": err_code, "kind": "save_commit_err", "message": tstr(1..256) }`
- **`withdraw_ack` (0 fds):** `{ "kind": "withdraw_ack" }`

### 3.3 Post-`welcome` Messages (View -> Embedder, 0 fds ALWAYS)
- **`pong`:** `{ "seq": uint64, "kind": "pong", "nonce": uint64 }`
- **`pick_req`:** `{ "seq": uint64, "kind": "pick_req", "title": tstr(1..128), "filters": [* file_filter] }` (`0..8` filters)
- **`pick_close`:** `{ "id": uint64, "kind": "pick_close" }`
- **`save_req`:** `{ "seq": uint64, "kind": "save_req", "name": tstr(1..255), "title": tstr(1..128), "filters": [* file_filter] }` (`0..8` filters)
- **`save_done`:** `{ "id": uint64, "seq": uint64, "kind": "save_done", "bytes": uint64 }`
- **`save_failed`:** `{ "id": uint64, "kind": "save_failed" }`
- **`withdraw`:** `{ "kind": "withdraw" }`

### 3.4 Shared Field Rules (`PRESENTATION-PROFILE.md §8.1`, `CONSENT-PROMPT.md §2.2`)
- **`file_filter`:** `{ "name": tstr(1..64), "patterns": [+ tstr] }` (`1..8` patterns, each matching `^\*\.[A-Za-z0-9]{1,16}$`).
- **One-line text (`title`, `filter.name`, suggested `name`, `reason`, `message`):** valid UTF-8, rejecting
  all C0 controls (`U+0000..U+001F`), DEL (`U+007F`), all C1 controls (`U+0080..U+009F`), line/paragraph
  separators (`U+2028`, `U+2029`), and bidirectional controls (`U+061C`, `U+200E..U+200F`,
  `U+202A..U+202E`, `U+2066..U+2069`).
- **Suggested `name`:** single path element (`1..255` UTF-8 bytes), also rejecting `/`, `\`, `.`, and `..`.
- **`err_code`:** one of `"cancelled"`, `"not-active"`, `"busy"`, `"invalid-params"`,
  `"limit-reached"`, `"unavailable"`, `"io-error"`, `"size-mismatch"`, `"too-large"`, `"timeout"`.
