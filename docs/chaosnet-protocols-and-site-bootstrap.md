# Symbolics Genera Chaosnet Protocols & Site Bootstrap Reference

> **Scope & Verification Basis:** Reverse-engineered from Genera 8.3 system sources (`genera-original/sys.sct/`), C11 emulator Ethernet backends (`emu/src/merlin/eth_82586.c`, `emu/src/net/eth_slirp.c`, `emu/src/net/eth_tap_linux.c`), dual-node L2 packet capture (`/tmp/xl1200-netlab/bridge.pcap`), and live `ivory-xl1200` Genera 8.3 inspection (`node-a.raw`). This document specifies the wire formats and bootstrap state machines needed to implement an external Chaosnet site server (`WHO-AM-I`, `TIME`, `NAMESPACE-TIMESTAMP`, `NAMESPACE`, `STATUS`, and `QFILE`/`NFILE`).

---

## 1. L2 Ethernet, Chaosnet ARP, & Emulator Transport

### 1.1 EtherTypes & Addressing

- **Chaosnet Data Frames:** EtherType `0x0804` (`#x+0804`, `genera-original/sys.sct/network/chaos-defs.lisp:520-521`).
- **Chaosnet ARP Frames:** Standard RFC 826 Ethernet ARP (`0x0806`) carrying Chaosnet protocol addresses (`network/interfaces.lisp:321-322`, `network/chaos-defs.lisp:520-521`):

| ARP Field | Offset (Ethernet) | Size | Value |
| :--- | :---: | :---: | :--- |
| `htype` | `14..15` | 2 B (BE) | `0x0001` (Ethernet) |
| `ptype` | `16..17` | 2 B (BE) | `0x0804` (Chaosnet) |
| `hlen` | `18` | 1 B | `6` |
| `plen` | `19` | 1 B | `2` |
| `oper` | `20..21` | 2 B (BE) | `1` (Request), `2` (Reply) |
| `sha` | `22..27` | 6 B | Sender Ethernet MAC |
| `spa` | `28..29` | 2 B (**LE**) | Sender Chaos address: `[host, subnet]` |
| `tha` | `30..35` | 6 B | Target Ethernet MAC (`00:00:00:00:00:00` in request) |
| `tpa` | `36..37` | 2 B (**LE**) | Target Chaos address: `[host, subnet]` |

Chaosnet 16-bit addresses are `(subnet << 8) | host` and are serialized **little-endian** on the wire in both ARP (`chaos-network :address-resolution-parameters` returns `(values #x+0804 2 :little 0)`) and Chaosnet NCP headers:
- Example: `#o401` (`0x0101`, subnet `1`, host `1`) appears on the wire as bytes `01 01`.
- Example: `#o402` (`0x0102`, subnet `1`, host `2`) appears on the wire as bytes `02 01`.

> **Address Range & Broadcast:**
> - `:parse-address` (`chaos-defs.lisp:470-474`) accepts octal addresses in the range `#o401..#o177776` (`0x0101..0xFFFE`, i.e., `(< #o400 address #o177777)`).
> - `0x0000` (`#o0`) is the Chaosnet broadcast address (`chaos-ncp.lisp:68-70`, `chaos-ncp.lisp:84`), mapped to Ethernet broadcast `FF:FF:FF:FF:FF:FF`.

### 1.2 Minimum Ethernet Frame Padding & Residual Buffer Bytes

Intel 82586 TX descriptors pad short Ethernet frames to the 60-byte wire minimum (excluding FCS) without zeroing the tail of reused guest packet buffers (`epacket`):
- Observed in `/tmp/xl1200-netlab/bridge.pcap` frame `#77`: a `STATUS` `RFC` (`pkt-nbytes = 6`, Ethernet payload `14 + 16 + 6 = 36` bytes) padded to 60 bytes contains 24 unzeroed residual bytes from an earlier TCP packet (`...PONG-F`), and frame `#90` (`UPTIME` `ANS`, `nbytes = 4`) carries residual `NAMESPACE` response text (`D NO\x8d\x8dHOST XL-A\x8dSYSTEM-TYP`).
- **Rule:** Receivers MUST slice Chaosnet payloads strictly to `16 + pkt-nbytes` bytes (and ARP frames to `14 + 28 = 42` bytes) and ignore trailing padding.

### 1.3 Emulator Ethernet Backends

