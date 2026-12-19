# T-007 CI fix: Windows RPC send hang (commit 91bbf00)

Branch: task/ci-fix4 · Attempt: n/a (CI fix) · Date: 2026-12-19

## Code review (reviewer)

Review: APPROVE

Scope reviewed: `cmake/Dependencies.cmake`, `engine/rpc/WebSocketTransport.{h,cpp}`. I checked them against the
IXWebSocket v11.4.6 sources (`~/.cache/CPM/ixwebsocket/git-2efe037c9cc9/ixwebsocket/`).

Root-cause check against upstream sources:
- `IXWebSocketTransport.cpp:181` is the only place that sets `_blockingSend = true` (server `connectToSocket`). The
  constructor sets it to false, so the patched server path matches what IXWebSocket clients always do.
- With blocking send, `sendData` (l.935-938) calls `wakeUpFromPoll(kSendRequest)` and then `flushSendBuffer()` on the
  caller's thread. That function calls `Socket::isReadyToWrite(10)`, which goes through `Socket::poll` with the shared
  `_selectInterrupt`. On Windows, `ix::poll` (IXNetSystem.cpp:104-200) calls `WSAEventSelect` on the socket, and
  `~WSAEvent` deselects it with `WSAEventSelect(fd, ev, 0)`. A second thread doing this cancels the network thread's
  FD_READ selection. The network thread then sits in `isReadyToRead(-1)` with no pings, which matches the failure.
  The sender thread also consumed `SelectInterruptEvent` values meant for the network thread (`read()` pops them).
  The patch removes both problems.
- After the patch, the only calls that come from other threads are `appendToSendBuffer` and `sendOnSocket`, which
  hold `_txbufMutex` and take `_socketMutex` around `send()`, plus `bufferedAmount()` (under `_txbufMutex`) and
  `wakeUpFromPoll` (under `_socketMutex`, with a mutex-protected value list and a manual-reset event). No thread
  other than the network thread polls the socket. `close()` from the engine thread sets `_requestInitCancellation`
  first, so a network thread stuck in `flushSendBuffer` exits.
- Overflow semantics are kept. A non-reading client keeps `_txbuf` at 1 MiB or more, the sender stops dequeuing,
  the queue overflows, `enqueue` sets `stopping` and notifies (so `waitForSocketRoom` returns false), and then
  `closeOnce(1008)` runs. Shutdown is prompt: `requestStop` notifies the same condition variable.
- The CMake patch is robust. It requires exactly one match, fails configure if the source is not in the target's
  list, keeps the cache pristine and uses `ONLY_IF_DIFFERENT`. `file(COPY_FILE)` needs CMake 3.21, and the repo
  requires 3.25. I verified that the regenerated copy has the patch (l.181) and that `build.ninja` references it.

Local verification (linux-debug, fresh configure + build): `ctest -R "T-007|T-016"` passed 29/29, including
T-007 RPC server integration. I can't reproduce the Windows hang on Linux, so the Windows CI run is the real check.

| # | Severity | File:line | Finding | Resolution |
|---|---|---|---|---|
| 1 | minor | engine/rpc/WebSocketTransport.h:25-28, 40-43 | "at most ~1 MiB more" understates the bound. The check runs before `sendText`, so IXWebSocket can hold just under 1 MiB plus one whole message (up to any response size). Per-client worst case is 8 MiB queue + 1 MiB + one message + kernel buffers. Bounded and acceptable, but the wording should say so. | open |
| 2 | minor | tests/rpc/test_rpc_server.py:477 | Stale test comment: "the stalled client's sender is blocked". After this change the sender waits on `bufferedAmount()`, and the network thread does the flushing. The assertions are unaffected. | open |
| 3 | minor | engine/rpc/WebSocketTransport.cpp:33-36 | No Linux regression test guards the patch. One option is a C++ test that a server-side `sendText` of more than the kernel buffers to a non-reading raw client returns promptly. It would fail if the patch silently stopped applying. The configure-time match check covers most of that drift risk. | open (suggestion) |
| 4 | minor | docs/DECISIONS.md:99 | The T-007 ADR says IXWebSocket v11.4.6 is used unmodified and describes the sender as blocking. A locally patched BSD-3 dependency deserves a short decision or assumption entry (BSD-3 allows modified copies; keep the upstream license notice in binary distributions). The orchestrator should record it. | open (orchestrator) |
| 5 | minor (uncertain) | engine/rpc/WebSocketTransport.cpp:35 | On Windows, the default timer resolution (~15.6 ms) makes the 2 ms `wait_for` effectively ~15 ms. It only matters while a client is 1 MiB or more behind, so throughput to a slow client drops slightly. No correctness impact. | accepted |

Notes (not findings, behavior predates this change): IXWebSocket's network thread does not read while it is inside
`flushSendBuffer()` with a non-empty `_txbuf`. This was already true before the patch, because `sendData` woke it
with `kSendRequest` too. A client that pipelines a lot of request bytes without reading could still back up in
theory. The test batches (~30 KB of requests per batch) are far from that.
