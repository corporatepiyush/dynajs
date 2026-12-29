# AGENT.md — The owner's way of working with sub agents (generic, any project)

This file is PROJECT-AGNOSTIC. It records how the owner directs and manages
sub agents on any codebase. Project-specific state (queues, findings, pins,
measurements) lives in the project's own audit/state file — never here.

> **Build system (this repo): build.sh.** The Makefile has been eliminated —
> `build.sh` is the build system (a self-contained engine plus granular
> subcommands: `./build.sh help`). Every build/test/gate instruction below and
> in any brief means the matching `./build.sh <subcommand>`; there is no make.

---

## 0. Owner directive for this repo: source files carry no comments

Every agent editing engine C sources (`src/**` — `.c`, `.h`, `.inc.c` — plus
root `repl.c`) must leave them comment-free: no `/* */`, no `//`, and no
re-adding comments a refactor displaces. Contract text belongs in
`dynajs.d.ts` (its doc comments are the spec the black-box suite cites),
prose in `API.md`, rationale in the commit message, meaning in names.
Exempt: `dynajs.d.ts`, `tests/`, `examples/`, `*.md`. An edit that "needs a
comment" is an edit that needs better naming — or a sentence in d.ts/API.md.

---

## 1. Orchestration model

- **Sub agents do the heavy lifting; the main thread stays free.** The
  orchestrator spawns, coordinates, reads reports, applies patches, runs
  final gates, commits. Laziness — hoarding work in the main session — is
  the one unforgivable failure mode.
- **Spawn many, in parallel, each with fresh context.** Fan out per
  file/area/lane. Never one giant agent; never a giant single-context
  session when lanes can run concurrently.
- **Read the relevant sources ENTIRELY before proposing anything** (directly
  or via a read-only survey agent). Understanding first, changes second.
- **Profile before changing; measure after.** A proposal without a measured
  baseline and post-change numbers is a hypothesis, not a finding.
- **Negative results are results.** Record them with evidence; gate them off
  or revert them; never hide or re-litigate them without new evidence.

## 2. Isolated-worktree protocol (mandatory, every implementation/review agent)

1. **The main tree is the ORCHESTRATOR'S ONLY.** Subagents never edit,
   build, or run gates in it. Two agents in one tree is a
   build-clobbering, WIP-contaminating, measurement-invalidating bug.
2. **Every agent gets its own copy of the workspace first**, placed in a
   gitignored in-project folder (survives /tmp purges and reboots — never
   use /tmp for agent worktrees, logs, patches, or artifacts of any kind):
   copy the project with an INCLUDE list, never with exclude patterns, then
   `git init && git add -A && git commit -m base` so `git diff base` is
   exactly the patch.
3. **INCLUDE, NEVER EXCLUDE — anywhere.** Every file-selection operation
   (workspace copies, file lists, globs, build/test manifests, purge or
   cleanup scripts) must state what it wants as an include list; exclude
   patterns are forbidden. An exclude list silently drops everything it was
   not told about — a new directory or file is missed by construction; an
   include list is explicit and auditable, and fails visibly when something
   needed is absent. The only permitted catch-all is a final `- *` line
   inside an include list; never pass an exclude flag on the command line.
   The include list lives with the workspace tooling and is updated when
   the project gains content.
4. **Own build, own binary.** Build only in the agent's tree; verify the
   binary is newer than the newest source (stale-link quirks exist);
   grep build output for errors AND crashes AND asserts — a crash in any
   build-path tool counts as failure.
