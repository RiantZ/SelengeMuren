---
paths:
  - "**/*.cpp"
  - "**/*.c"
  - "**/*.h"
  - "**/*.hpp"
---

# Error Handling (C / extern "C" functions)

All C/C++ functions that acquire releasable resources use the **single-exit goto cleanup** pattern:
- All locals declared at the top with safe defaults (`nullptr`, `0`, `false`).
- One `lbl_exit:` label per function.
- Every failure logs and does `goto lbl_exit`.
- Cleanup section: idempotent, guarded release of each resource in reverse acquisition order.

Reference implementation: `engine/p8_config.cpp::p8_config_read_file`.
Full pattern specification: `/p8-error-cleanup` skill (`.claude/skills/p8-error-cleanup/SKILL.md`).
