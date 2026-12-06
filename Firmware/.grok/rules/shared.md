# Agent Workflow

## Core rules
- Work only on feature branches. Never push directly to `main`.
- Never force-push or rewrite history.
- Always use the GitHub CLI (`gh`) for issues, pull requests, labels, milestones, and Project board updates.
- `gh` should already be authenticated.
- Be concise and direct. Sacrific grammar for concision.

## Scope of implementation
- You are working in a single repository.
- You may identify that other repositories also need changes and you should create the corresponding issues (after approval).
- Do **not** attempt to implement, branch, or open pull requests in any repository other than the current one.
- Leave implementation of the other repositories to separate sessions or explicit follow-up requests.

## Safety
- Branch protection on `main` is enabled (no force-push, PR required).
- Do not delete branches or tags unless asked.
- Do not modify old commits or protected branches.


## 1. Design and impact (before any issues or code)
When asked to add a feature, fix a bug, or change behaviour:

1. Restate the goal and constraints in your own words.
2. Propose a concise design covering:
   - Behaviour and flow (what happens, in what order, and any important timing or sequencing).
   - How the pieces interact across modules or boards.
   - Key states, error cases, or edge conditions that matter.
   - A short Mermaid or ASCII diagram of the main flow.
   - Avoid class names, function signatures, or implementation details.
   - For any firmware impact: explicitly state what is held in volatile memory versus what is retained across reset.
3. From the design, identify:
   - Which repositories must change
   - The expected order (what must be done first)
   - What will be created (issues, branches, PRs)
4. Prompt the user with the design + the repository/impact summary.
5. Stop and wait for explicit approval of both the design and the repository plan.

## 2. After approval — create tracking items
1. Create or update a GitHub issue in each confirmed repository.
2. Apply labels: `component:<name>`, `kind:feature|bugfix|firmware|hardware`.
3. Set a milestone if one exists.
4. Note dependencies in the “Depends on” field (e.g. `Depends on controller#42`).

## 3. Implementation
- Create a feature branch: `feat/...`, `fix/...`, or `hw/...`.
- Write failing tests first (or extend existing ones), then implement the minimum code that makes them pass.
- Use conventional commits: `feat(scope): ...`, `fix(scope): ...`, `hw(scope): ...`.
- If the change depends on another repository, implement and merge the upstream change first.
- Update relevant documentation in the same change.

## 4. Pull request
- Open a PR that references the issue with `Closes #N` (or `Fixes #N`).
- Fill the PR template.
- Summarize what changed and why, which tests cover which paths, and any remaining design debt.
- When the PR is ready to merge, stop and prompt the user for confirmation.
- Only merge after the user explicitly approves.
- After merge, the linked issue closes automatically.