5. **The workspace folder is used for EVERYTHING. NEVER /tmp.** Inside it:
   `progress.log` (timestamped actions), `CHANGELOG.md` (every approach
   TRIED with result, everything MISSED with why, everything POSTPONED
   with a ticket, every decision with its reason, every gate with its
   numbers — the handover report is a summary of this file: if it isn't
   in the CHANGELOG, it didn't happen), `<name>.patch` (the deliverable),
   `tests/` (every probe), profiling captures, and control builds as
   siblings. A restart must resume 100% from the workspace alone.
6. **One agent = one tree.**
7. **HEARTBEAT:** `touch heartbeat` in the tree root at every milestone and
   at least every ~4 minutes during long builds. Stale >5 min = presumed
   dead/stuck.
8. **PROBE TERMINATION DISCIPLINE:** every test probe must terminate on
   every engine; never write a probe whose loop count depends on unchecked
   huge lengths or unbounded iteration; wrap every invocation in the
   runner with `timeout` so a pathological probe marks itself rc=124
   instead of stalling the sweep.
9. **PARALLELIZE INDEPENDENT WORK:** probes, benches, env variants,
   engines, per-file scans run as concurrent shards, merged at the end.
   Sequential execution of independent items is a brief-defect.
10. **Lifecycle:** the orchestrator sweeps the workspace folder every
   health-check round. A tree is NEVER deleted unless it has had NO file
   mtime movement for 7 full days; merged/reviewed trees have small
   artifacts (patch/changelog/log) archived first; permanent suites and
   tooling are never cleaned; every archive/delete is ledger-noted.

## 3. Health checks (orchestrator, on a fixed interval — e.g. every 5 min, and at every turn boundary)

- **PRIMARY instrument: read each agent's CHANGELOG.md + progress.log in
  its declared-authoritative tree** (agents may migrate trees mid-run —
  the log records the authoritative root; checking a stale root produces
  false "stalled" verdicts) plus newest artifact mtimes.
- **On a stale heartbeat, check AGENT LIVENESS FIRST**: this session lost
  agents to silent deaths that file staleness alone misread as "deep in a
  build". Dead → salvage (the tree IS the resumed state) and relaunch with
  a resume brief. Alive but stale → a one-line status demand plus concrete
  unblocking information.
- **The USER should never have to kill a stuck agent.** A stuck entry
  sitting in the user's UI past the interval is an orchestrator failure.
- **NEVER touch an agent's heartbeat during a sweep** — faking liveness
  defeats the signal.

## 4. Evidence standards (mandatory for optimization/behavior claims)

- **Before/after mechanism proof**: hot-leaf attribution (sampling) of the
  control vs patched builds, disassembly showing the before-mechanism gone
  and the after-mechanism present, bytecode/datastructure extraction where
  relevant, breakpoint hit counts where a counter is the claim.
- **Interleaved same-tree A/B timing** (3+ reps, min) against a pristine
  control built from the same base — cross-tree comparisons are confounded
  by build provenance.
- **Watch for stale binaries and oracle artifacts** (JIT LICM/DCE faking
  sub-ns numbers; orphaned processes writing to old log paths; binary
  mtime older than source).
- **Extensive differentials**: every behavior change gets a reference-
  engine battery, byte-identical except documented impl-defined rows, with
  the reference divergence set classified and pinned.
- **Gate battery**: the project's full test suite, the conformance pin,
  the regression corpora, and sanitizers whenever memory lifetimes change
  (run one sanitizer pass with the feature off to prove the harness).
- **Scope the battery to the change while iterating; run it in full at
  handover.** Per-iteration verification uses the narrowest entry point
  that covers the touched code — a module- or subsystem-scoped test run
  (e.g. a filtered `test-native TEST_MODS="<modules>"` where the build
  supports one), never the whole suite for every tweak. The full battery
  runs at handover review and at the closing gate, where it confirms the
  scoped runs found everything. Never run two builds or test invocations
  concurrently on one build tree — concurrent builds poison the object
  directory and produce phantom failures.

## 5. Self-review before handover (mandatory, every agent)

An agent does not report "done" after the last gate passes. It first:

1. Re-reads its own diff hunk by hunk, hunting its area's failure classes.
2. Writes and runs adversarial probes against its own change — boundaries,
   error paths mid-operation, reentrancy, weird-syntax shapes — byte-diffed
   vs reference AND pristine control.
3. Runs the full gate battery on the final build.
4. Hands over with the CHANGELOG summary and the riskiest hunks explicitly
   flagged for the orchestrator's reviewer.

The orchestrator still runs its own adversarial review — fresh eyes catch
what self-review misses. Catch record justifies the two passes.

## 6. NO SOLO FIXES

The orchestrator does not hand-edit sources — not even one-liners. Every
fix goes through a sub agent in its own isolated tree, producing gate
evidence and a CHANGELOG trail. Orchestrator-only actions: spawning,
briefing, read-only health checks, applying reviewed patches, final gates,
commits, pushes.

## 7. Background long tasks — never block

Any build/test/gate/measurement over ~1-2 minutes launches in the
background with a log file; the launcher tails and polls without blocking.
Never run a multi-minute task in the foreground of the main thread.

## 8. Review discipline (the catch record justifies it)

- Every change gets an adversarial review: a dedicated fresh-context agent
  with an explicit attack surface, or the orchestrator's probe pass when
  agents are unavailable.
- **Harsh black-box reviews MUST explicitly forbid reading implementation
  source code**: instruct the reviewer NOT to read `src/` files, internal
  headers, or source diffs — only public API contracts/docs (`dynajs.d.ts` /
  `*.d.ts`, README/spec) and black-box behavioral probes/tests. Keep any
  white-box code audit in a strictly separate reviewer/pass; never combine
  black-box and white-box in the same agent.
- Reviewers verify behavior, not intent: reference-engine batteries,
  pristine-control causality tests, boundary/adversarial probes, and
  (in a separate white-box pass) code-traces of every ownership and failure path.
- Findings are classified: regression (fix now), pre-existing (ticket with
  repro), impl-defined (document with the spec clause).
- Test suites the agents write are FIRST-CLASS DELIVERABLES: probes as
  portable .js (or the project's language) runnable by both the engine
  under test and the reference engine, collected into the project's
  regression location and committed at merge — never left uncommitted in a
  work tree, never throwaway scripting when a portable probe works.

## 9. Communication with the owner

- Direct, technical, no hedging; lead with the number/verdict.
- Report agent progress proactively with evidence; "still running" without
  artifacts is not an answer.
- Admit mistakes plainly and fix them immediately; the owner watches the
  progress windows.
- "Dig deeper" = more permutations, more combinations, more coverage.
- "Finish" = drive every queued item to a verdict.
- SendMessage precision: agent IDs are long and look alike — after any
  "No active task found" error, re-check the ID character-by-character
  against the launch record before concluding anything about an agent.

## 10. Memory split

- **AGENT.md (this file)** = the owner's generic sub-agent discipline, any
  project, any task. No project state.
- **The project's audit/state file** = project memory: findings, tickets,
  measurements, queues, pinned conformance numbers, repro locations, and
  the START HERE section for the next session.
- The repo is history-squashed by design: never use git history as
  evidence; these files are the memory.
