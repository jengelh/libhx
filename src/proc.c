/*
 *	Process management
 *	Copyright Jan Engelhardt, 2026
 *
 *	This file is part of libHX. libHX is free software; you can
 *	redistribute it and/or modify it under the terms of the GNU Lesser
 *	General Public License as published by the Free Software Foundation;
 *	either version 2.1 or (at your option) any later version.
 */
#ifdef HAVE_CONFIG_H
#	include "config.h"
#endif
#define _DEFAULT_SOURCE
#define _GNU_SOURCE 1 /* pipe2 on glibc; other environments have it uncond. */
#ifdef __CYGWIN__
#	define _BSD_SOURCE /* initgroups */
#endif
#include "internal.h"
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#ifdef HAVE_SYS_RESOURCE_H
#	include <sys/resource.h>
#endif
#include <libHX/proc.h>
#ifdef _WIN32
#	include <winsock2.h>
#endif
#if defined(HAVE_INITGROUPS) && defined(HAVE_SETGID)
#include <grp.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdlib.h>
#include <unistd.h>

static int HXproc_switch_gid(const struct passwd *pw, gid_t gr_gid)
{
	bool do_setgid = getgid() != gr_gid || getegid() != gr_gid;
	if (do_setgid && setgid(gr_gid) != 0) {
		if (errno == 0)
			errno = EINVAL;
		return HXPROC_SETGID_FAILED;
	}
	if (pw == NULL)
		return do_setgid ? HXPROC_SU_SUCCESS : HXPROC_SU_NOOP;

	/* pw!=NULL: user switch requested, do initgroups now. */

	if (geteuid() == pw->pw_uid) {
		/*
		 * Target identity (usually unprivileged) already reached.
		 * initgroups is unlikely to succeed.
		 */
		if (initgroups(pw->pw_name, gr_gid) < 0)
			/* ignore */;
		return do_setgid ? HXPROC_SU_SUCCESS : HXPROC_SU_NOOP;
	}
	if (initgroups(pw->pw_name, gr_gid) != 0)
		return HXPROC_INITGROUPS_FAILED;
	return do_setgid ? HXPROC_SU_SUCCESS : HXPROC_SU_NOOP;
}

static int HXproc_switch_group(const struct passwd *pw, const char *group)
{
	char *end;
	unsigned long gid = strtoul(group, &end, 10);
	errno = 0;
	const struct group *gr = *end == '\0' ? getgrgid(gid) : getgrnam(group);
	if (gr == NULL) {
		if (errno == 0)
			errno = ENOENT;
		return HXPROC_GROUP_NOT_FOUND;
	}
	return HXproc_switch_gid(pw, gr->gr_gid);
}

EXPORT_SYMBOL enum HXproc_su_status HXproc_switch_user(const char *user, const char *group)
{
	const struct passwd *pw = NULL;
	if (user != NULL && *user != '\0') {
		char *end;
		unsigned long uid = strtoul(user, &end, 10);
		errno = 0;
		pw = *end == '\0' ? getpwuid(uid) : getpwnam(user);
		if (pw == NULL) {
			if (errno == 0)
				errno = ENOENT;
			return HXPROC_USER_NOT_FOUND;
		}
	}
	int ret = HXPROC_SU_NOOP;
	if (group != NULL && *group != '\0') {
		ret = HXproc_switch_group(pw, group);
		if (ret < 0)
			return ret;
	} else if (group == NULL && pw != NULL) {
		ret = HXproc_switch_gid(pw, pw->pw_gid);
		if (ret < 0)
			return ret;
	}
	bool do_setuid = pw != NULL && (getuid() != pw->pw_uid || geteuid() != pw->pw_uid);
	if (do_setuid && setuid(pw->pw_uid) != 0) {
		if (errno == 0)
			errno = EINVAL;
		return HXPROC_SETUID_FAILED;
	}
	return do_setuid ? HXPROC_SU_SUCCESS : ret;
}

#else

EXPORT_SYMBOL enum HXproc_su_status HXproc_switch_user(const char *user, const char *group)
{
	return -ENOSYS;
}

#endif /* HAVE_lots */

#if defined(HAVE_FORK) && (defined(HAVE_PIPE) || defined(HAVE_PIPE2)) && \
    defined(HAVE_EXECV) && defined(HAVE_EXECVP)
#include <sys/wait.h>
#include <fcntl.h>
#ifndef O_CLOEXEC
#	define O_CLOEXEC 0
#endif
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#if defined(HAVE_POSIX_SPAWN) && defined(HAVE_SPAWN_H)
#	include <spawn.h>
#	define USE_POSIX_SPAWN 1
#	if !HAVE_DECL_ENVIRON
#		ifdef __APPLE__
#			include <crt_externs.h>
#			define environ (*_NSGetEnviron())
#		else
			extern char **environ;
