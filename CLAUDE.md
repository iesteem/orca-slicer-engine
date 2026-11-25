# orca-slice-engine 项目规则

## 注释规范（每次提交强制）

自 2026-11-25 起，本仓库每次代码提交必须通过 **Code Comment Value and Review Checklist**
（`/home/joyx/Desktop/code/dev-guidelines/common/documentation/code-comments.md`，id: `common-code-comment-value`）：

- 提交前对 diff 中**新增/修改/删除**的每条注释逐项应用该 harness（Part B 协议）。
- diff 触碰的行所附着的**存量注释**：过期则必须同 commit 修复或删除（harness 第 8 项），未触碰的存量注释不追溯。
- 硬门槛：裸 `TODO`/`FIXME` 禁止入库（须含触发条件、影响、workaround、归属/暂不修理由、revisit 条件）；`FIXME(scope):` 格式。
- Bug 修复类提交（fix:*）：修复点必须有四要素注释（症状→根因→为何这样修→不这样修会怎样）+ 证据（日期/判例号/观测数字），判例号不得为唯一内容。
- 报告格式沿用 harness 协议（逐项 PASS/FAIL + 行号）。

依据：2026-11-25 全仓注释审计（报告见 `docs/reviews/`），判例 P 系列证据体系实践。
