---
name: apply-standards
description: Brings source code into line with the coding standards (CODING_STANDARDS.md). Runs Shave Format (shavefmt) automatically, then fixes the remaining warnings and the rules Shave Format does not apply, working from the excerpt of the standards that its script extracts. Use it whenever the user asks, in any language, to apply or follow the coding standards, to format code and make it compliant, or to fix standards violations, and when bringing newly written code into line with the standards. Covers C, C++, C#, Java, Go, Rust, Kotlin, Swift, PHP, JavaScript, TypeScript, Ruby, Python, JSON, JSONC, HTML, CSS and SCSS, with comments in any natural language. It edits the files, so do not use it only to explain the standards or to review code without changing it.
license: MIT
---

# Apply standards

Leave formatting to Shave Format. Use the script's warnings and candidates as hints, and check the targets against the text of the standards. Read only the excerpt the script writes, not the full standards (`references/CODING_STANDARDS.md`): the full text runs to thousands of lines, and the excerpt already holds the sections the targets need. If the script names parts of the project's standards that the excerpt leaves out, read those parts in that file too.

## Languages

- Talk to the user and write the report in the user's language. The bundled standards are written in Japanese; explain their rules in the user's language and cite section numbers.
- Never translate existing comments: a translation can shift their meaning, and the language is the project's choice. Write new comments and documentation in the language the project's comments already use, or in the user's language if there are none. If the project has its own `CODING_STANDARDS.md` and it prescribes a comment language, follow it for the comments you write, and report existing comments in another language instead of translating them.
- In the bundled standards, the clause of 11.1 that asks for Japanese and sections 12.1 to 12.4 apply only to Japanese text. If the targets have none, the script writes 12.1 to 12.4 to a separate excerpt; read it only if you write Japanese comments. The other comment rules apply to every language: one sentence per line, no sentence-ending full stop, code spans, documentation items and so on.
- Where a rule or example gives Japanese wording for a comment, such as a heading ending in a noun, use the natural equivalent in the language of the comments.

## Steps

Copy this list and track progress.

```
- [ ] 1. Decide the targets.
- [ ] 2. Format and check with the script.
- [ ] 3. Read the excerpt and fix the warnings.
- [ ] 4. Check the listed sections and fix violations.
- [ ] 5. Judge the notation candidates against the standards.
- [ ] 6. Compare the comments before and after with --compare.
- [ ] 7. Repeat 3 to 6 until --check prints OK or only violations to leave remain.
- [ ] 8. Run the build and tests, then report.
```

1. **Targets**: the files and directories given as arguments. Without any, the changed and untracked files in `git status --short`. If there are none, ask what to fix. Pass the same targets in every run, since the script keeps one record for each set of targets.
2. **Format and check**: run `python3 <skill directory>/scripts/apply_standards.py <target>...`.
	- The script finds shavefmt, writes the formatted files, and prints warnings as `[section] place kind: message`. It then lists the sections to check and the path of the excerpt.
	- Definite notation candidates are printed as `[section] place candidate → notation in the standards`. The ones to judge follow as `[section] → notation (judge in context: reason)`, with lines of `word: #file:line,line` below. `#file` refers to the numbered paths printed before them; with a single file the number is left out.
	- The script records the formatted comments as the comparison baseline. If the previous work did not end with an `OK` from `--check`, it keeps that record and prints its time. If the record is not from the current work, rerun with `--new`.
	- If shavefmt is not found, tell the user where to install it, as printed, and stop. Do not imitate the formatting by hand; without the tool, nothing can confirm that the result follows the standards.
3. **Warnings**: read the excerpt and fix each warning by the rules and examples of its section.
	- Fix every `Violation`. Do not write code only to silence a warning, such as extra round brackets, variables or suppression comments; it hides the violation instead of removing it.
	- For a `Review`, make the change if the standards ask for it. If an exception in the standards applies, leave the code and give the reason in the report.