#		endif
#	endif
#endif
#include <libHX/defs.h>
#include "internal.h"

#ifdef _WIN32
#	define NULL_DEVICE "nul"
#else
#	define NULL_DEVICE "/dev/null"
#endif

/**
 * @src:	fds that are to become the child's fd 0, 1, 2 (or -1 to inherit)
 * @close:	fds that the child is to close after the dup2 steps
 *
 * Description of the child's fd setup, shared between the posix_spawn path
 * (where it is translated into posix_spawn_file_actions) and the fork path
 * (where it is carried out by hand after p_postfork).
 *
 * HXproc_fd_lift guarantees that no fd in @src or @close is in the range
 * 0..2, so the dup2 steps cannot clobber each other and the close steps
 * cannot undo any dup2.
 */
struct HXproc_fdplan {
	int src[3];
	int close[7];
	unsigned int nclose;
};

/**
 * HXproc_fd_lift - move an fd out of the stdio range
 *
 * If the parent runs with any of fd 0..2 closed, pipe() or open() can hand
 * out those numbers. Relocate such fds to >= 3 (with close-on-exec).
 */
static int HXproc_fd_lift(int *fd)
{
	if (*fd < 0 || *fd > STDERR_FILENO)
		return 0;
#ifdef F_DUPFD_CLOEXEC
	int nfd = fcntl(*fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
#else
	int nfd = fcntl(*fd, F_DUPFD, STDERR_FILENO + 1);
	if (nfd >= 0)
		fcntl(nfd, F_SETFD, FD_CLOEXEC);
#endif
	if (nfd < 0)
		return -errno;
	close(*fd);
	*fd = nfd;
	return 0;
}

/**
 * HXproc_build_pipes -
 * @proc:	control block whose flags say which pipe sets to create
 * @p:		result array
 *
 * Create some pipes.
 * Explicitly initialize the @p array with -1 so that we can call close()
 * on all of them without any side effects.
 */
static int HXproc_build_pipes(const struct HXproc *proc, int (*p)[2])
{
	static const unsigned int want[] =
		{HXPROC_STDIN, HXPROC_STDOUT, HXPROC_STDERR};
	unsigned int x, y;

	for (x = 0; x < 3; ++x)
		for (y = 0; y < 2; ++y)
			p[x][y] = -1;
	for (x = 0; x < 3; ++x) {
		if (!(proc->p_flags & want[x]))
			continue;
#ifdef HAVE_PIPE2
		if (pipe2(p[x], O_CLOEXEC) < 0)
			return -errno;
#else
		if (pipe(p[x]) < 0)
			return -errno;
		fcntl(p[x][0], F_SETFD, FD_CLOEXEC);
		fcntl(p[x][1], F_SETFD, FD_CLOEXEC);
#endif
		for (y = 0; y < 2; ++y) {
			int ret = HXproc_fd_lift(&p[x][y]);
			if (ret < 0)
				return ret;
		}
	}
	return 1;
}

/**
 * HXproc_close_pipes -
 * @p:	pipe fds to close
 *
 * In @p, there might be some fds that are -1 (due to the p[x][y] = -1 in
 * HXproc_build_pipes()). Those are skipped.
 */
static void HXproc_close_pipes(int (*p)[2])
{
	unsigned int x, y;

	for (x = 0; x < 3; ++x)
		for (y = 0; y < 2; ++y)
			if (p[x][y] >= 0) {
				close(p[x][y]);
				p[x][y] = -1;
			}
}

static void HXproc_fdplan_init(struct HXproc_fdplan *pl,
    const struct HXproc *proc, int (*pipes)[2], int nullfd)
{
	unsigned int x, y;

	pl->src[0] = (proc->p_flags & HXPROC_STDIN) ? pipes[0][0] :
	             (proc->p_flags & HXPROC_NULL_STDIN) ? nullfd : -1;
	pl->src[1] = (proc->p_flags & HXPROC_STDOUT) ? pipes[1][1] :
	             (proc->p_flags & HXPROC_NULL_STDOUT) ? nullfd : -1;
	pl->src[2] = (proc->p_flags & HXPROC_STDERR) ? pipes[2][1] :
	             (proc->p_flags & HXPROC_NULL_STDERR) ? nullfd : -1;
	/*
	 * Everything is O_CLOEXEC already (where supported), but close
	 * explicitly anyway so that platforms without O_CLOEXEC do not leak
	 * the parent's pipe ends into the child.
	 */
	pl->nclose = 0;
	for (x = 0; x < 3; ++x)
		for (y = 0; y < 2; ++y)
			if (pipes[x][y] >= 0)
				pl->close[pl->nclose++] = pipes[x][y];
	if (nullfd >= 0)
		pl->close[pl->nclose++] = nullfd;
}

/**
 * HXproc_fdplan_apply - carry out the fd plan in the current process
 *
 * For use in a fork()ed child only. Mirrors HXproc_fdplan_actions.
 */
static void HXproc_fdplan_apply(const struct HXproc_fdplan *pl)
{
	unsigned int i;

	for (i = 0; i < 3; ++i)
		if (pl->src[i] >= 0 && pl->src[i] != static_cast(int, i))
			dup2(pl->src[i], i);
	for (i = 0; i < pl->nclose; ++i)
		if (pl->close[i] > STDERR_FILENO)
			close(pl->close[i]);
}

#ifdef USE_POSIX_SPAWN
/**
 * HXproc_fdplan_actions - translate the fd plan into spawn file actions
 *
 * Returns 0 on success (@fa then needs destroying by the caller),
 * or a negative errno value.
 */
static int HXproc_fdplan_actions(const struct HXproc_fdplan *pl,
    posix_spawn_file_actions_t *fa)
{
	unsigned int i;
	int ret = posix_spawn_file_actions_init(fa);

	if (ret != 0)
		return -ret;
	for (i = 0; i < 3; ++i) {
		if (pl->src[i] < 0)
			continue;
		ret = posix_spawn_file_actions_adddup2(fa, pl->src[i], i);
		if (ret != 0)
			goto out;
	}
	for (i = 0; i < pl->nclose; ++i) {
		ret = posix_spawn_file_actions_addclose(fa, pl->close[i]);
		if (ret != 0)
			goto out;
	}
	return 0;
 out:
	posix_spawn_file_actions_destroy(fa);
	return -ret;
}

static int HXproc_spawn(const char *prog, const char *const *argv,
    const struct HXproc *proc, const struct HXproc_fdplan *pl, pid_t *pid)
{
	posix_spawn_file_actions_t fa;
	int ret = HXproc_fdplan_actions(pl, &fa);

	if (ret < 0)
		return ret;
	if (proc->p_flags & HXPROC_EXECV)
		ret = posix_spawn(pid, prog, &fa, NULL,
		      const_cast2(char * const *, argv), environ);
	else
		ret = posix_spawnp(pid, prog, &fa, NULL,
		      const_cast2(char * const *, argv), environ);
	posix_spawn_file_actions_destroy(&fa);
	if (ret != 0 && (proc->p_flags & HXPROC_VERBOSE))
		fprintf(stderr, "%s: %s: %s\n", "HXproc_run_async",
		        prog, strerror(ret));
	return -ret;
}
#endif

static int HXproc_fork(const char *prog, const char *const *argv,
    struct HXproc *proc, struct HXproc_fdplan *pl, pid_t *pid)
{
	*pid = fork();
	if (*pid < 0)
		return -errno;
	if (*pid > 0)
		return 0;

	/*
	 * Expose the to-be-installed fds before postfork, as someone could
	 * have used proc.p_data = &proc; already. Any changes the callback
	 * makes to them are honored.
	 */
	proc->p_stdin  = pl->src[0];
	proc->p_stdout = pl->src[1];
	proc->p_stderr = pl->src[2];
	if (proc->p_ops != NULL && proc->p_ops->p_postfork != NULL)
		proc->p_ops->p_postfork(proc->p_data);
	pl->src[0] = proc->p_stdin;
	pl->src[1] = proc->p_stdout;
	pl->src[2] = proc->p_stderr;
	HXproc_fdplan_apply(pl);

	if (proc->p_flags & HXPROC_EXECV)
		execv(prog, const_cast2(char * const *, argv));
	else
		execvp(prog, const_cast2(char * const *, argv));
	if (proc->p_flags & HXPROC_VERBOSE)
		fprintf(stderr, "%s: %s: %s\n", "HXproc_run_async",
		        prog, strerror(errno));
	_exit(-1);
}

/**
 * HXproc_run_async -
 * @argv:	program and arguments
 * @proc:	control block with flags, also used to return info like fds
 *
 * Sets up pipes and runs the specified program. Without a p_postfork
 * callback, posix_spawn is used (where available), else fork+exec.
 */
EXPORT_SYMBOL int
HXproc_run_async(const char *const *argv, struct HXproc *proc)
{
	int pipes[3][2], nullfd = -1, ret;
	struct HXproc_fdplan plan;
	const char *prog;
	pid_t pid = -1;

	if (argv == NULL || *argv == NULL)
		return -EFAULT;
	if ((proc->p_flags & (HXPROC_STDIN | HXPROC_NULL_STDIN)) ==
	    (HXPROC_STDIN | HXPROC_NULL_STDIN))
		return -EINVAL;
	if ((proc->p_flags & (HXPROC_STDOUT | HXPROC_NULL_STDOUT)) ==
	    (HXPROC_STDOUT | HXPROC_NULL_STDOUT))
		return -EINVAL;
	if ((proc->p_flags & (HXPROC_STDERR | HXPROC_NULL_STDERR)) ==
	    (HXPROC_STDERR | HXPROC_NULL_STDERR))
		return -EINVAL;
	if (proc->p_flags & (HXPROC_NULL_STDIN | HXPROC_NULL_STDOUT |
	    HXPROC_NULL_STDERR)) {
		if ((nullfd = open(NULL_DEVICE, O_RDWR | O_CLOEXEC)) < 0)
			return -errno;
		if ((ret = HXproc_fd_lift(&nullfd)) < 0) {
			close(nullfd);
			return ret;
		}
	}
	proc->p_stdin = proc->p_stdout = proc->p_stderr = -1;
	if ((ret = HXproc_build_pipes(proc, pipes)) <= 0) {
		HXproc_close_pipes(pipes);
		if (nullfd >= 0)
			close(nullfd);
		errno = -ret;
		return ret;
	}

	HXproc_fdplan_init(&plan, proc, pipes, nullfd);
	prog = *argv;
	if (proc->p_flags & HXPROC_A0)
		++argv;
	if (proc->p_ops != NULL && proc->p_ops->p_prefork != NULL)
		proc->p_ops->p_prefork(proc->p_data);
#ifdef USE_POSIX_SPAWN
	if (proc->p_ops == NULL || proc->p_ops->p_postfork == NULL)
		ret = HXproc_spawn(prog, argv, proc, &plan, &pid);
	else
#endif
		ret = HXproc_fork(prog, argv, proc, &plan, &pid);
	if (ret < 0) {
		if (proc->p_ops != NULL && proc->p_ops->p_complete != NULL)
			proc->p_ops->p_complete(proc->p_data);
		HXproc_close_pipes(pipes);
		if (nullfd >= 0)
			close(nullfd);
		errno = -ret;
		return ret;
	}
	proc->p_pid = pid;

	if (proc->p_flags & HXPROC_STDIN) {
		close(pipes[0][0]);
		proc->p_stdin = pipes[0][1];
	}
	if (proc->p_flags & HXPROC_STDOUT) {
		close(pipes[1][1]);
		proc->p_stdout = pipes[1][0];
	}
	if (proc->p_flags & HXPROC_STDERR) {
		close(pipes[2][1]);
		proc->p_stderr = pipes[2][0];
	}
	if (nullfd >= 0)
		close(nullfd);
	return 1;
}

EXPORT_SYMBOL int HXproc_run_sync(const char *const *argv, unsigned int flags)
{
	struct HXproc proc;
	int ret;

	memset(&proc, 0, sizeof(proc));
	/*
	 * Assigning file descriptors makes no sense because they would not
	 * be read from. %HXPROC_NULL_* is ok of course.
	 */
	if (flags & (HXPROC_STDIN | HXPROC_STDOUT | HXPROC_STDERR))
		return -EINVAL;
	proc.p_flags = flags;
	if ((ret = HXproc_run_async(argv, &proc)) <= 0)
		return ret;
	return HXproc_wait(&proc);
}

EXPORT_SYMBOL int HXproc_wait(struct HXproc *proc)
{
	int status;

	/* User has to close the pipes. Do not do it here. */

	if (waitpid(proc->p_pid, &status, 0) < 0)
		return -errno;
	if (proc->p_ops != NULL && proc->p_ops->p_complete != NULL)
		proc->p_ops->p_complete(proc->p_data);

	if ((proc->p_exited = WIFEXITED(status)))
		proc->p_status = WEXITSTATUS(status);
	if ((proc->p_terminated = WIFSIGNALED(status)))
		proc->p_status = WTERMSIG(status);
	if (proc->p_terminated)
		return static_cast(unsigned int,
		       static_cast(unsigned char, proc->p_status)) << 16;
	return static_cast(unsigned char, proc->p_status);
}

#else

EXPORT_SYMBOL int HXproc_run_async(const char *const *argv, struct HXproc *p)
{
	return -ENOSYS;
}

EXPORT_SYMBOL int HXproc_run_sync(const char *const *argv, unsigned int flags)
{
	/* Might use system() here... */
	return -ENOSYS;
}

EXPORT_SYMBOL int HXproc_wait(struct HXproc *p)
{
	return -ENOSYS;
}

#endif /* HAVE_lots */

EXPORT_SYMBOL int HXproc_top_fd(void)
{
#ifndef _WIN32
	struct rlimit r;
	if (getrlimit(RLIMIT_NOFILE, &r) == 0) {
		if (r.rlim_max > INT_MAX)
			r.rlim_max = INT_MAX;
		return r.rlim_max;
	}
	long v = sysconf(_SC_OPEN_MAX);
	if (v >= 0) {
		if (v > INT_MAX)
			v = INT_MAX;
		return v;
	}
#endif
	return FD_SETSIZE;
}