| Backend | Source | Chaosnet (`0x0804`) & Chaos ARP (`0x0806` `ptype=0x0804`) |
| :--- | :--- | :--- |
| `--eth-user` (`libslirp`) | [`emu/src/net/eth_slirp.c:255`](../emu/src/net/eth_slirp.c#L255) | **Unsupported** — feeds raw frames to `slirp_input()`, which drops `0x0804` and non-IPv4 ARP. |
| `--eth-tap <if>` / `--eth-veth <if>` | [`emu/src/net/eth_tap_linux.c:42-103`](../emu/src/net/eth_tap_linux.c#L42-L103), [`emu/src/merlin/eth_82586.c:266-268`](../emu/src/merlin/eth_82586.c#L266-L268) | **Supported** — passes raw L2 frames and Ethernet broadcasts unmodified. Note: `eth_tap_linux.c:96-99` pads short host-originated TAP frames (`14 <= n < 60`) to 60 bytes with zeroes. |

---

## 2. Chaosnet NCP Wire Format, State Machine, & Character Set

### 2.1 16-Byte Chaosnet Header (`chaos-defs.lisp:51-86`)

Every Chaosnet packet consists of 8 × 16-bit **little-endian** words (`first-data-byte-in-pkt = 16`, `max-data-bytes-per-pkt = 488`, max total Chaos packet = `504` bytes):

| Byte Offset | Word | Field(s) | Notes |
| :---: | :---: | :--- | :--- |
| `0` | 0 (lo) | `pkt-mbz` | Must be `0x00`; non-zero packets are dropped (`chaos-ncp.lisp:50`). |
| `1` | 0 (hi) | `pkt-opcode` | Packet opcode (see §2.2). |
| `2..3` | 1 | `pkt-nbytes` (`<11:0>`), `pkt-fwd-count` (`<15:12>`) | `(fwd_count << 12) | (nbytes & 0x0FFF)`. `nbytes` must be `<= 488` (`chaos-ncp.lisp:51`). Bridges increment `fwd_count` and drop if `>= 16` (`chaos-ncp.lisp:77-80`, i.e., incoming `fwd_count >= 15`). |
| `4..5` | 2 | `pkt-dest-address` | LE `(dest_subnet << 8) | dest_host` (`0x0000` for `BRD`/`RUT`). |
| `6..7` | 3 | `pkt-dest-index-num` | LE destination connection index (`0x0000` for initial `RFC`/`BRD`). |
| `8..9` | 4 | `pkt-source-address` | LE `(src_subnet << 8) | src_host`. |
| `10..11` | 5 | `pkt-source-index-num` | LE sender connection index. |
| `12..13` | 6 | `pkt-num` | LE 16-bit modulo sequence number (in `DAT`/`OPN`/`EOF`/marks; `0` in `STS`/`SNS`). |
| `14..15` | 7 | `pkt-ack-num` | LE acknowledgment number (or target host in `FWD`, bitmap byte length `32` in `BRD`). |
| `16..` | 8.. | Payload | `pkt-nbytes` bytes of packet data. |

### 2.2 Opcodes & Connection Semantics

Defined in `chaos-defs.lisp:51-67`, `chaos-ncp.lisp:713-1228`, `chaos-user.lisp:378-515,1372-1412`, and `io/qfile.lisp:46-52`:

| Octal | Hex | Name | Direction / Wire Semantics |
| :---: | :---: | :--- | :--- |
| `001` | `0x01` | `RFC` | Request For Connection. Payload: `<CONTACT-NAME>[ <args>]`. `dest_idx = 0`, `pkt-num = init_seq`. |
| `002` | `0x02` | `OPN` | Open Connection. `pkt-num = server_init_seq` (usually `1`), `pkt-ack-num = rfc_pkt_num`, `nbytes = 4`, payload = 4B LE `[receipt_u16, window_size_u16]`. Server `accept` (`chaos-user.lisp:384-393`) sets `window-available = 1` before calling `send-controlled-pkt-for-conn`, which decrements it to `0`; thus the server **waits for the client's `STS` response to `OPN`** before transmitting `DAT` (`chaos-ncp.lisp:1037`). |
| `003` | `0x03` | `CLS` | Close / Reject connection. Optional reason string in payload. **Never send `CLS` in response to `BRD`** (`chaos-user.lisp:504-505`, `chaos-ncp.lisp:1140-1142`). |
| `004` | `0x04` | `FWD` | Forward connection. `pkt-ack-num` = LE Chaosnet address of target host (`chaos-ncp.lisp:1072-1077`). |
| `005` | `0x05` | `ANS` | Simple datagram answer to `RFC` or `BRD` (`chaos-user.lisp:485-492`). `dest_idx` = client's `source_index_num`, `source_idx` = server's local connection index (via `answer` / `send-reply-for-conn`) or `0` (via `send-reply-to-rfc` / `send-reply-pkt` swapping `dest_idx = 0`); client `find-conn-for-pkt` ignores `source_idx` while `foreign-index-valid` is `NIL`. Payload = datagram response (`<= 488` B). |
| `006` | `0x06` | `SNS` | Sense status (`chaos-ncp.lisp:729-739`). `nbytes = 0`, `pkt-num = 0`, `pkt-ack-num = pkt-num-read`. Receiver in `OPEN-state` replies with `STS`. |
| `007` | `0x07` | `STS` | Status (`chaos-ncp.lisp:713-727, 989-1000`). `pkt-num = 0`, `pkt-ack-num = pkt-num-read`, `nbytes = 4`, payload = 4B LE `[receipt_u16 (pkt-num-received), window_size_u16]`. Receiver caps offered foreign window size at `32` (`min (pkt-second-data-word pkt) 32.`). |
| `010` | `0x08` | `RUT` | Routing table update (`chaos-ncp.lisp:1210-1228, 1322-1344`). `dest = 0`, `dest_idx = 0`, payload = pairs of LE `u16` `(subnet, cost)`. `receive-rut` ignores entries with `subnet == 0`, `subnet >= max-subnet`, or `cost < 17` (`(>= cost 17.)` at `L1222`; Ethernet direct hop cost in `iinterfaces.lisp:89` is `14`). |
| `011` | `0x09` | `LOS` | Loss (error). Payload = reason string. Closes `OPEN-state` connection (`chaos-ncp.lisp:1068-1071`). |
| `012` | `0x0A` | `LSN` | Listen (never transmitted on wire; ignored if received, `chaos-ncp.lisp:1088-1089`). |
| `013` | `0x0B` | `MNT` | Maintenance (ignored if received, `chaos-ncp.lisp:1088-1089`). |
| `014` | `0x0C` | `EOF` | Controlled End-of-File (`nbytes = 0`, ordered in stream with `pkt-num`, triggers `STS` on receipt at `chaos-ncp.lisp:1390`). |
| `015` | `0x0D` | `UNC` | Uncontrolled (unsequenced) packet (`chaos-ncp.lisp:1015-1022, 1466-1473`). Used for encapsulation (e.g., IP-over-Chaos at `dest-port = 0`) and `SPY` screen frames. |
| `016` | `0x0E` | `BRD` | Broadcast RFC (`chaos-user.lisp:187-240, 1372-1412`; `chaos-ncp.lisp:1168-1180`). `dest = 0`, `dest_idx = 0`, `pkt-ack-num = 32` (bitmap byte length), `nbytes = 32 + len(contact_string)`, payload = 32-byte LE subnet bitmask (`bit = subnet % 8` in `byte[subnet / 8]`) followed by contact string. |
| `200` | `0x80` | `DAT` | Controlled character/byte data (`<= 488` B). |
| `201` | `0x81` | Sync Mark | `%FILE-SYNCHRONOUS-MARK-OPCODE` (`io/qfile.lisp:49`, `chaos-user.lisp:687-690, 747-749`). Controlled in-order packet used by `QFILE`/`NFILE` (`:SEND-MARK` / `NETI:MARK-SEEN`). |
| `202` | `0x82` | Async Mark | `%FILE-ASYNCHRONOUS-MARK-OPCODE` (`io/qfile.lisp:50`). Used on `QFILE` control connections. |
| `203` | `0x83` | Notification | `%FILE-NOTIFICATION-OPCODE` (`io/qfile.lisp:51`). Server advisory string on `QFILE` control connections. |
| `300` | `0xC0` | `DWD` | 16-bit LE binary data (`chaos-user.lisp:858`, `%FILE-BINARY-OPCODE` = `DAT-OP | #o100` in `io/qfile.lisp:47`). |

#### Broadcast Retry Behavior (`open-broadcast-simple-stream`, `chaos-user.lisp:1372-1412`)

1. Try 1 sends `BRD` with a subnet bitmap containing **only `MY-SUBNET`** (32 bytes, only bit `my_subnet` set) and waits `TIMEOUT / 10` (`*HOST-CONNECT-TIMEOUT*` = 10s, so 1s wait).
2. Try 2 (`FIRST = T` in loop) calls `broadcast-again` with **`MY-SUBNET`** again and waits 1s (avoiding gateway/ARP storms on the first hop).
3. Try 3 onward (`FIRST = NIL`) sends **`SUBNETS = :ALL`** (`0xFF * 32`) until `ANS` arrives or total elapsed time exceeds `TIMEOUT`.
4. `SIMPLE-STREAM :NEXT-INPUT-BUFFER` (`chaos-user.lisp:1323-1329`) discards `CLS` replies when in `BRD-SENT-STATE`, and Chaosnet servers **must never send `CLS` in reply to `BRD`**.

### 2.3 Lisp Machine Wire Character Encoding

By default, `:CHAOS` media streams open with `:CHARACTERS T :ASCII-TRANSLATION NIL` (`chaos-defs.lisp:642-652`, `chaos-user.lisp:962-1034`). Character data on the wire therefore uses the **Lisp Machine character set** (`sys2/character-sets.lisp:340-360`, `io/stream.lisp:1238-1258`), **not** ASCII `\r` (`0x0D`) or `\n` (`0x0A`):

| LispM Character | Octal | Hex | Notes |
| :--- | :---: | :---: | :--- |
| `#\Return` / `#\Newline` (`#\CR`) | `#o215` | `0x8D` | **Line terminator** expected by `:STRING-LINE-IN` (`io/stream.lisp:1238`) and `PARSE-RECORD-AS-TOKENS`. |
| `#\Page` (`#\FF`) | `#o214` | `0x8C` | Form feed |
| `#\Linefeed` (`#\LF`) | `#o212` | `0x8A` | Line feed (not line delimiter) |
| `#\Tab` | `#o211` | `0x89` | Tab (whitespace in `PARSE-RECORD-AS-TOKENS`) |
| `#\Backspace` (`#\BS`) | `#o210` | `0x88` | Backspace |
| `#\Rubout` | `#o207` | `0x87` | Rubout |

Printable ASCII `0x20..0x7E` maps 1:1. Unless a protocol explicitly negotiates `:ASCII-TRANSLATION T` (such as `:ASCII-NAME`), all text protocols (`NAMESPACE`, `QFILE` control, `NAME`, `FINGER`) use `0x8D` for line breaks.

---

## 3. Genera Site Bootstrap Lifecycle

Fresh Genera 8.3 distribution worlds contain `*distribution-site*` (`network/namespaces.lisp:2406-2413`) with `:standalone "YES"`, `:local-namespace *distribution-namespace*`, `:site-directory "DIS-SYS-HOST:>sys>site>"`, and `:timezone :est`.

### 3.1 Boot Sequence (`initialize-namespaces-and-network`, `network/namespaces.lisp:1953-1988`)

1. **`set-expecting-who-am-i-response` (`distribution.lisp:47-52`):**
   Sets `*expecting-who-am-i-response*` to `NIL` whenever `(send *local-site* :standalone)` is `"YES"` **or** `(eq (send *namespace* :local-server-p) :primary)`.
   - Therefore, a fresh distribution world will **not** automatically broadcast `WHO-AM-I` at boot unless triggered by one of three mechanisms:
     1. **FEP site variables** (`SYS:*SITE-NAME*` set via FEP `Set Site <SITE>`, with empty/nil `SYS:*NAMESPACE-DESCRIPTOR-FILE*`) -> handled by `change-site-silently` (`distribution.lisp:1114-1146`).
     2. **Saved non-standalone world** whose primary Chaosnet address no longer matches `*local-site*` -> `(when (not (get-local-host)) (check-local-host-identity))` (`namespaces.lisp:1976-1978`, `distribution.lisp:64-144`).
     3. **Interactive Lisp command** `Set Site` (`net:set-site nil :attempt-broadcast t`, `distribution.lisp:341-415`, `site-commands.lisp:155-345`).
2. **`after-network-initialization-list` (`namespaces.lisp:1967`):**
   Runs `change-site-silently` **before** `check-local-host-identity`. If `SYS:*SITE-NAME*` differs from `*local-site*` and `SYS:*NAMESPACE-DESCRIPTOR-FILE*` is empty/nil, `change-site-silently` calls `find-local-site-via-broadcast` (`distribution.lisp:1131`) and checks that the returned site's `:name` equals `SYS:*SITE-NAME*`.
3. **Host Identity Discovery (`get-who-am-i-from-network`, `namespace-user.lisp:366-402`):**
   1. Unicast `RFC "WHO-AM-I"` to known namespace server access paths (5s timeout).
   2. Broadcast `BRD "WHO-AM-I"` via `open-broadcast-simple-stream` (10s timeout).
   3. Unicast fallback to any host in `*namespace*` supporting `:who-am-i` (10s timeout).
4. **Site & Namespace Hydration (`find-local-site-via-broadcast`, `distribution.lisp:418-461`):**
   - Receives `NAMESPACE|HOST` and `server` from `WHO-AM-I`.
   - Calls `make-server-usable-for-namespace` (`distribution.lisp:272-313`), which injects `(:namespace :chaos :namespace)` and `(:namespace-timestamp :chaos-simple :namespace-timestamp)` into the temporary `server` host object's `:service` list and opens a `:NAMESPACE` TCP/Chaos stream to query the namespace object, its primary/secondary servers, and `:site` objects (`find-objects-from-property-list-in-namespace :site`).
   - Resolves `host` by name in that namespace to obtain `(send host :site)` (falling back to the site matching `namespace-name`).
   - Calls `change-local-site-and-host` (`distribution.lisp:151-184`).
5. **Logical `SYS:` Invalidation & Translations (`change-local-site-2` -> `fs:maybe-invalidate-sys-translations`, `distribution.lisp:205-228`, `io/logpath.lisp:2019-2072`):**
   - Looks up `:USER LISP-MACHINE` in the new namespace (`distribution.lisp:215-222`; warns *"The user LISP-MACHINE was not found, you will certainly lose later."* if missing).
   - Resets cached file access paths (`fs:file-host-reset`), invalidates `"SYS"` logical translations, and calls `load-new-logical-host-translations` (`logpath.lisp:2043-2072`), which `CL:LOAD`s `SYS:SITE;SYS.TRANSLATIONS` (type `:logical-pathname-directory-translations`, version `:newest`) via `with-automatic-login-to-sys-host`.
   - **Critical `SYS` translation detail (`io/syshost.lisp:105-171`, `io/logpath.lisp:1141-1160`):** `*sys-translation-rules*` maps `"SYS: SITE; **; *.*.*"` via the `:site-directory` rule to `(get-site-directory)` when the physical host's `:system-type` is one of `:lispm`, `:unix`, `:unix42`, `:vms`, `:vms4`, `:vms4.4`, `:tops-20`, `:macintosh`, or `:iso9660`. However, `"SYS"`'s `:translations` alist must still contain an entry matching `SYS:SITE;` (so `SYS:SITE;SYS.TRANSLATIONS` resolves to the site's file server `:site-directory` rather than failing translation before the rule fires, and other `SYS:*;` directories continue resolving).
6. **Timebase Initialization (`time:initialize-timebase`, `io1/time.lisp:431-479`):**
   - Skipped when `(send net:*local-site* :standalone)` is `"Yes"` (`L435-436`).
   - Otherwise calls `net:get-time-from-network` (`network/protocols.lisp:150-182`), which invokes `FIND-PATHS-TO-SERVICE-USING-BROADCAST ':TIME`. Because `chaos-network :supports-broadcast` returns non-`NIL` for `:time-simple` whenever Chaosnet is enabled, the `COND` takes the broadcast branch (the unicast fallback at `protocols.lisp:163-164` is never entered on broadcast timeout). If network time fails, `initialize-timebase` falls back to `READ-CALENDAR-CLOCK` (and prompts the user only if both fail).

---

## 4. Minimum Bootstrap Protocols & Exact Wire Specifications

To bootstrap a site (`WHO-AM-I`, `TIME`, `NAMESPACE`, and remote `SYS:SITE;` access), a server host must implement the protocols below.

### 4.1 `WHO-AM-I` (`network/namespace-server.lisp:345-352`, `namespace-user.lisp:350-364`)

- **Contact Name:** `"WHO-AM-I"` (supports both `RFC` and `BRD`).
- **Known Client:** Reply `ANS` with ASCII payload `<NAMESPACE>|<HOST>` (e.g., `"MY-SITE|XL-A"`, uppercase canonical primary name; no trailing newline required).
- **Unknown Client (`HOST = NIL`) or Unloaded Namespace:**
  - On `BRD`: **drop silently** (do not send `CLS`; `chaos-user.lisp:504-505`).
  - On `RFC`: `:WHO-AM-I` (`namespace-server.lisp:345-352`) returns `NIL`, which `:CHAOS-SIMPLE NETI:DATAGRAM-FUNCTION` (`chaos-user.lisp:1506-1511`) passes to `set-pkt-string` (`chaos-ncp.lisp:434`), sending `CLS` with payload `"NIL"` (`chaos-user.lisp:501-503`). *(If a server instead replies `ANS` `"<NS>|*UNKNOWN*"`, the client parses the host as `:unknown` at `namespace-user.lisp:360`.)*

### 4.2 `TIME` (`:TIME-SIMPLE`, `network/protocols.lisp:63-68, 96-130`)

- **Contact Name:** `"TIME"` (supports both `RFC` and `BRD`).
- **Reply:** `ANS` with `nbytes = 4`, payload = 32-bit **little-endian** unsigned integer Common Lisp Universal Time (seconds since `1900-01-01T00:00:00Z`):
  ```text
  cl_universal_time = unix_epoch_seconds + 2208988800
  ```
- **Failure:** If time is unknown, reply `CLS` `"I don't know what time it is."` on `RFC` (or drop on `BRD`).

### 4.3 `NAMESPACE-TIMESTAMP` (`network/namespace-server.lisp:328-341`, `namespace-user.lisp:333-348`)

- **Contact Name:** `"NAMESPACE-TIMESTAMP"` (supports `RFC` and `BRD`).
- **Request:** `"NAMESPACE-TIMESTAMP <NAMESPACE-NAME>"` (space-separated argument in `RFC`/`BRD` payload).
- **Reply (`ANS`):** ASCII decimal integer string of the namespace's current validation timestamp (e.g., `"2900000000"`), `":UNLOADED"` if unloaded, or the formatted condition report string if `FIND-OBJECT-NAMED` signals an error (`namespace-server.lisp:330-341`).

### 4.4 `NAMESPACE` Protocol Version 6 (`network/namespace-server.lisp:48-324`, `namespace-parse.lisp:41-556`)

- **Contact Name:** `"NAMESPACE"` (reliable `OPN` / `DAT` stream using **LispM `0x8D` newlines**, denoted `\r` below).
- **Record Framing:** A *line* ends in `0x8D`; a *record* is one or more non-empty lines terminated by a blank line (an extra `0x8D`, so a single-line command ends with `\r\r` and responses end with `\r\r\r` or `\r\r` depending on whether the last line already ended with `\r`). Leading `;` comments are ignored when `COMMENTS-P` is true (`namespace-parse.lisp:96-97`).

#### Handshake & Commands (`namespace-server.lisp:75-174`, `namespace-user.lisp:81-89`)

1. **Version Negotiation:**
   - Client sends: `PROTOCOL-VERSION 6\r\r` (or falls back `6 -> 5 -> ... -> 1`).
   - Server replies (`L127`, `~3%`): `PROTOCOL-VERSION 6\r\r\r` (empty record terminator after `PROTOCOL-VERSION 6\r`).
2. **Commands** (sent as key-value lines terminated by `\r\r`):
   - **Complete Dump:**
     ```text
     NAMESPACE <NS>\r
     INCREMENTAL COMPLETE\r
     \r
     ```
     Server calls `WRITE-COMPLETE-DUMP` (`L289-306`), returning `TIMESTAMP <ts>\r\r`, then `NAMESPACE` record, then `SITE` records whose `:LOCAL-NAMESPACE` is `<NS>`, then all other classes in `*ALL-CLASSES*` (excluding globally-named `:NAMESPACE` and `:SITE` and classes with `class-introduced-in-version > *NAMESPACE-PROTOCOL-VERSION*`), followed by a trailing `\r`.
   - **Brief Incremental Update:**
     ```text
     NAMESPACE <NS>\r
     TIMESTAMP <client_ts>\r
     INCREMENTAL BRIEF\r
     \r
     ```
     Server replies (`L251-287`):
     - `CURRENT\r\r\r` if `client_ts == current_ts`.
     - `TOO-OLD <current_ts>\r\r\r` if incremental history since `client_ts` is unavailable.
     - Otherwise: `TIMESTAMP <current_ts>\r` + deleted `<CLASS> <NAME>\r` lines + `\r` + changed `<CLASS> <NAME>\r` lines + (if any changed, `\r`) + `\r`.
   - **Full Incremental Update:**
     ```text
     NAMESPACE <NS>\r
     TIMESTAMP <client_ts>\r
     INCREMENTAL FULL\r
     \r
     ```
     Server calls `WRITE-INCREMENTAL-UPDATE-FILE` + `~2%` (`L139-142`, `namespace-parse.lisp:536-556`). When there are no changes, it emits `TIMESTAMP <current_ts>\r\r\r` (it **never** emits `CURRENT` or `TOO-OLD`).
   - **Query:**
     ```text
     NAMESPACE <NS>\r
     CLASS <CLASS>\r
     [NAMES-ONLY YES\r]
     [TIMESTAMP <ts>\r]
     [<ATTR> <VAL>\r...]
     \r
     ```
     - Empty result in a loaded namespace: single `0x8D` (`\r`, from `TERPRI STREAM` at `L174`).
     - Loaded `NAMES-ONLY YES`: `<primary-name>\r...\r` ending in `\r\r` (each `:LINE-OUT` + final `TERPRI`).
     - Loaded full records: each matching object printed by `PRINT-OBJECT-ATTRIBUTES` (each ending in `\r\r`), plus final `TERPRI` (`\r`, so `\r\r\r` after the last record).
     - Unloaded namespace (protocol `>= 2`, `L208-211`): `VALID NO\r` (plus `\r` if not `NAMES-ONLY`) followed by any cached matches and final `\r`.
   - **Complete:** `NAMESPACE <NS>\rCLASS <CLASS>\rCOMPLETE <prefix>\r\r` -> matching names one per line + `\r\r` (`L308-322`).
   - **Update / Delete:** `UPDATE-BY <user>\r` or `DELETE <name>\r` -> requires `:TRUSTED-P` (`L118-120`); returns `TIMESTAMP <ts>\r\r` (`L225-249`).
   - **Error:** `ERROR <quoted-message>\r\r\r` (`L64-67`, triggers client version downgrade during handshake).

#### Lexing, Quoting, & `PRIMITIVE-TYPE` Serialization (`namespace-parse.lisp:75-480`)

- **Lexer (`PARSE-RECORD-AS-TOKENS`, `L75-140`):**
  - Tokens are separated by `#\SP` (`0x20`) or `#\Tab` (`0x89`).
  - `;` at start of token starts a line comment (when `COMMENTS-P` is true).
  - Double-quoted strings `"..."` preserve spaces, tabs, and `0x8D` newlines; `\` escapes the next character (including `"` and `\`).
- **Quoting (`PRINT-RECORD-STRING`, `L466-480`):**
  If `QUOTE-P` is true and the string is empty (`""`) or contains `"`, `0x8D`, `0x20`, or `0x89`, wrap in `"..."` and prefix any `\` or `"` with `\`.
- **7 `PRIMITIVE-TYPE` Handlers (`L360-462`):**
  1. `:TOKEN`: raw string (printed via `PRINT-RECORD-STRING`).
  2. `:NAME`: namespace-scoped name (printed unquoted or quoted via `PRINT-RECORD-STRING`; cross-namespace form `<NS>|<name>`).
  3. `:GLOBAL-NAME`: globally interned symbol/keyword name.
  4. `:SET`: space-separated list of sub-template values (`*` in queries matches any set). Prints nothing when `NIL`.
  5. `:ELEMENT`: multi-valued attribute; prints one attribute line (`INDICATOR ...`) per element in the list (`:PRINT-WHOLE`).
  6. `:PAIR`: two space-separated sub-template values (`A B`).
  7. `:TRIPLE`: three space-separated sub-template values (`A B C`).
  - **Object Reference Fallback:** Any non-primitive template head (e.g. `:HOST`, `:SITE`, `:NAMESPACE`, `:NETWORK`, `:PRINTER`) looks up the named object in `NAMESPACE` (or `<Deleted>` / `OBJECT-FIXUP` forward reference) and prints its `:PRIMARY-NAME-STRING`.
- **Cross-Namespace Nicknames (`L299-303`):** Non-globally-named objects belonging to multiple namespaces emit `NICKNAME <NS>|<name>\r` for each secondary namespace primary name.

#### All 7 Namespace Classes & Attribute Templates (`network/class-definitions.lisp:111-267`)

1. **`:NAMESPACE`** (`class-globally-named-p = T`):
   - `NAME (:GLOBAL-NAME)` *(header line: `NAMESPACE <NAME>`)*
   - `PRIMARY-NAME-SERVER (:ELEMENT :HOST)`
   - `SECONDARY-NAME-SERVER (:ELEMENT :HOST)`
   - `SEARCH-RULES (:REQUIRED, (:SET :NAMESPACE))`
   - `DESCRIPTOR-FILE (:REQUIRED, (:TOKEN))`
   - `INTERNET-DOMAIN-NAME (:TOKEN)`
   - `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
2. **`:SITE`** (`class-globally-named-p = T`):
   - `NAME (:GLOBAL-NAME)` *(header line: `SITE <NAME>`)*
   - `PRETTY-NAME (:TOKEN)`
   - `LOCAL-NAMESPACE (:REQUIRED, (:NAMESPACE))`
   - `SITE-DIRECTORY (:REQUIRED, (:TOKEN))`
   - `SITE-SYSTEM (:TOKEN)`
   - `DEFAULT-PRINTER (:PRINTER)`, `DEFAULT-BITMAP-PRINTER (:PRINTER)`
   - `HOST-FOR-BUG-REPORTS (:REQUIRED, (:HOST))`
   - `TIMEZONE (:REQUIRED, (:GLOBAL-NAME))`
   - `SECURE-SUBNETS (:ELEMENT :PAIR :NETWORK :SET :TOKEN)`
   - `DONT-REPLY-TO-MAILING-LISTS (:SET :TOKEN)`
   - `ALL-MAIL-ADDRESSES-FORWARD (:TOKEN)` (`"YES"`)
   - `OTHER-SITES-IN-MAIL-AREA (:SET :SITE)`
   - `ROOT-DOMAIN-SERVER-ADDRESS (:ELEMENT :PAIR :NETWORK :TOKEN)`
   - `QUERY-ROOT-DOMAIN-SERVERS-RECURSIVELY (:TOKEN)`
   - `STANDALONE (:TOKEN)` (`"YES"` disables auto `WHO-AM-I` and network `TIME`)
   - `VALIDATE-LMFS-DUMP-TAPES (:TOKEN)`
   - `TERMINAL-F-ARGUMENT (:ELEMENT :TRIPLE :TOKEN :GLOBAL-NAME :SET :HOST)`
   - `HOST-PROTOCOL-DESIRABILITY (:ELEMENT :TRIPLE :HOST :GLOBAL-NAME :TOKEN)`
   - `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
3. **`:HOST`**:
   - `NAME (:NAME)` *(header line: `HOST <NAME>`)*
   - `SITE (:SITE)`
   - `NICKNAME (:ELEMENT :NAME)`, `SHORT-NAME (:ELEMENT :NAME)`
   - `MACHINE-TYPE (:GLOBAL-NAME)`, `SYSTEM-TYPE (:REQUIRED, (:GLOBAL-NAME))`
   - `ADDRESS (:ELEMENT :TRIPLE :NETWORK :TOKEN :SET :TOKEN)`
     - **v6 vs v5 Quirk (`namespace-parse.lisp:271-275`, `class-definitions.lisp:164`):** In protocol v6, the 3rd element of `:ADDRESS` is `(:SET :TOKEN)`. When that set is empty (`NIL`), `:TRIPLE` emits the trailing space before the empty `:SET`, producing **`ADDRESS CHAOS <octal> `** (with a trailing `0x20`). In protocol v5 and earlier (`*NAMESPACE-PROTOCOL-INCOMPATIBILITIES-LIST*`), `:ADDRESS` used `(:ELEMENT :PAIR :NETWORK :TOKEN)`, producing **`ADDRESS CHAOS <octal>`** with no trailing space.
   - `PRETTY-NAME (:TOKEN)`, `CONSOLE-LOCATION (:TRIPLE :TOKEN :TOKEN :TOKEN)`
   - `PRINTER (:PRINTER)`, `BITMAP-PRINTER (:PRINTER)`
   - `PRINT-SPOOLER-OPTIONS (:SET :PAIR :GLOBAL-NAME :TOKEN)`
   - `SPOOLED-PRINTER (:ELEMENT :PAIR :PRINTER :SET :PAIR :GLOBAL-NAME :TOKEN)`
   - `SERVICE (:ELEMENT :SET :GLOBAL-NAME)` (triples `SERVICE <SERVICE> <MEDIUM> <PROTOCOL>`)
   - `SERVER-MACHINE (:TOKEN)` (`"YES"`), `FILE-CONTROL-LIFETIME (:TOKEN)`
   - `PERIPHERAL (:ELEMENT :PAIR :GLOBAL-NAME :SET :PAIR :GLOBAL-NAME :TOKEN)`
   - `DEFAULT-SECONDARY-NAME-SERVER (:TOKEN)`, `INTERNET-DOMAIN-NAME (:TOKEN)`
   - `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
4. **`:NETWORK`**:
   - `NAME (:NAME)`, `NICKNAME (:ELEMENT :NAME)`, `SITE (:SITE)`
   - `TYPE (:REQUIRED, (:GLOBAL-NAME))` (`CHAOS`, `INTERNET`, `DNA`, ...)
   - `SUBNET (:ELEMENT :PAIR :TOKEN :SET :PAIR :GLOBAL-NAME :TOKEN)`
   - `GLOBAL-NETWORK-NAME (:GLOBAL-NAME)`, `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
5. **`:PRINTER`**:
   - `NAME (:NAME)`, `TYPE (:REQUIRED, (:GLOBAL-NAME))`, `SITE (:SITE)`, `PRETTY-NAME (:TOKEN)`
   - `FORMAT (:ELEMENT :GLOBAL-NAME)`, `INTERFACE (:GLOBAL-NAME)`, `INTERFACE-OPTIONS (:SET :PAIR :GLOBAL-NAME :TOKEN)`
   - `HOST (:HOST)`, `PROTOCOL (:ELEMENT :GLOBAL-NAME)`
   - `BODY-CHARACTER-STYLE (:TRIPLE :GLOBAL-NAME :GLOBAL-NAME :GLOBAL-NAME)`, `HEADING-CHARACTER-STYLE (:TRIPLE :GLOBAL-NAME :GLOBAL-NAME :GLOBAL-NAME)`
   - `DPLT-LOGO (:GLOBAL-NAME)`, `CHARACTER-SIZE (:PAIR :TOKEN :TOKEN)`, `PAGE-SIZE (:PAIR :TOKEN :TOKEN)`
   - `FONTS-WIDTHS-FILE (:TOKEN)`, `PRINTER-LOCATION (:TRIPLE :TOKEN :TOKEN :TOKEN)`, `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
6. **`:USER`**:
   - `NAME (:NAME)`, `LOGIN-NAME (:ELEMENT :PAIR :TOKEN :HOST)`
   - `LISPM-NAME (:REQUIRED, (:TOKEN))`, `PERSONAL-NAME (:REQUIRED, (:TOKEN))`
   - `NICKNAME`, `WORK-ADDRESS`, `WORK-PHONE`, `HOME-ADDRESS`, `HOME-PHONE` (`:TOKEN`)
   - `HOME-HOST (:REQUIRED, (:HOST))`, `MAIL-ADDRESS (:REQUIRED, (:PAIR :TOKEN :HOST))`
   - `BIRTHDAY`, `PROJECT`, `SUPERVISOR`, `AFFILIATION`, `REMARKS` (`:TOKEN`), `TYPE (:GLOBAL-NAME)`
   - `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`
7. **`:FILE-SYSTEM`** *(introduced in protocol version `5`, `class-definitions.lisp:257`)*:
   - `NAME (:NAME)`, `HOST (:REQUIRED, (:HOST))`, `TYPE (:REQUIRED, (:GLOBAL-NAME))`
   - `ROOT-DIRECTORY (:REQUIRED, (:TOKEN))`, `PRETTY-NAME (:REQUIRED, (:TOKEN))`
   - `NICKNAME (:ELEMENT :NAME)`, `SHORT-NAME (:ELEMENT :NAME)`, `USER-PROPERTY (:ELEMENT :PAIR :GLOBAL-NAME :TOKEN)`

#### `WRITE-COMPLETE-DUMP` Ordering & Minimal Bootstrap Payload

`WRITE-COMPLETE-DUMP` (`namespace-server.lisp:289-306`, `class-definitions.lisp:60`) emits:
1. `TIMESTAMP <ts>\r\r`
2. `NAMESPACE` record
3. `SITE` record(s) whose `:LOCAL-NAMESPACE` matches
4. Non-globally-named classes in `*ALL-CLASSES*` order (`cl:pushnew` accumulates reverse definition order: `:FILE-SYSTEM`, `:USER`, `:PRINTER`, `:NETWORK`, `:HOST`, filtered by `class-first-protocol-version <= *NAMESPACE-PROTOCOL-VERSION*`)
5. Trailing `\r` (end of stream).

*(Note: `RELOAD-NAMESPACE-FROM-STREAM` uses `OBJECT-FIXUP` / `NAME-FIXUP` forward references, so `QUERY` and `COMPLETE` dumps resolve cross-object references regardless of record order.)*

Minimal bootstrap payload (with `\n` standing for LispM `0x8D`, and trailing space on `ADDRESS CHAOS <octal> ` in v6):

```text
TIMESTAMP 2900000000

NAMESPACE MY-SITE
PRIMARY-NAME-SERVER BOOT-SRV
SEARCH-RULES MY-SITE
DESCRIPTOR-FILE "BOOT-SRV:/sys/site/my-site-namespace.text"

SITE MY-SITE
PRETTY-NAME "My Site"
LOCAL-NAMESPACE MY-SITE
SITE-DIRECTORY "BOOT-SRV:/sys/site/"
HOST-FOR-BUG-REPORTS BOOT-SRV
TIMEZONE EST

USER LISP-MACHINE
LOGIN-NAME lispm BOOT-SRV
LISPM-NAME "Lisp Machine"
PERSONAL-NAME "Lisp Machine"
HOME-HOST BOOT-SRV
MAIL-ADDRESS lispm BOOT-SRV
TYPE DAEMON

NETWORK CHAOS
SITE MY-SITE
TYPE CHAOS

HOST BOOT-SRV
SITE MY-SITE
SYSTEM-TYPE UNIX42
MACHINE-TYPE UNIX
ADDRESS CHAOS 402 
SERVICE FILE CHAOS NFILE
SERVICE FILE CHAOS QFILE
SERVICE NAMESPACE CHAOS NAMESPACE
SERVICE NAMESPACE-TIMESTAMP CHAOS-SIMPLE NAMESPACE-TIMESTAMP
SERVICE TIME CHAOS-SIMPLE TIME-SIMPLE
SERVICE WHO-AM-I CHAOS-SIMPLE WHO-AM-I
SERVICE CHAOS-STATUS CHAOS-SIMPLE CHAOS-STATUS

HOST XL-A
SITE MY-SITE
SYSTEM-TYPE LISPM
MACHINE-TYPE XL1200
ADDRESS CHAOS 401 
SERVICE CHAOS-STATUS CHAOS-SIMPLE CHAOS-STATUS
SERVICE TIME CHAOS-SIMPLE TIME-SIMPLE

```

> **Non-`:LISPM` `SYS:` Host Login Requirement (`distribution.lisp:1001-1006`):**
> When the host holding `:SITE-DIRECTORY` has `:SYSTEM-TYPE` other than `:LISPM` (e.g. `UNIX42` or `VMS4.4`), `USER LISP-MACHINE` **must** include `LOGIN-NAME <user> <sys-host>` so `fs:with-automatic-login-to-sys-host` can log in to the file server automatically without prompting interactively.

#### Minimal `SYS:SITE;SYS.TRANSLATIONS`

Genera `CL:LOAD`s `SYS:SITE;SYS.TRANSLATIONS` in package `"FS"` during `change-local-site-2` (`io/logpath.lisp:2043-2064`):

```lisp
;;; -*- Mode: Lisp; Syntax: Common-Lisp; Package: FS; Base: 10 -*-
(fs:set-logical-pathname-host
  "SYS"
  :translations
  '(("SYS:SITE;*.*.*" "BOOT-SRV:/sys/site/*.*.*")
    ("SYS:**;*.*.*" "BOOT-SRV:/sys/**/*.*.*")))
```

If `SYS:` is meant to keep pointing to local FEPFS/LMFS for system code while only `SYS:SITE;` lives on `BOOT-SRV`, keep the existing local translations for `SYS:**;` and include `("SYS:SITE;*.*.*" ...)` so `*sys-translation-rules*` (`:site-directory`) and `find-sys-site` resolve cleanly (`io/syshost.lisp:105-171`).

### 4.5 `STATUS` (`:CHAOS-STATUS`, `network/chaos-servers.lisp:42-163`, `chaos-user.lisp:1189-1227`)

Recommended diagnostic service (used by `HOSTAT` and `neti:host-up-p`):
- **Contact Name:** `"STATUS"` (`RFC` or `BRD`).
- **Reply (`ANS`):**
  - Bytes `0..31`: Host pretty name, NUL-padded (`0x00`) to 32 bytes.
  - Optional interface meter blocks (`nbytes = 32 + 36 * N`):
    - Two LE `u16`: `id = #o400 + subnet` (for 32-bit format; `#o400..#o777`), `word_count = 16` (16 × 16-bit words = 8 × 32-bit LE counters).
    - 8 × LE `u32`: `rx_pkts`, `tx_pkts`, `tx_aborts`, `lost_rsc`, `crc_errors`, `ram_errors (0)`, `aln_errors`, `short_pkts`.

### 4.6 `QFILE` (`"FILE 1"`) & `NFILE` (`"NFILE"`) Remote File Protocols

Genera accesses `SYS:SITE;` over Chaosnet using either `:NFILE` (preferred, desirability `0.77`, `io/nfile-user.lisp:81-94`) or `:QFILE` (fallback, desirability `0.75`, `io/qfile.lisp:64-72`).

#### `NFILE` (`"NFILE"`, `io/nfile-user.lisp`, `io/nfile-server.lisp`, `network/token-stream.lisp`)

- **Control Connection:** Client opens Chaosnet stream to `"NFILE"`.
- **Chaosnet Framing (`:chaos-token-list`, `chaos-user.lisp:927-928, 1472-1477`):**
  On Chaosnet, `CHAOS-TOKEN-LIST-STREAM` inherits directly from `(NETI:TOKEN-LIST-STREAM NETI:STREAM-WITH-MARK BINARY8-STREAM)` — **without** `BUFFERED-STREAM-WITH-MARK`'s 2-byte big-endian record length prefixes (those are only used over TCP `:byte-stream-with-mark`, `token-stream.lisp:45-64, 138-294`).
  - `DAT` (`0x80`) packets carry raw `TOKEN-LIST-STREAM` encoded lists/atoms.
  - Chaos opcode `201` (`0x81`, `nbytes = 0`) carries stream synchronous marks (`:SEND-MARK` / `NETI:MARK-SEEN`).
- **`TOKEN-LIST-STREAM` Wire Encoding (`network/token-stream.lisp:302-481`):**

| Byte(s) | Constant | Meaning |
| :--- | :--- | :--- |
| `0..199` (`0x00..0xC7`) | `< %COUNT-LIMIT` | Short string: 1-byte length `L`, followed by `L` raw bytes (LispM charset). |
| `200` (`0xC8`) | `%PUNCTUATION-PAD` | No-op padding byte. |
| `201` (`0xC9`) | `%PUNCTUATION-LONG` | Long string: 4-byte LE `u32` length `L`, followed by `L` bytes. |
| `202` (`0xCA`) | `%PUNCTUATION-TOP-LEVEL-BEGIN` | Start of top-level token list (depth 0 -> 1). |
| `203` (`0xCB`) | `%PUNCTUATION-TOP-LEVEL-END` | End of top-level token list (depth 1 -> 0). Also v1 data EOF. |
| `204` (`0xCC`) | `%PUNCTUATION-BEGIN` | Start of nested list. |
| `205` (`0xCD`) | `%PUNCTUATION-END` | End of nested list. |
| `206` (`0xCE`) | `%PUNCTUATION-SHORT-INTEGER` | 1-byte unsigned integer (`u8`) follows. |
| `207` (`0xCF`) | `%PUNCTUATION-LONG-INTEGER` | 1-byte byte-count `k`, followed by `k`-byte LE unsigned integer (`0 <= n < 2^63`; negative integers error at `token-stream.lisp:469-472`). |
| `208` (`0xD0`) | `%PUNCTUATION-KEYWORD` | Keyword symbol: next string token (e.g. `0x03 "EOF"`) interned in `KEYWORD`. |
| `209` (`0xD1`) | `%PUNCTUATION-TRUE` | Boolean `T` (`NIL` / `()` is encoded `CA CB` at top level and `CC CD` inside nested lists; `NFILE-KEYWORD-LIST-CALLER` omits `&KEY` pairs whose value is `NIL`). |

- **Control Handshake & Commands:**
  1. `(:LOGIN <user> [<password>] :USER-VERSION 2 ...)` (where `<password>` is `NIL` / `CC CD` if unset) -> `(:LOGIN <tid> :NAME <user> :HOMEDIR-PATHNAME <path> :SERVER-VERSION 2 :PROPERTY-INDEX-TABLE (...))`.
  2. `(:DATA-CONNECTION <tid> <input-handle> <output-handle>)` (`nfile-user.lisp:618-655`, `nfile-server.lisp:952-1001`):
     - Server calls `:start-open-auxiliary-stream nil :application-id "NFD"` -> listens on contact name `"NFD<n>"` and replies `(:DATA-CONNECTION <tid> "NFD<n>")` (`nfile-server.lisp:958, 1001`).
     - Client receives `"NFD<n>"` and connects **forward** (`active-p = T`) to `"NFD<n>"` (`nfile-user.lisp:622-631`). *(Contrast with `QFILE` below!)*
  3. `(:OPEN <tid> <handle-or-nil> <pathname> <:INPUT|:OUTPUT|:PROBE|...> <binary-p-or-:DEFAULT> ...)` (`nfile-user.lisp:1308-1322`, `nfile-server.lisp:837-838, 1342-1354`) -> server replies `(:OPEN <tid> <truename-string> <binary-p> (<key> <val> ...))` (two positional values followed by a nested metadata plist); for `:INPUT`, server data loop streams file contents over the `"NFD<n>"` Chaosnet stream (`DAT` packets of `TOKEN-LIST-STREAM` data chunks `0..199` / `0xC9`) followed by **v2 bare `:EOF`** (`D0 03 45 4F 46`, i.e., `%PUNCTUATION-KEYWORD` + `"EOF"`, `token-stream.lisp:522-525, 732-736`; v1 sends bare `0xCB`).
  4. `(:CLOSE <tid> <handle> <abort-p>)` (`nfile-user.lisp:1819-1827`, `nfile-server.lisp:1268-1354`) -> closes file opening and replies `(:CLOSE <tid> <truename-string> <binary-p> (<key> <val> ...))`.

#### `QFILE` (`"FILE 1"`, `io/qfile.lisp`, `io/qserver.lisp`)

- **Control Connection:** Client connects to `"FILE 1"` (`*FILE-CONTACT-NAME*`, `qfile.lisp:179`).
- **Control Framing:** Each control `DAT` packet holds one command/response string (`"<TID> <HANDLE-OR-SP> <COMMAND>..."`, with `\r` `0x8D` line breaks for multi-line commands such as `OPEN` / `DELETE` / `DIRECTORY`).
- **Reverse Data Connection (`qfile.lisp:420-465`):**
  - Client generates `I<n>` and `O<n>` handles, **listens locally** on contact name `"O<n>"` (`chaos:listen output-handle 15 nil`), and sends `"<TID>  DATA-CONNECTION <I<n>> <O<n>>"` over the control connection.
  - Server connects **back** (`RFC` to `"O<n>"` on client), client `ACCEPT`s, and server replies `"<TID>  DATA-CONNECTION"` on the control connection.
- **Data Stream Opcodes (`qfile.lisp:46-52`, `qserver.lisp:800-860`):**
  - `0x80` (`DAT`): character file data (`0x8D` line endings)
  - `0xC0` (`%FILE-BINARY-OPCODE` = `DAT-OP | #o100` = `300` octal): 16-bit LE binary file data
  - `0x81` (`201`): synchronous mark (`%FILE-SYNCHRONOUS-MARK-OPCODE`)
  - `0x82` (`202`): asynchronous mark (`%FILE-ASYNCHRONOUS-MARK-OPCODE`)
  - `0x83` (`203`): notification (`%FILE-NOTIFICATION-OPCODE`)
  - `0x0C` (`EOF`): controlled end-of-file on data connection.

---

## 5. Exhaustive Catalog of Genera 8.3 Chaosnet Protocols

The catalog below consolidates all Chaosnet contact names, protocols, servers, and direct `chaos:listen` endpoints verified across `genera-original/sys.sct/` and a live Genera 8.3 world (`chaos:*chaos-contact-names*` = 44 entries, `neti:*servers*` = 49 entries, `neti:*services-enabled*` = 53 entries, `neti:*protocol-list*`).

### 5.1 Core `chaos:*chaos-contact-names*` Registry (`network/chaos-defs.lisp:581-615`)

*(Base `defconst` has 33 entries / 32 unique protocols because `:notify` appears twice at lines 593 and 602.)*

| # | Protocol Keyword | Contact Name | Mode / Medium | Primary Source |
| :-: | :--- | :--- | :--- | :--- |
| 1 | `:packet-echo` | `"ECHO"` | `:chaos` stream | `chaos-defs.lisp:582`, `chaos-servers.lisp:191` |
| 2 | `:babel` | `"BABEL"` | `:chaos` stream | `chaos-defs.lisp:583`, `distribution.lisp:1249` |
| 3 | `:telnet` | `"TELNET"` | `:byte-stream` (`:login`) | `chaos-defs.lisp:584`, `telnet.lisp:1316`, `network-terminal.lisp:308` |
| 4 | `:telsup` | `"TELSUP"` | `:byte-stream` (`:login`) | `chaos-defs.lisp:585`, `telnet.lisp:1335` |
| 5 | `:chaos-mail` | `"MAIL"` | `:chaos` stream | `chaos-defs.lisp:586`, `zmail/chaos-mail.lisp:74,355` |
| 6 | `:time-simple` | `"TIME"` | `:datagram` (`:chaos-simple`) | `chaos-defs.lisp:587`, `protocols.lisp:63,96` |
| 7 | `:reset-time-server` | `"RESET-TIME-SERVER"` | `:datagram` | `chaos-defs.lisp:588`, `protocols.lisp:44,50` |
| 8 | `:name` | `"NAME"` | `:chaos` / `:byte-stream` | `chaos-defs.lisp:589`, `protocols.lisp:406,565` |
| 9 | `:supdup` | `"SUPDUP"` | `:byte-stream` (`:login`) | `chaos-defs.lisp:590`, `telnet.lisp:1322`, `network-terminal.lisp:594` |
| 10 | `:tcp-gateway` | `"TCP"` | `:chaos` stream | `chaos-defs.lisp:591`, `ip-tcp/gateway-tcp.lisp:75,343` |
| 11 | `:uptime-simple` | `"UPTIME"` | `:datagram` (`:chaos-simple`) | `chaos-defs.lisp:592`, `protocols.lisp:214,225` |
| 12 | `:notify` | `"NOTIFY"` | `:datagram` | `chaos-defs.lisp:593,602`, `protocols.lisp:888,915` |
| 13 | `:namespace` | `"NAMESPACE"` | `:byte-stream` | `chaos-defs.lisp:594`, `namespace-server.lisp:48`, `namespace-user.lisp:327` |
| 14 | `:namespace-timestamp` | `"NAMESPACE-TIMESTAMP"` | `:datagram` | `chaos-defs.lisp:595`, `namespace-server.lisp:328`, `namespace-user.lisp:333` |
| 15 | `:chaos-status` | `"STATUS"` | `:chaos` (`:simple-p t`) | `chaos-defs.lisp:596`, `chaos-servers.lisp:42` |
| 16 | `:chaos-routing-table` | `"DUMP-ROUTING-TABLE"` | `:chaos` (`:simple-p t`) | `chaos-defs.lisp:597`, `chaos-servers.lisp:165` |
| 17 | `:lispm-finger` | `"FINGER"` | `:datagram` | `chaos-defs.lisp:598`, `protocols.lisp:367,709` |
| 18 | `:qfile` | `"FILE"` *(RFC `"FILE 1"`)* | `:chaos` | `chaos-defs.lisp:599`, `io/qfile.lisp:64,179`, `io/qserver.lisp:102` |
| 19 | `:new-file` | `"NEW-FILE"` | legacy pre-NFILE alias | `chaos-defs.lisp:600`, `io/nfile-user.lisp:47` |
| 20 | `:send` | `"SEND"` | `:byte-stream` | `chaos-defs.lisp:601`, `zmail/converse/converse.lisp:1673,1698` |
| 21 | `:band-transfer` | `"BAND-TRANSFER"` | `:byte-stream` | `chaos-defs.lisp:603`, `l-sys/band.lisp:440,1734` |
| 22 | `:rtape` | `"RTAPE"` | `:byte-stream` | `chaos-defs.lisp:604`, `lmtape/rtape-server.lisp:46`, `rtape-user.lisp:833` |
| 23 | `:eval` | `"EVAL"` | `:byte-stream` | `chaos-defs.lisp:605`, `protocols.lisp:801` |
| 24 | `:lgp` | `"LGP"` | `:byte-stream` | `chaos-defs.lisp:606`, `hardcopy/lgp-user.lisp:69`, `print/lgp-server.lisp.~1505~:56` |
| 25 | `:lgp-queue` | `"LGP-QUEUE"` | `:byte-stream` | `chaos-defs.lisp:607`, `hardcopy/lgp-user.lisp:44`, `print/lgp-server.lisp.~1505~:135` |
| 26 | `:dover` | `"DOVER"` | `:byte-stream` | `chaos-defs.lisp:608`, `unsupported/hardcopy/xgp.lisp.~1511~:500` |
| 27 | `:dover-status` | `"DOVER-STATUS"` | `:datagram` | `chaos-defs.lisp:609`, `unsupported/hardcopy/xgp.lisp.~1511~:504` |
| 28 | `:chaos-screen-spy` | `"SPY"` | `:chaos` (`OPN` + `UNC`) | `chaos-defs.lisp:610`, `chaos-servers.lisp:282` |
| 29 | `:who-am-i` | `"WHO-AM-I"` | `:datagram` (`:simple-p t`) | `chaos-defs.lisp:611`, `namespace-server.lisp:345`, `namespace-user.lisp:350` |
| 30 | `:print-disk-label` | `"PRINT-DISK-LABEL"` | `:byte-stream` | `chaos-defs.lisp:612`, `protocols.lisp:824,831` |
| 31 | `:tty-login` | `"TTYLINK"` | `:byte-stream` (`:login`) | `chaos-defs.lisp:613`, `telnet.lisp:1347`, `network-terminal.lisp:222` |
| 32 | `:3600-login` | `"3600-LOGIN"` | `:byte-stream` (`:login`) | `chaos-defs.lisp:614`, `telnet.lisp:1333`, `network-terminal.lisp:659` |

### 5.2 Dynamically Registered Contact Names (`chaos:add-contact-name-for-protocol`)

| # | Protocol Keyword | Contact Name | Mode / Medium | Primary Source |
| :-: | :--- | :--- | :--- | :--- |
| 33 | `:nfile` | `"NFILE"` *(data `"NFD<n>"`)* | `:chaos-token-list` / `:byte-stream-with-mark` | `io/nfile-user.lisp:81,94`, `io/nfile-server.lisp:171,958` |
| 34 | `:domain` | `"DOMAIN"` | `:byte-stream` | `network/domain-chaos-access-paths.lisp:78,80`, `ip-domain-server/domain-server.lisp.~3044~:675` |
| 35 | `:chaos-foreign-index` | `"FOREIGN-INDEX"` | `:chaos` (`:simple-p` ANS) | `ip-tcp/chaos-unc-interface.lisp:211,217` |
| 36 | `:converse` | `"CONVERSE"` | `:byte-stream` | `zmail/converse/converse.lisp:1739,1741,1840` |
| 37 | `:expand-mailing-list` | `"EXPAND-MAILING-LIST"` | `:byte-stream` | `zmail/chaos-mail.lisp:407,411` |
| 38 | `:smtp` | `"SMTP"` | `:byte-stream` | `zmail/smtp.lisp:486,494` |
| 39 | `:printer-queue` | `"PRINTER-QUEUE"` | `:byte-stream-with-mark` | `hardcopy/printer-queue-user.lisp:1142,1146`, `print/printer-queue-server.lisp.~1512~:87,97` |
| 40 | `:configuration` | `"CONFIGURATION"` | `:byte-stream` | `sys/configuration.lisp:175,204,208` |
| 41 | `:lgp-status` | `"LGP-STATUS"` | `:datagram` | `hardcopy/lgp-user.lisp:55,67`, `print/lgp-server.lisp.~1505~:154` |
| 42 | `:rpc-big-in-little-bytes` | `"RPC"` | `:byte-stream` / `chaos:listen` | `embedding/rpc/stream-agent.lisp:209,219,224` |
| 43 | `:echo-xcn-token-list` | `"ECHO-XCN-TOKEN-LIST"` | `:transaction-token-list` | `network/transaction-token-list.lisp:217,220,222` |
| 44 | `:chaos-site-names` | `"SITE-NAMES"` *(server `:site-names`)* | `:chaos` / `:byte-stream` | `examples/server-finger.lisp:591,602,604` |
| 45 | `:append` | `"APPEND"` | `:byte-stream` | `nsage/data.lisp:198,218,226` |
| 46 | `:mailer-forwarding-table` | `"MAILER-FORWARDING-TABLE"` | `:byte-stream` | `mailer/mailboxes.lisp.~1555~:615,628,634` |
| 47 | `:asynch-dbfs-page` | `"ASYNCH-DBFS-PAGE"` | `:byte-stream-with-mark` | `statice/file/remote.ibin.~43~` *(Statice DBFS)* |

*(Base `defconst` contributes 33 list entries; entries 33–43 are 11 additions in core/standard Genera 8.3 systems (`sys/sysdcl.lisp.~1039~:460,577`), matching the 44 entries observed in `chaos:*chaos-contact-names*` in `node-a.raw`. Entries 44–47 live in example/optional/layered modules.)*

### 5.3 Direct Chaos Listeners, Non-Contact-Table Protocols, & Generic `:byte-stream` Services

| # | Identifier / Contact | Mechanism | Role & Source |
| :-: | :--- | :--- | :--- |
| 48 | `:pseudonet-gateway` | `chaos:define-chaos-protocol` | Gateway pseudonet stream using host address contact string (`network/networks.lisp:199`). |
| 49 | `"FOREIGN"` | `chaos:listen "FOREIGN"` | UNC-encapsulated IP-over-Chaosnet link listener (`ip-tcp/chaos-unc-interface.lisp:195`). |
| 50 | `"MINI"` (`"MINI LISPM "`) | Raw Chaosnet packets | Minimal cold-boot/mini file transfer client (`io/lmini.lisp:90`). |
| 51 | `"SINK"` / `"SOURCE"` / `"UNC-SOURCE"` | `chaos:listen` | Benchmark sink/source servers (`network/chaos-servers.lisp:183-209`, `chaos-perf.lisp:162`). |
| 52 | `"self-sink"` / `"self-echo"` / `"FAKE-RPC"` | `chaos:listen` | Loopback test & RPC test listeners (`network/chaos-perf.lisp:77,120`, `embedding/rpc/reliable-stream.lisp:427`). |
| 53 | `"O<n>"` / `"NFD<n>"` | `chaos:listen` / `:start-open-auxiliary-stream` | Dynamic data connections for `QFILE` (`io/qfile.lisp:431`) and `NFILE` (`io/nfile-server.lisp:958`). |
| 54 | Generic `:byte-stream` / legacy services | `neti:*servers*` (49) / `neti:*services-enabled*` (53) / `neti:*protocol-list*` | Includes `:ascii-name` (`protocols.lisp:400`), `:mail-probe` (`mailer/toplevel.lisp.~1560~:755`), `:talk` (`ip-tcp/talk.lisp:1078`), `:x-window-system` (`x11/clx/dependent.lisp:1243`), `:unix-rexec` / `:unix-rsh` (`embedding/ux/unix-protocols.lisp:44,46`), `:telenet-pad` (`dialnet/pad.lisp:128`), `:rfc-811` (`ip-tcp/distribution.lisp:184`), `:time-msb` (`protocols.lisp:80`), `:rpc` / `:rpc-little-ender` (`embedding/rpc/stream-agent.lisp:163-186`), plus legacy `*supported-services*` host entries `:gensym`, `:gmsgs`, `:bye`, `:spell`, `:pup-gateway` (`distribution.lisp:1248-1344`). |

---

## 6. Verification Status & Open Gaps

- **Source-verified:** Every wire constant, packet field, state-machine transition, `NAMESPACE` v6 parser/serializer rule, class template, `TIME`/`WHO-AM-I`/`STATUS` handler, and `QFILE`/`NFILE` opcode in this document is verified directly against `genera-original/sys.sct/` and `emu/src/`.
- **Wire-verified (`/tmp/xl1200-netlab/bridge.pcap`, `node-a-ser.log`, `node-b-ser.log`):** Two live `ivory-xl1200` Genera 8.3 nodes (`#o401` `XL-A` and `#o402` `XL-B`) verified Chaosnet ARP (`0x0806` `ptype=0x0804`, LE addresses), 60-byte TX padding with residual bytes, `STATUS` (`HOSTAT`), `TIME`, `UPTIME`, and `NAME` (`OPN` + `STS` + `DAT` + `EOF` + `CLS`).
- **Remaining Open Gap:** No live multi-node end-to-end wire capture has yet been recorded for a fresh `DISTRIBUTION` world executing `Set Site` (`WHO-AM-I` `BRD` -> `NAMESPACE` `PROTOCOL-VERSION 6` -> `INCREMENTAL COMPLETE` / `QUERY` -> `NFILE` `SYS:SITE;SYS.TRANSLATIONS` load). All `WHO-AM-I` -> `NAMESPACE` -> `NFILE` transitions are therefore source-verified and ready for prototype server testing against a booted `ivory-xl1200` node over `--eth-tap` / `--eth-veth`.
