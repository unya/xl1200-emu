## 2026-09-06T11:10:49Z

You are teamwork_preview_challenger_m6_1.
Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/

Read ORIGINAL_REQUEST.md at /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically follow-up ## Follow-up — 2026-09-06T10:10:35Z).
Read Worker M6 report and handoff:
- /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/report.md
- /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/handoff.md

Empirically challenge and stress-test the M6 macroinstruction implementations (Groups 1, 3, 4, 8):
1. Write adversarial test cases covering extreme shift counts (e.g. shifts by +/-31, +/-32, +/-100), circular rotations with large counts, edge cases in `STORE_CONDITIONAL` under varying CDR codes and tag mismatches, `TYPE_MEMBER` boundary masks, and `LOOP_INCREMENT_TOS_LESS_THAN` overflow/underflow boundaries.
2. Run the tests using `nix develop --command cargo test`.
3. Report findings in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/challenge_report.md` and write handoff in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/handoff.md` with explicit verdict (`CONFIRMED` or `DISPROVEN`).
Notify orchestrator via send_message when done.
