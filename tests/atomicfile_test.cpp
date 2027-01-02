#include "AtomicFile.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

using namespace rack::app::atomicfile;

static int failures = 0;

static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}

static std::string readFile(const std::string& path, bool* ok = nullptr) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		if (ok)
			*ok = false;
		return "";
	}
	std::string out((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	if (ok)
		*ok = true;
	return out;
}

static mode_t fileMode(const std::string& path) {
	struct stat st;
	if (::stat(path.c_str(), &st) != 0)
		return 0;
	return st.st_mode & 0777;
}

int main() {
	char templ[] = "/tmp/rack-atomic-test-XXXXXX";
	char* made = ::mkdtemp(templ);
	if (!made) {
		std::fprintf(stderr, "mkdtemp failed\n");
		return 1;
	}
	std::string dir = made;

	// New files are private (0600) and atomically published with no temp left.
	std::string newPath = dir + "/new.json";
	std::string err;
	check(writeFileAtomic(newPath, "{\"a\":1}", &err), "write new file");
	check(readFile(newPath) == "{\"a\":1}", "new file content");
	check(fileMode(newPath) == 0600, "new file permissions are 0600");
	check(::access((newPath + ".lock").c_str(), F_OK) != 0, "no lock file created by plain write");

	// Existing destination permissions are preserved.
	std::string existingPath = dir + "/existing.json";
	{
		std::ofstream out(existingPath, std::ios::binary);
		out << "old";
	}
	::chmod(existingPath.c_str(), 0640);
	check(writeFileAtomic(existingPath, "new-content", &err), "replace existing file");
	check(readFile(existingPath) == "new-content", "existing file content replaced");
	check(fileMode(existingPath) == 0640, "existing permissions preserved");

	// Concurrent read-modify-write transactions under FileLock must not lose
	// updates, corrupt JSON, or leave temporary files behind.
	std::string counterPath = dir + "/counter.txt";
	check(writeFileAtomic(counterPath, "0", &err), "initialize counter");
	const int kThreads = 4;
	const int kIterations = 25;
	std::atomic<int> transactionErrors{0};
	std::vector<std::thread> threads;
	for (int t = 0; t < kThreads; t++) {
		threads.emplace_back([&]() {
			for (int i = 0; i < kIterations; i++) {
				FileLock lock;
				std::string lockError;
				if (!lock.lock(counterPath, &lockError)) {
					transactionErrors++;
					return;
				}
				bool ok = false;
				std::string text = readFile(counterPath, &ok);
				if (!ok) {
					transactionErrors++;
					return;
				}
				int value = std::atoi(text.c_str()) + 1;
				std::string writeError;
				if (!writeFileAtomic(counterPath, std::to_string(value), &writeError)) {
					transactionErrors++;
					return;
				}
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	check(transactionErrors.load() == 0, "concurrent locked transactions succeed");
	check(std::atoi(readFile(counterPath).c_str()) == kThreads * kIterations,
	      "concurrent locked transactions preserve every update");

	// Without a lock the atomic rename still guarantees readers see either the
	// complete old or complete new payload, never a torn/partial write.
	std::string atomicPath = dir + "/atomic.txt";
	std::string payloadA(4096, 'A');
	std::string payloadB(4096, 'B');
	check(writeFileAtomic(atomicPath, payloadA, &err), "seed atomic payload");
	std::atomic<bool> stop{false};
	std::atomic<int> tornReads{0};
	std::thread writer([&]() {
		for (int i = 0; i < 80; i++) {
			writeFileAtomic(atomicPath, (i % 2) ? payloadA : payloadB, nullptr);
		}
		stop.store(true);
	});
	std::thread reader([&]() {
		while (!stop.load()) {
			bool ok = false;
			std::string data = readFile(atomicPath, &ok);
			if (!ok || data.size() != payloadA.size() ||
			    (data != payloadA && data != payloadB))
				tornReads++;
		}
	});
	writer.join();
	reader.join();
	check(tornReads.load() == 0, "lock-free readers never observe torn writes");

	// No stale temporary files remain after all transactions.
	int strayTemps = 0;
	std::string lsCmd = "ls -1 '" + dir + "' 2>/dev/null";
	FILE* pipe = ::popen(lsCmd.c_str(), "r");
	if (pipe) {
		char line[512];
		while (std::fgets(line, sizeof(line), pipe)) {
			std::string name(line);
			if (name.find(".tmp.") != std::string::npos)
				strayTemps++;
		}
		::pclose(pipe);
	}
	check(strayTemps == 0, "no temporary files left behind");

	std::string cleanup = "rm -rf '" + dir + "'";
	(void) std::system(cleanup.c_str());
	if (failures) {
		std::fprintf(stderr, "%d atomic file test(s) failed\n", failures);
		return 1;
	}
	std::printf("atomic file tests passed\n");
	return 0;
}
