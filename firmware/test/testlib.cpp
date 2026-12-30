#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>

#include "fakes.h"
#include "sim.h"
#include "testlib.h"

namespace testlib
{

namespace
{

struct Case
{
	const char *name;
	Fn fn;
};

std::vector<Case> &cases()
{
	static std::vector<Case> c;
	return c;
}

}


Reg::Reg(const char *name, Fn fn)
{
	cases().push_back({ name, fn });
}


void fail(const char *file, int line, const std::string &what)
{
	fprintf(stderr, "  %s:%d: failed: %s (at %.3f s)\n  log:\n", file, line, what.c_str(),
		sim::now_ms / 1000.0);
	fake::log_dump();
	fflush(stderr);
	_exit(1);
}

}


int main(int argc, char **argv)
{
	int run = 0, failed = 0;
	for (const testlib::Case &c : testlib::cases()) {
		if (argc > 1 && !strstr(c.name, argv[1]))
			continue;
		++run;
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0) {
			alarm(30);
			sim::init();
			fake::defaults();
			c.fn();
			_exit(0);
		}
		int status = 0;
		waitpid(pid, &status, 0);
		bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (!ok && WIFSIGNALED(status))
			fprintf(stderr, "  signal %d%s\n", WTERMSIG(status), WTERMSIG(status) == SIGALRM ? " (timeout)" : "");
		printf("%s %s\n", ok ? "  ok  " : "  FAIL", c.name);
		failed += !ok;
	}
	printf("%d tests, %d failed\n", run, failed);
	return failed ? 1 : 0;
}
