#ifndef KERNEL_SHELL_H
#define KERNEL_SHELL_H

#define SHELL_SUGGEST_MAX 5
#define SHELL_SUGGEST_NAME_MAX 16
#define SHELL_SUGGEST_SUMMARY_MAX 56

struct shell_suggestion
{
    char name[SHELL_SUGGEST_NAME_MAX];
    char summary[SHELL_SUGGEST_SUMMARY_MAX];
    int score;
};

/* Fuzzy-find (fzf-style subsequence) shell commands for the given query.
 * Returns 0..max matches sorted best-first. Empty query returns 0. */
int shell_suggest_commands(const char *query, struct shell_suggestion *out, int max);

int shell_execute_line(const char *line);
void shell_run(void);

#endif
