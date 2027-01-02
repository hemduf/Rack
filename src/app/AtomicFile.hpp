#pragma once
#include <cstddef>
#include <string>


namespace rack {
namespace app {
namespace atomicfile {


/** Advisory cross-process lock backed by `<path>.lock`.
Acquire this before a read-modify-write transaction and keep it alive until
the updated file has been atomically published.
*/
class FileLock {
public:
	FileLock();
	~FileLock();

	FileLock(const FileLock&) = delete;
	FileLock& operator=(const FileLock&) = delete;

	/** Acquires the lock, blocking until it is available. */
	bool lock(const std::string& path, std::string* error = NULL);
	void unlock();
	bool isLocked() const;

private:
	struct Impl;
	Impl* impl;
};


/** Writes `data` to a unique temporary sibling of `path` and atomically
renames it into place. Callers needing read-modify-write semantics should
hold a FileLock for the duration of the transaction.
*/
bool writeFileAtomic(const std::string& path, const std::string& data, std::string* error = NULL);


} // namespace atomicfile
} // namespace app
} // namespace rack
