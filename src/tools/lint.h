#ifndef LORE_TOOLS_LINT_H
#define LORE_TOOLS_LINT_H

#include <stdbool.h>
#include <stddef.h>

#include "driver/frontend.h"

typedef struct LintIssue {
    char *code;
    char *message;
    size_t offset;
    size_t len;
    bool has_fix;
    size_t fix_start;
    size_t fix_end;
    char *fix_text;
} LintIssue;

typedef struct LintResult {
    LintIssue *items;
    size_t count;
    size_t cap;
} LintResult;

void lint_result_init(LintResult *r);
void lint_result_destroy(LintResult *r);

/* Analyze a checked compilation. Issues are sorted deterministically by
 * (offset, code) and deduplicated. Suppression comments are honored from the
 * entry file. */
bool lore_lint_analyze(const LoreCompile *c, LintResult *out);

/* CLI: lore lint [files...] [--json] [--fix] [--deny W####] [--allow W####] */
int cmd_lint(int argc, char **argv);

/* CLI: lore fix [files...] [--rule <name>] [--check] [--json] [--write] */
int cmd_fix(int argc, char **argv);

#endif