4. **Listed sections**: check the code against the excerpt for every section the script lists.
	- Sections without automatic formatting (naming, comment content, design and so on): check all their rules. Other sections: check the rules formatting does not satisfy, such as `alt` in HTML or whether a trailing comment is needed.
	- Read every comment in the targets and check its wording against the excerpt, including the code spans of 11.1. For Japanese text, also check the terms and long vowel marks of 12.1 and the notation of 12.2 to 12.4.
	- Apply each section only to files in the languages its **対象** (applies to) line names; an excerpt for mixed targets holds the sections of all their languages. Fix SHOULD violations too; leave one only if you can state the reason and the scope of the exception in the report.
5. **Notation candidates**: use them as hints while reading the comments in step 4. A missing candidate does not mean there is no violation. Only replace notation or add `` ` ``; do not change claims, conditions, negation or quantities.
	- Unmarked candidates are definite. Fix them.
	- Candidates marked `(judge in context: ...)` match a form the script cannot decide. Decide from the standards, and report the ones you keep as a count per section with the reason.
6. **Compare**: run `python3 <skill directory>/scripts/apply_standards.py --compare <target>...`. It prints every change to the comments since step 2 other than notation replacements and added code spans, and every file with comments that was added or removed. Undo the changes you did not make for a warning or a listed section. If it finds no baseline, compare the comments with version control instead, or report that they could not be compared.
	- Any language: `[removed]`, `[added]`, `[replaced]`, `[number]`, `[sentence count]`, `[removed line]`, `[added line]`, `[removed code span]`, `[added file]`, `[removed file]`, `[not compared]`. Check the meaning of negation yourself; `[negation]` covers only Japanese.
	- Japanese only: `[kanji not in table]`, `[okurigana]`, `[ranuki]`, `[distinct word]`, `[usage]`. Keep them if the standards call for the notation. Do not drop okurigana from verbs or from words that would read differently; 「ら」 matters only in potential forms, not in passive, honorific or spontaneous 「られる」; do not turn 「無い」 or 「有る」 of existence into the auxiliaries 「でない」 or 「である」; and check that a `[usage]` spelling fits the meaning in that place.
7. **Converge**: repeat 3 to 6 until `python3 <skill directory>/scripts/apply_standards.py --check <target>...` prints `OK`. It counts formatting differences, violations, skipped and partial files, and definite candidates; it lists the Reviews and the candidates to judge without counting them. `OK` does not replace the check in step 4, because the script cannot judge naming, design or the meaning of comments.
	- If it prints `Would format`, run step 2 again without options: that writes the formatting and keeps the comparison record.
	- If a file stays skipped or partial, fix the cause if it is an error in the source and the intended code is clear; otherwise stop, and report the file and the cause as work in progress.
	- If all it still counts are violations that the rules below tell you to leave, stop repeating and go on. The comparison record then stays open, so start the next work with `--new`; `OK` closes it for you.
	- Otherwise go on only after `OK`; later fixes would make the build and tests in step 8 out of date.
8. **Confirm**: run the project's build and tests, if any, to make sure nothing broke.

## Rules

- Do not undo the formatting; the next run would apply it again. If you think it is wrong, check the standards and report it to the user instead of working around it in the source.
- Do not change behaviour. If a rule can be met only by changing it, such as adding error handling, leave the code and report it. When you rename something, follow every reference. Do not change public names, signatures or settings, since code outside the targets may use them; report the violations this leaves. If you cannot tell whether something is used outside, treat it as public.
- If `CODING_STANDARDS.md` exists in the target's directory or above it, up to the repository root, the script extracts from that file.

## Report

Use the items below. Do not mix sentences that end with a full stop and sentences that do not.

```
Status: complete (or in progress)
Formatted: number of files
Warnings fixed: count per section (Reviews kept, with reasons)
Fixed from the listed sections: per section
Notation: fixed per section (including ones without a candidate), candidates kept with reasons
Comparison: changes printed by --compare, with reasons for the ones kept
Final check: result of --check, build and tests
Remaining: violations left because fixing them would change public names, signatures or behaviour; other work only while in progress
```

Say complete only when step 7 allowed you to go on, every listed section was checked with every comment read, and every kept candidate and comparison change has a reason. Violations left because fixing them would change public names, signatures or behaviour do not make the work incomplete, because that change is the user's decision.
