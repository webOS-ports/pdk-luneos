// /proc/self/exe as the title when it runs through the loader; see selfexe.c.
#ifndef SELFEXE_H
#define SELFEXE_H

#include <stddef.h>
#include <sys/types.h>

// Whether path names this process's exe link (pid: this process's).
int selfexe_is_self(const char *path, pid_t pid);

// Copies target into buf as readlink does: at most size bytes, no NUL.
// Returns the number copied.
size_t selfexe_copy(const char *target, char *buf, size_t size);

// Makes exe the answer when /proc/self/exe is loader (both resolved).
// Returns 1 when it is, 0 (and no answer) otherwise.
int selfexe_setup(const char *exe, const char *loader);

// The answer set up, or NULL.
const char *selfexe_target(void);

// Reads the PT_INTERP of the ELF at path (of this process's class) into buf.
// Returns 1 when it has one that fits, else 0.
int selfexe_interp(const char *path, char *buf, size_t size);

// Whether an exec of path must go through the loader: set up, and path names
// an interpreter of the loader's file name that does not resolve to it.
int selfexe_needs_loader(const char *path);

// The argv and envp for running path through the loader: loader, path,
// argv[1..] (path given a "./" when it has no '/'); envp without PDK_SELF_EXE/PDK_SELF_LOADER, then both for path.
// NULL when out of memory. Freed with selfexe_exec_free.
char **selfexe_exec_args(const char *path, char *const argv[], char *const envp[], char ***envp_out);
void selfexe_exec_free(char **argv, char **envp);

#endif
